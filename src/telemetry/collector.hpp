#pragma once

#include "model/continuity.hpp"
#include "model/session_peaks.hpp"
#include "telemetry/discovery.hpp"
#include "telemetry/network.hpp"
#include "telemetry/pdh.hpp"
#include "telemetry/temperature.hpp"

#include <condition_variable>
#include <functional>
#include <map>
#include <span>
#include <thread>

namespace loadbar {
using DiskCounterRead = std::function<Result<std::vector<std::vector<CounterItem>>>()>;
// Narrow collection seam shared by the worker and deterministic provider-failure tests.
void collect_disk_readings(Snapshot &snapshot, const std::vector<Device> &devices,
                           Clock::time_point now, const DiskCounterRead &read_io,
                           const DiskCounterRead &read_idle, const Error *discovery_error = nullptr,
                           const HiddenDiskIds &hidden_disks = {});
std::optional<Clock::time_point> collect_gpu_readings(Snapshot &snapshot, const Device &device,
                                                      Clock::time_point now,
                                                      const DiskCounterRead &read_engines,
                                                      const DiskCounterRead &read_dedicated,
                                                      const DiskCounterRead &read_shared);
void collect_physical_memory(Snapshot &snapshot,
                             decltype(&GlobalMemoryStatusEx) read = &GlobalMemoryStatusEx,
                             decltype(&Clock::now) clock = &Clock::now);
// Discovery equality ignores sampled utilization: Catalog is immutable metadata.
[[nodiscard]] bool same_catalog(const Catalog &left, const Catalog &right);
class CpuSamples {
  public:
    void configure(const std::vector<Processor> &topology);
    void apply(std::vector<Processor> &output, const std::vector<CounterItem> &items,
               Clock::time_point now);
    [[nodiscard]] const std::vector<Processor> &topology() const noexcept {
        return topology_;
    }
    [[nodiscard]] const std::vector<Processor> &discovered() const noexcept {
        return discovered_;
    }

  private:
    void reindex();
    std::vector<Processor> discovered_, topology_;
    std::map<ProcessorId, std::size_t> indices_;
    std::vector<bool> seen_;
};
// Parsed names are immutable metadata, pruned on every successful enumeration.
// Large/transient process lists beyond the cache bound are still interpreted uncached.
class GpuSamples {
  public:
    static constexpr std::size_t kMaximumCachedNames = 8192;
    const std::vector<EngineSample> &read(const std::vector<CounterItem> &items,
                                          std::uint64_t selected_luid);
    [[nodiscard]] std::size_t cached_names() const noexcept {
        return identities_.size();
    }
    void deactivate();
    [[nodiscard]] Metric aggregate(std::uint64_t luid, std::wstring_view type,
                                   Clock::time_point now) {
        return aggregation_.aggregate(samples_, luid, type, now);
    }

  private:
    struct Entry {
        std::optional<EngineId> identity;
        bool seen{};
    };
    std::map<std::wstring, Entry, std::less<>> identities_;
    std::vector<EngineSample> samples_;
    EngineAggregation aggregation_;
    friend struct CollectorDiscoveryTests;
};
class CounterSource {
  public:
    CounterSource(std::vector<std::wstring> paths, Unit unit);
    // Borrowed until the next sample/reset of this source; callers copy readings into snapshots.
    Result<std::span<const std::vector<CounterItem>>>
    sample(decltype(&Clock::now) clock = &Clock::now);
    [[nodiscard]] bool has_sampling_state() const noexcept {
        return open_ || delay_ > 1;
    }
    void reset();
    void deactivate();

  private:
    friend struct CollectorDiscoveryTests;
    std::vector<std::wstring> paths_;
    Unit unit_;
    PdhQuery query_;
    std::vector<std::vector<CounterItem>> arrays_;
    bool open_{};
    Clock::time_point retry_{};
    unsigned delay_{1};
    Error last_error_;
};
enum class DeviceRefresh : std::uint8_t { keep, scan };
class Collector {
  public:
    using Discover = std::function<Discovery()>;
    Collector(DeviceInventory &devices, CpuSamples &processors, TemperatureCadence &cadence,
              Discover discover = {});
    void configure(const Settings &settings, bool reset = true, bool reset_gpu = false,
                   bool reset_network = false, bool reset_temperatures = false,
                   DeviceRefresh refresh = DeviceRefresh::scan);
    Snapshot sample_counters(Clock::time_point now);
    void sample_temperatures(Snapshot &snapshot);
    void suspend_temperatures();
    const Catalog &catalog() const noexcept {
        return catalog_;
    }

