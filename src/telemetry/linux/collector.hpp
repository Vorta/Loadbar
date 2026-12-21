#pragma once

#include "model/snapshot.hpp"
#include "platform/linux/system.hpp"
#include "telemetry/linux/discovery.hpp"
#include "telemetry/linux/proc.hpp"
#include "telemetry/linux/temperature.hpp"

#include <array>
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace loadbar::linux_os {
// Per-CPU utilization from /proc/stat over the actual elapsed time between two reads.
class CpuSamples {
  public:
    // The kernel keeps one counter set per CPU number, so a new topology keeps the baselines of
    // the processors that stay in it.
    void configure(const std::vector<Processor> &topology);
    void reset() noexcept;
    // Writes one metric for each known processor. A CPU outside the topology is added as an
    // unmapped processor; a known CPU without a line is unavailable. Returns true when it adds a
    // CPU.
    [[nodiscard]] bool apply(std::vector<Processor> &output, std::span<const CpuLine> lines,
                             Clock::time_point now);
    void fail(std::vector<Processor> &output, const Metric &failure) const;
    [[nodiscard]] const std::vector<Processor> &topology() const noexcept {
        return topology_;
    }

  private:
    void reindex();
    std::vector<Processor> topology_;
    std::map<unsigned, std::size_t> indices_;
    std::map<unsigned, CpuTimes> previous_;
    std::optional<Clock::time_point> previous_time_;
    std::vector<bool> seen_;
};
struct InterfaceCounters {
    std::uint64_t received{}, sent{};
    bool connected{};
};
// A binding failure: the device of the binding is not confirmed. A counter failure: the device
// is confirmed, but a value is not available.
enum class FailureKind : std::uint8_t { binding, counter };
struct ReadFailure {
    FailureKind kind{};
    Error error;
};
template <typename T> using Checked = std::expected<T, ReadFailure>;
// Reads ifindex before and after the counters. The interface is confirmed only when both reads
// give the same valid index and it is the index of the binding. Each other ifindex result is a
// binding failure. A failed or malformed counter or state of a confirmed interface is a counter
// failure. A name whose entry is not an interface folder (`interface_folder`) is not present: a
// binding failure with ENOENT.
[[nodiscard]] Checked<InterfaceCounters> read_interface(const Path &root,
                                                        const InterfaceBinding &binding);
using AttributeReader = std::function<Result<std::string>(const Path &)>;
// The same with another attribute reader, for tests.
[[nodiscard]] Checked<InterfaceCounters>
read_interface(const Path &root, const InterfaceBinding &binding, const AttributeReader &read);
// Download and upload rates of one interface. Counter failures back off after 1, 2, 4, 8 and 16
// seconds and then every 30 seconds, as on Windows. A binding failure has no back-off: the
// collector removes the binding and resets the provider.
class NetworkProvider {
  public:
    using Reader = std::function<Checked<InterfaceCounters>(const InterfaceBinding &)>;
    NetworkProvider(Reader reader, Now now) : reader_(std::move(reader)), now_(std::move(now)) {}
    Checked<std::array<Metric, 2>> sample(const InterfaceBinding &binding);
    void reset() noexcept;

  private:
    Reader reader_;
    Now now_;
    Rate download_, upload_;
    std::optional<InterfaceBinding> interface_;
    std::optional<Error> last_error_;
    Clock::time_point retry_{};
    unsigned delay_{1};
};
struct CollectorIo {
    Path root{"/"};
    Now now{Clock::now};
    // Tests can replace the device scan. Empty means discover_devices(root).
    std::function<Discovery()> discover;
};
// Discovery metadata equality; sampled values are not part of a catalog.
[[nodiscard]] bool same_catalog(const Catalog &left, const Catalog &right);
// Fills the model Snapshot from procfs and sysfs. GPU metrics are unavailable in this build.
class Collector {
  public:
    Collector(Inventory &inventory, TemperatureCadence &cadence, CollectorIo io = {});
    // Applies the settings and restarts the measurement: every baseline and every reading goes,
    // and a device scan binds the devices again. The process-wide temperature cadence stays.
    void configure(const Settings &settings);
    // The periodic and the early device scan. The CPUs and the interface that stay keep their
    // baselines. The disks keep theirs only when the scan is complete and changes the binding of
    // no disk (identity, name, device number and sequence number).
    void rescan();
    [[nodiscard]] Snapshot sample_counters();
    // A disk temperature stays valid only while the disk is the one of the last scan: the disk
    // checks of the counters passed, and the sequence number is the same after the sensor read.
    // The readings go into the snapshot after these checks.
    void sample_temperatures(Snapshot &snapshot);
    [[nodiscard]] const Catalog &catalog() const noexcept {
        return catalog_;
    }
    // A sample removed a binding (a disk, the interface or a temperature source), the disk names
    // in /proc/diskstats differ from the names at the last scan, or a CPU is not in the topology.
    [[nodiscard]] bool rescan_wanted() const noexcept {
        return rescan_wanted_ || temperatures_.rescan_wanted();
    }

  private:
    struct DiskRates {
        std::string name;
        Rate read, write, busy;
    };
    void cpu(Snapshot &snapshot);
    void memory(Snapshot &snapshot);
    void disks(Snapshot &snapshot);
    void network(Snapshot &snapshot);
    void gpu(Snapshot &snapshot) const;
    // The only code that removes the binding of a disk in a sample. The disk loses its baselines
    // and its sensor binding, and it gives no rate and no temperature until the next complete
    // disk scan. It also asks for a scan.
    void reject_disk(DiskReading &reading, const wchar_t *reason);
    // The only code that removes the network binding in a sample. The interface loses its
    // baselines and gives no rate until a scan binds it again. It also asks for a scan.
    void unbind_network(Snapshot &snapshot, const Metric &reason);
    Inventory &inventory_;
    CollectorIo io_;
    Path stat_path_, meminfo_path_, diskstats_path_;
    Catalog catalog_;
    DiskSequences disk_sequences_;
    std::optional<Error> disk_discovery_error_;
    std::optional<Error> network_scan_error_, network_route_error_, network_discovery_error_;
    CpuSamples cpu_samples_;
    std::map<std::wstring, DiskRates, std::less<>> disk_rates_;
    std::optional<Device> network_;
    std::optional<InterfaceBinding> network_binding_;
    NetworkProvider network_provider_;
    TemperatureSources temperatures_;
    Settings settings_;
    bool rescan_wanted_{};
    // The disks that a disk check rejected since the last complete disk scan, with the reason.
    std::map<std::wstring, const wchar_t *, std::less<>> rejected_disks_;
    // Taken before each scan, so a change during the scan asks for another scan.
    std::optional<std::uint64_t> disk_names_;
    // Reused read buffers. Parsed lines borrow from text_ until the next read.
    std::string text_;
    std::vector<CpuLine> cpu_lines_;
    std::vector<DiskLine> disk_lines_;
};
} // namespace loadbar::linux_os
