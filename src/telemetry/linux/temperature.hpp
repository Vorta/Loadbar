#pragma once

#include "model/snapshot.hpp"
#include "platform/linux/system.hpp"
#include "telemetry/linux/discovery.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace loadbar::linux_os {
// The clock that stamps observations; tests replace it.
using Now = std::function<Clock::time_point()>;
// Process-owned time of the last CPU read and of the latest drive read. Only the current joined
// worker accesses it, so the one-read-per-interval cap survives resets and worker replacement.
struct TemperatureCadence {
    std::optional<Clock::time_point> cpu, latest_drive;
};
// One hwmon temperature channel. The folder is resolved, so a later hwmon entry with the same
// number is another folder. Each read checks the driver and the exact label again.
struct HwmonSensor {
    Path folder;
    // The channel (for example "temp1"), the driver of the folder and the label of the channel.
    std::string channel, driver, label;
    // The name for details.
    std::wstring name;
};
// The CPU package temperature from hwmon "coretemp" and the composite temperature of each NVMe
// disk from its hwmon entry. All reads are synchronous sysfs reads on the worker. The first Linux
// build reads no device limit (`temp*_max`, `temp*_crit`), so `warning` and `critical` stay empty.
class TemperatureSources {
  public:
    TemperatureSources(TemperatureCadence &cadence, Path root, Now now);
    // Applies the settings and drops every source and reading. The cadence stays, so a sensor
    // is not read sooner than one interval after its last read. Call rescan next.
    void configure(const Settings &settings);
    // Searches the hwmon entries again; the collector calls it on each device scan. `sequences`
    // has the `diskseq` of the disks of the catalog that have one. A source whose sensors
    // change, or that another disk uses now, loses its reading but keeps the cadence.
    void rescan(const Catalog &catalog, bool disk_discovery_failed, const DiskSequences &sequences);
    // Reads each source that is due. `copy_to` puts the readings into a snapshot.
    void sample();
    // The only code that copies a temperature reading into a snapshot. The collector calls it as
    // the last step of the temperature pass, so a source that a check of that pass rejected shows
    // the rejection for each disk of the source.
    void copy_to(Snapshot &snapshot) const;
    // The collector rejected the disk until the next complete disk scan. The source of the disk
    // is rejected (see `reject`), also for the other namespaces of its controller.
    void reject_disk(std::wstring_view disk, std::wstring_view reason);
    // A source was rejected (a bound sensor has another driver or label, or the collector
    // rejected a disk of the source). The next device scan binds it again.
    [[nodiscard]] bool rescan_wanted() const noexcept {
        return rescan_wanted_;
    }

  private:
    // The sensors of the CPU or of one NVMe controller. Each source has at most one read for
    // each interval.
    struct Source {
        std::vector<HwmonSensor> sensors;
        // The runtime power state file of the disk controller. Empty for the CPU source.
        Path power;
        // Why there is no sensor. Used only while `sensors` is empty.
        TemperatureReading missing;
        TemperatureReading reading;
        Clock::time_point next{};
        std::optional<Clock::time_point> last_attempt;
        unsigned failures{};
        // A check of the binding failed. The source gets no read until a scan binds it again.
        bool rejected{};
        // The identity and the sequence number of each disk that the reading belongs to.
        std::map<std::wstring, std::optional<std::uint64_t>, std::less<>> disks;
    };
    // One shown disk. The NVMe namespaces of one controller share the source of the controller.
    struct Drive {
        Device device;
        // The resolved hwmon folder of the controller, which is the key of its source. Empty
        // when the disk has no sensor; `missing` then tells why.
        Path source;
        TemperatureReading missing;
    };
    [[nodiscard]] bool due(const Source &source, const std::optional<Clock::time_point> &last,
                           Clock::time_point now) const noexcept;
    Clock::time_point read(Source &source);
    // True for the runtime power states "active" and "unsupported" (no runtime power
    // management): a read cannot wake the controller then. Else the reading tells why. `read`
    // calls it just before each sensor file of a controller.
    bool awake(Source &source);
    // The only code that removes the binding of a source in a sample. The source loses its
    // reading, shows the reason as unavailable, gets no read until `rescan` binds it again, and
    // asks for a scan.
    void reject(Source &source, std::wstring_view reason);
    void back_off(Source &source, Clock::time_point now);
    // The binding changed, or the source was rejected, so the reading goes: unavailable without a
    // sensor, else awaiting a read. The retry policy starts again. The process-wide cadence stays.
    void rebind(Source &source, std::wstring_view name);
    void bind_cpu();
    void bind_drive(Drive &drive, std::optional<std::uint64_t> sequence);
    TemperatureCadence &cadence_;
    Path root_;
    Now now_;
    Clock::duration interval_{std::chrono::seconds(1)};
    bool enabled_{true}, gpu_visible_{true}, cpu_bound_{}, rescan_wanted_{};
    HiddenDiskIds hidden_disks_;
    Source cpu_;
    std::map<std::wstring, Drive, std::less<>> drives_;
    std::map<Path, Source> controllers_;
};
} // namespace loadbar::linux_os