  private:
    friend struct CollectorDiscoveryTests;
    DeviceInventory &known_devices_;
    Discover discover_;
    std::optional<Error> disk_discovery_error_;
    std::optional<Error> gpu_discovery_error_, network_scan_error_, network_route_error_;
    std::optional<Error> network_discovery_error_;
    Catalog catalog_;
    CpuSamples &cpu_samples_;
    GpuSamples gpu_samples_;
    std::optional<Device> gpu_, network_;
    std::optional<InterfaceBinding> network_binding_;
    bool gpu_visible_{true}, network_visible_{true}, disk_sampling_{}, gpu_temperatures_enabled_{};
    HiddenDiskIds hidden_disks_;
    CounterSource cpu_, disk_io_, disk_idle_, gpu_engines_, gpu_memory_, gpu_shared_;
    std::optional<Clock::time_point> gpu_shared_idle_since_;
    NetworkProvider network_provider_;
    TemperatureProviders temperatures_;
    void cpu(Snapshot &snapshot, Clock::time_point now);
    void disk(Snapshot &snapshot, Clock::time_point now);
    void network(Snapshot &snapshot, Clock::time_point now);
    void gpu(Snapshot &snapshot, Clock::time_point now);
    void update_gpu_shared_lifetime(std::optional<Clock::time_point> dedicated_at);
};
struct Delivery {
    Snapshot snapshot;
    // Discovery metadata is immutable and shared by the worker, latest slot and UI.
    // Every normal delivery retains it, including when an earlier delivery is coalesced away.
    std::shared_ptr<const Catalog> catalog;
    std::uint64_t worker_id{};
};
[[nodiscard]] inline bool accept_delivery(const Delivery &value, std::uint64_t worker_id,
                                          std::uint64_t generation) noexcept {
    return value.worker_id == worker_id && value.snapshot.generation == generation;
}
class SamplingWorker {
  public:
    SamplingWorker(HWND target, UINT message, Latest<Delivery> &destination, SessionPeaks &peaks,
                   DisplayContinuity &continuity, DeviceInventory &devices, CpuSamples &processors,
                   TemperatureCadence &cadence, Settings settings, std::uint64_t generation = 1,
                   std::uint64_t worker_id = 1, bool initially_paused = false);
    ~SamplingWorker();
    SamplingWorker(const SamplingWorker &) = delete;
    SamplingWorker &operator=(const SamplingWorker &) = delete;
    void configure(Settings settings, bool paused, bool reset = true,
                   DeviceRefresh refresh = DeviceRefresh::scan);
    void stop();
    // Borrowed by the UI thread until it stops or replaces this worker.
    [[nodiscard]] HANDLE completion_handle() noexcept {
        return thread_.joinable() ? thread_.native_handle() : nullptr;
    }

  private:
    friend struct CollectorDiscoveryTests;
    friend struct SamplingWorkerTests;
    // Unit tests can block a discovery or provider cycle without reading live hardware.
    struct TestIo {
        Collector::Discover discover;
        std::function<Snapshot(Clock::time_point)> counters;
        std::function<void(Snapshot &, Clock::time_point)> temperatures;
        decltype(&PostMessageW) post = &PostMessageW;
    };
    SamplingWorker(HWND target, UINT message, Latest<Delivery> &destination, SessionPeaks &peaks,
                   DisplayContinuity &continuity, DeviceInventory &devices, CpuSamples &processors,
                   TemperatureCadence &cadence, Settings settings, std::uint64_t generation,
                   std::uint64_t worker_id, bool initially_paused, std::unique_ptr<TestIo> test_io);
    [[nodiscard]] bool current(std::uint64_t generation, const std::stop_token &token);
    bool notify(WPARAM failure_id = 0) const noexcept;
    void run(const std::stop_token &token) noexcept;
    HWND target_;
    UINT message_;
    Latest<Delivery> &destination_;
    SessionPeaks &peaks_;
    DisplayContinuity &continuity_;
    DeviceInventory &known_devices_;
    CpuSamples &cpu_samples_;
    TemperatureCadence &temperature_cadence_;
    std::unique_ptr<TestIo> test_io_;
    std::mutex mutex_;
    std::condition_variable_any changed_;
    Settings settings_;
    bool paused_{};
    std::uint64_t generation_{1}, reset_generation_{1}, gpu_generation_{1}, network_generation_{1};
    std::uint64_t temperature_generation_{1}, discovery_generation_{1};
    const std::uint64_t worker_id_;
    std::jthread thread_;
};
} // namespace loadbar
