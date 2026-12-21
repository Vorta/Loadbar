#pragma once

#include "model/model.hpp"

#include <chrono>
#include <filesystem>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>

// Helpers of the Linux telemetry tests. Each test builds a small fake /proc and /sys tree under
// the fixture folder that CTest gives to the runner.
namespace loadbar::linux_test {
void require(bool condition, const char *message);
// The folder of all fixtures. main() sets it from the first argument.
void set_fixture_base(std::filesystem::path base);
class Tree {
  public:
    // Creates an empty tree in a new folder under the fixture base.
    explicit Tree(std::string_view name);
    [[nodiscard]] const std::filesystem::path &root() const noexcept {
        return root_;
    }
    // Writes a file and its parent folders.
    void write(std::string_view path, std::string_view text) const;
    void folder(std::string_view path) const;
    // A symbolic link at `path` that points to `target`, which can be relative.
    void link(std::string_view path, std::string_view target) const;
    // A UNIX socket at `path`. Its open fails with ENXIO, as the open of some sysfs files does.
    void socket(std::string_view path) const;
    void remove(std::string_view path) const;

  private:
    std::filesystem::path root_;
};
// Made-up identifiers: a locally administered EUI-64 and generic interface names. No real
// device has them.
inline constexpr const wchar_t *kNvmeId = L"wwid:eui.0200000000000001";
inline constexpr const char *kRouteHeader =
    "Iface\tDestination\tGateway\tFlags\tRefCnt\tUse\tMetric\tMask\tMTU\tWindow\tIRTT\n";
// A small hybrid machine: CPU 0 and 1 are one performance core with two threads, CPU 2 and 3
// are efficient cores. It has one NVMe disk (nvme0n1, diskseq 1) with hwmon sensors, a loop
// device, the loopback interface, one Wi-Fi interface (wlan0) with the default route and a
// coretemp package sensor.
void write_machine(const Tree &tree);
// /proc/stat with one line for each CPU: the busy time in user and the idle time.
[[nodiscard]] std::string proc_stat(std::initializer_list<std::pair<unsigned, unsigned>> cpus);
// /proc/diskstats with the nvme0n1 line, its partition and loop0.
[[nodiscard]] std::string diskstats(unsigned read, unsigned written, unsigned ticks);
// A clock that moves only when a test moves it.
struct FakeClock {
    Clock::time_point now{std::chrono::seconds(1000)};
    void advance(Clock::duration step) noexcept {
        now += step;
    }
};
} // namespace loadbar::linux_test
