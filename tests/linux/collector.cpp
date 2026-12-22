// Linux only. The guard leaves an empty translation unit for the Windows clang-tidy target,
// which reads every .cpp file under src/ and tests/ with Windows flags.
#if defined(__linux__)
#include "telemetry/linux/collector.hpp"
#include "fixture.hpp"

#include <array>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <format>
#include <functional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {
using loadbar::Gauge;
using loadbar::Status;
using loadbar::linux_test::diskstats;
using loadbar::linux_test::FakeClock;
using loadbar::linux_test::kNvmeId;
using loadbar::linux_test::kRouteHeader;
using loadbar::linux_test::proc_stat;
using loadbar::linux_test::require;
using loadbar::linux_test::Tree;
using namespace std::chrono_literals;
namespace os = loadbar::linux_os;

constexpr const char *kReceived = "sys/class/net/wlan0/statistics/rx_bytes";
constexpr const char *kSent = "sys/class/net/wlan0/statistics/tx_bytes";
constexpr const wchar_t *kNoDevice = L"Select an available, unambiguous device in Settings";
constexpr const wchar_t *kDiskChanged = L"Disk changed since the last device scan";
constexpr const wchar_t *kInterfaceChanged =
    L"Network interface changed since the last device scan";
os::CollectorIo fake_io(const Tree &tree, FakeClock &clock) {
    os::CollectorIo io;
    io.root = tree.root();
    io.now = [&clock] { return clock.now; };
    return io;
}
// A collector over the fake machine and a fake clock.
struct Machine {
    explicit Machine(std::string_view name)
        : tree(name), collector(inventory, cadence, fake_io(tree, clock)) {
        loadbar::linux_test::write_machine(tree);
    }
    loadbar::Snapshot sample() {
        clock.advance(1s);
        return collector.sample_counters();
    }
    Tree tree;
    FakeClock clock;
    os::Inventory inventory;
    os::TemperatureCadence cadence;
    os::Collector collector;
};
const loadbar::Metric &gauge(const loadbar::Snapshot &snapshot, Gauge kind) {
    return snapshot.gauges[static_cast<std::size_t>(kind)];
}
bool valid(const loadbar::Metric &metric, double expected) {
    return metric.status == Status::valid && std::abs(metric.value - expected) < 1e-6;
}
void rate_tests() {
    Machine machine("collector-rates");
    machine.collector.configure({});
    const auto first = machine.sample();
    require(first.processors.size() == 4 && first.disks.size() == 1, "One reading for each device");
    for (const auto &processor : first.processors) {
        require(processor.utilization.status == Status::warming_up, "The first CPU sample primes");
    }
    require(first.disks[0].read.status == Status::warming_up &&
                gauge(first, Gauge::download).status == Status::warming_up,
            "The first disk and network samples prime");

    machine.tree.write("proc/stat", proc_stat({{50, 50}, {0, 100}, {100, 0}, {25, 75}}));
    machine.tree.write("proc/diskstats", diskstats(2048, 4096, 250));
    machine.tree.write(kReceived, "3000\n");
    machine.tree.write(kSent, "1500\n");
    const auto second = machine.sample();
    const std::vector<double> busy{50, 0, 100, 25};
    for (unsigned index = 0; index < 4; ++index) {
        const auto &metric = second.processors[index].utilization;
        require(valid(metric, busy[index]), "CPU utilization over two samples");
        require(metric.identity == std::format(L"processor:0,{}", index), "CPU identity");
    }
    const auto &disk = second.disks[0];
    require(valid(disk.read, 2048 * 512) && valid(disk.write, 4096 * 512),
            "Disk throughput in bytes per second");
    require(valid(disk.active, 25) && disk.active.unit == loadbar::Unit::percent,
            "Disk active time");
    require(disk.read.identity == kNvmeId && disk.active.identity == kNvmeId, "Disk identity");
    require(valid(gauge(second, Gauge::download), 2000) &&
                valid(gauge(second, Gauge::upload), 1000),
            "Network rates");
    require(second.network_label == L"wlan0" && gauge(second, Gauge::download).identity == L"wlan0",
            "Network identity");
    require(valid(gauge(second, Gauge::ram), 75) && second.ram_total_bytes == 16ULL << 30U &&
                valid(second.ram_used_bytes, static_cast<double>(12ULL << 30U)),
            "Physical memory");
    const auto &gpu = gauge(second, Gauge::gpu_3d);
    require(gpu.status == Status::unavailable &&
                gpu.detail == L"GPU metrics are not collected in the Linux build" &&
                second.gpu_label == L"GPU",
            "GPU metrics are not available");

    // Counters that go back give a new baseline, then valid values again.
    machine.tree.write("proc/stat", proc_stat({{10, 10}, {10, 10}, {10, 10}, {10, 10}}));
    machine.tree.write("proc/diskstats", diskstats(100, 4096, 250));
    machine.tree.write(kReceived, "10\n");
    const auto back = machine.sample();
    for (const auto &processor : back.processors) {
        require(processor.utilization.status == Status::warming_up &&
                    processor.utilization.detail == L"CPU counters went back; new baseline",
                "CPU counters that go back");
    }
    require(back.disks[0].read.status == Status::warming_up && valid(back.disks[0].write, 0),
            "A disk counter that goes back");
    require(gauge(back, Gauge::download).status == Status::warming_up &&
                valid(gauge(back, Gauge::upload), 0),
            "A network counter that goes back");
    machine.tree.write("proc/stat", proc_stat({{20, 20}, {20, 20}, {20, 20}, {20, 20}}));
    const auto again = machine.sample();
    for (const auto &processor : again.processors) {
        require(valid(processor.utilization, 50), "CPU utilization after a new baseline");
    }
}
// /proc/stat with the same user, idle and iowait time on each of the four CPUs.
std::string cpu_times(unsigned user, unsigned idle, unsigned iowait) {
    std::string text = "cpu 0 0 0 0 0 0 0 0 0 0\n";
    for (unsigned cpu = 0; cpu < 4; ++cpu) {
        text += std::format("cpu{} {} 0 0 {} {} 0 0 0 0 0\n", cpu, user, idle, iowait);
    }
    return text;
}
void cpu_counter_tests() {
    Machine machine("collector-cpu-counters");
    machine.collector.configure({});
    machine.tree.write("proc/stat", cpu_times(100, 100, 50));
    static_cast<void>(machine.sample());
    // iowait goes back by 40 while user and idle grow by 50, so both sums still grow.
    machine.tree.write("proc/stat", cpu_times(150, 150, 10));
    const auto back = machine.sample();
    for (const auto &processor : back.processors) {
        require(processor.utilization.status == Status::warming_up &&
                    processor.utilization.detail == L"CPU counters went back; new baseline",
                "One CPU counter that goes back gives a new baseline");
    }
    machine.tree.write("proc/stat", cpu_times(200, 200, 10));
    const auto again = machine.sample();
    require(valid(again.processors[0].utilization, 50), "Utilization from the new baseline");
}
void failure_tests() {
    Machine machine("collector-failures");
    machine.collector.configure({});
    static_cast<void>(machine.sample());
    machine.tree.write("proc/stat", "garbage\n");
    machine.tree.remove("proc/meminfo");
    machine.tree.write("proc/diskstats", "259 0 nvme0n1 1 2\n");
    machine.tree.write(kReceived, "many\n");
    const auto broken = machine.sample();
    require(broken.processors.size() == 4, "A CPU failure keeps the processors");
    for (const auto &processor : broken.processors) {
        require(processor.utilization.status == Status::error, "Malformed /proc/stat");
    }
    require(gauge(broken, Gauge::ram).status == Status::unavailable &&
                broken.ram_used_bytes.status == Status::unavailable,
            "A missing /proc/meminfo");
    const auto &disk = broken.disks[0];
    require(disk.read.status == Status::error && disk.write.status == Status::error &&
                disk.active.status == Status::error,
            "Malformed /proc/diskstats");
    require(gauge(broken, Gauge::download).status == Status::error, "Malformed interface counter");

    loadbar::linux_test::write_machine(machine.tree);
    machine.tree.write("proc/stat", proc_stat({{10, 10}, {10, 10}, {10, 10}, {10, 10}}));
    const auto fixed = machine.sample();
    require(valid(fixed.processors[0].utilization, 50), "The CPU baseline survives a failure");
    require(valid(gauge(fixed, Gauge::ram), 75) && valid(fixed.disks[0].read, 0),
            "Memory and disk recover");
    require(gauge(fixed, Gauge::download).status == Status::warming_up,
            "The network rate primes again after a failure");
}
void processor_change_tests() {
    Machine machine("collector-processors");
    machine.collector.configure({});
    static_cast<void>(machine.sample());
    machine.tree.write("proc/stat", proc_stat({{1, 1}, {1, 1}, {1, 1}}));
    const auto offline = machine.sample();
    const auto &absent = offline.processors[3].utilization;
    require(absent.status == Status::unavailable &&
                absent.detail == L"Logical processor counter absent",
            "An offline CPU");
    machine.tree.write("proc/stat", proc_stat({{2, 2}, {2, 2}, {2, 2}, {2, 2}, {2, 2}}));
    const auto added = machine.sample();
    require(added.processors.size() == 5 && !added.processors[4].mapped &&
                added.processors[4].utilization.identity == L"processor:0,4" &&
                machine.collector.rescan_wanted(),
            "A CPU outside the topology is unmapped and asks for a scan");
    require(added.processors[3].utilization.status == Status::warming_up &&
                valid(added.processors[0].utilization, 50),
            "A CPU that returns primes again");
    // A complete scan removes the CPU that only /proc/stat showed.
    machine.tree.write("proc/stat", proc_stat({{3, 3}, {3, 3}, {3, 3}, {3, 3}}));
    machine.collector.rescan();
    const auto pruned = machine.sample();
    require(pruned.processors.size() == 4 && valid(pruned.processors[0].utilization, 50) &&
                !machine.collector.rescan_wanted(),
            "A scan removes an unmapped CPU, and the others keep their baselines");
}
// The worker sends a new catalog when only the low-power mark of a processor changes.
void catalog_mark_tests() {
    loadbar::Catalog before;
    before.processors.push_back({{0, 0}, 0, true, {}, 0U});
    auto after = before;
    require(os::same_catalog(before, after), "Equal catalogs");
    after.processors.front().low_power = true;
    require(!os::same_catalog(before, after), "A new low-power mark gives a new catalog");
}
// A settings change during a failed disk scan. The baseline from before it does not come back.
void disk_failure_tests() {
    Machine machine("collector-disk-failure");
    loadbar::Settings settings;
    machine.collector.configure(settings);
    static_cast<void>(machine.sample());
    machine.tree.write("sys/block/nvme0n1/diskseq", "x\n");
    settings.hidden_disks = {kNvmeId};
    machine.collector.configure(settings);
    static_cast<void>(machine.sample());
    machine.tree.write("proc/diskstats", diskstats(1000, 0, 0));
    settings.hidden_disks.clear();
    machine.collector.configure(settings);
    const auto failed = machine.sample();
    require(failed.disks[0].read.status == Status::error, "The disk scan fails");
    machine.tree.write("sys/block/nvme0n1/diskseq", "1\n");
    machine.collector.rescan();
    require(machine.sample().disks[0].read.status == Status::warming_up,
            "A disk that was hidden and shown again during a failed scan primes again");
    // A scan fails while the disk is shown. No rate spans the failed time.
    static_cast<void>(machine.sample());
    machine.tree.write("sys/block/nvme0n1/diskseq", "x\n");
    machine.collector.rescan();
    require(machine.sample().disks[0].read.status == Status::error, "The disk scan fails again");
    machine.tree.write("sys/block/nvme0n1/diskseq", "1\n");
    machine.collector.rescan();
    machine.tree.write("proc/diskstats", diskstats(4000, 0, 0));
    require(machine.sample().disks[0].read.status == Status::warming_up,
            "No rate across a failed disk scan");
}
// A shorter interval restarts the measurement, so no old reading stays current.
void interval_tests() {
    Machine machine("collector-interval");
    loadbar::Settings settings;
    settings.interval_ms = 5000;
    machine.collector.configure(settings);
    auto first = machine.sample();
    machine.collector.sample_temperatures(first);
    require(first.cpu_temperature.metric.status == Status::valid, "A CPU temperature");
    machine.tree.write("sys/class/hwmon/hwmon9/temp1_input", "85000\n");
    machine.tree.write("proc/stat", proc_stat({{50, 50}, {50, 50}, {50, 50}, {50, 50}}));
    settings.interval_ms = 250;
    machine.collector.configure(settings);
    machine.clock.advance(250ms);
    auto restarted = machine.collector.sample_counters();
    machine.collector.sample_temperatures(restarted);
    require(restarted.cpu_temperature.metric.status == Status::warming_up &&
                restarted.processors[0].utilization.status == Status::warming_up,
            "A new interval restarts the measurement");
    machine.clock.advance(750ms);
    auto next = machine.collector.sample_counters();
    machine.collector.sample_temperatures(next);
    require(valid(next.cpu_temperature.metric, 85), "A read one second after the last read");
}
// A scan removes CPU 3 before a sample finds it absent. Then the CPU returns.
void processor_scan_tests() {
    Machine machine("collector-processor-scan");
    loadbar::Settings settings;
    machine.collector.configure(settings);
    static_cast<void>(machine.sample());
    machine.tree.write("sys/devices/system/cpu/online", "0-2\n");
    machine.tree.write("proc/stat", proc_stat({{1, 1}, {1, 1}, {1, 1}}));
    machine.collector.rescan();
    machine.tree.write("sys/devices/system/cpu/online", "0-3\n");
    machine.tree.write("proc/stat", proc_stat({{5, 5}, {5, 5}, {5, 5}, {5, 5}}));
    machine.collector.rescan();
    const auto back = machine.sample();
    require(back.processors.size() == 4 && back.processors[3].mapped &&
                back.processors[3].utilization.status == Status::warming_up,
            "A scan that removes a CPU removes its baseline");
    require(valid(back.processors[0].utilization, 50), "A CPU that stays keeps its baseline");
}
void disk_change_tests() {
    Machine machine("collector-disks");
    loadbar::Settings settings;
    machine.collector.configure(settings);
    static_cast<void>(machine.sample());
    machine.tree.write("proc/diskstats", "   7 0 loop0 1 0 8 1 0 0 0 0 0 1 1\n");
    const auto gone = machine.sample();
    require(gone.disks.size() == 1 && gone.disks[0].read.status == Status::unavailable &&
                gone.disks[0].read.detail == L"Disk is not present in /proc/diskstats",
            "A disk that went away is unavailable");
    require(machine.collector.rescan_wanted(), "A disk that went away asks for a scan");
    machine.tree.remove("sys/block/nvme0n1");
    machine.collector.rescan();
    const auto empty = machine.sample();
    require(machine.collector.catalog().disks.empty() && empty.disks.empty() &&
                empty.disk_discovery.detail == L"No physical disk discovered",
            "A scan removes the disk");
    require(!machine.collector.rescan_wanted(), "A scan clears the request");

    loadbar::linux_test::write_machine(machine.tree);
    static_cast<void>(machine.sample());
    require(machine.collector.rescan_wanted(), "A new block device asks for a scan");
    machine.collector.rescan();
    const auto back = machine.sample();
    require(back.disks.size() == 1 && back.disks[0].read.status == Status::warming_up,
            "A disk that came back primes again");

    settings.hidden_disks = {kNvmeId};
    machine.collector.configure(settings);
    auto hidden = machine.sample();
    machine.collector.sample_temperatures(hidden);
    const auto &disk = hidden.disks[0];
    const bool unread = disk.read.timestamp == loadbar::Clock::time_point{};
    require(disk.read.status == Status::unavailable && unread, "A hidden disk has no counters");
    require(disk.temperature.metric.status == Status::unavailable &&
                disk.temperature.metric.detail.empty(),
            "A hidden disk has no temperature reading");
}
void disk_sequence_tests() {
    Machine machine("collector-disk-sequence");
    loadbar::Settings settings;
    machine.collector.configure(settings);
    static_cast<void>(machine.sample());
    // Another disk gets the name and the device number of the first one.
    machine.tree.write("sys/block/nvme0n1/diskseq", "2\n");
    machine.tree.write("sys/block/nvme0n1/wwid", "eui.0200000000000002\n");
    machine.tree.write("proc/diskstats", diskstats(2048, 0, 0));
    const auto replaced = machine.sample();
    const auto &disk = replaced.disks[0];
    require(disk.id == kNvmeId && disk.read.status == Status::unavailable &&
                disk.read.detail == kDiskChanged,
            "No counters of another disk under the old identity");
    require(machine.collector.rescan_wanted(), "A changed disk asks for a scan");
    machine.collector.rescan();
    const auto rebound = machine.sample();
    require(rebound.disks[0].id == L"wwid:eui.0200000000000002" &&
                rebound.disks[0].read.status == Status::warming_up,
            "The scan binds the new disk");

    // The same identity with a new sequence number, found by a scan before a sample.
    machine.tree.write("sys/block/nvme0n1/diskseq", "3\n");
    machine.collector.rescan();
    machine.tree.write("proc/diskstats", diskstats(4096, 0, 0));
    require(machine.sample().disks[0].read.status == Status::warming_up,
            "A scan that finds a new sequence number removes the baseline");

    // A scan that changes no disk keeps the baselines, also when a label changes.
    machine.tree.write("sys/block/nvme0n1/device/model", "Other label\n");
    machine.collector.rescan();
    machine.tree.write("proc/diskstats", diskstats(6144, 0, 0));
    require(valid(machine.sample().disks[0].read, 2048 * 512),
            "A scan that changes only a label keeps the baselines");

    // Two records with one number make the text malformed. The disk gets the read error for
    // this sample and keeps its baseline, its binding and its temperature.
    auto twice = diskstats(7000, 0, 0);
    twice += " 259 0 nvme0n1 1 0 9500 1 1 0 0 1 0 0 2 0 0 0 0 0 0\n";
    machine.tree.write("proc/diskstats", twice);
    auto duplicate = machine.sample();
    machine.collector.sample_temperatures(duplicate);
    require(duplicate.disks[0].read.status == Status::error &&
                duplicate.disks[0].temperature.metric.status == Status::valid &&
                !machine.collector.rescan_wanted(),
            "Two records of one disk are a read error");
    machine.tree.write("proc/diskstats", diskstats(10240, 0, 0));
    require(valid(machine.sample().disks[0].read, 2048 * 512), "The baseline after two records");

    // The kernel gave a sequence number, so a scan without one fails. A new number after it
    // cannot confirm the old disk.
    machine.tree.remove("sys/block/nvme0n1/diskseq");
    machine.collector.rescan();
    require(machine.sample().disks[0].read.status == Status::error,
            "A disk without diskseq fails the scan after the kernel gave one");
    machine.tree.write("sys/block/nvme0n1/diskseq", "4\n");
    machine.tree.write("proc/diskstats", diskstats(12288, 0, 0));
    require(machine.sample().disks[0].read.status == Status::error,
            "No rate across a disk without a sequence number");
    machine.collector.rescan();
    require(machine.sample().disks[0].read.status == Status::warming_up,
            "The scan binds the new sequence number");
}
// A kernel that never gave a sequence number: the name and the number decide. The temperatures
// are off, so only the disk check can ask for a scan.
void disk_without_sequence_tests() {
    Machine machine("collector-disk-without-sequence");
    machine.tree.remove("sys/block/nvme0n1/diskseq");
    loadbar::Settings settings;
    settings.show_temperatures = false;
    machine.collector.configure(settings);
    static_cast<void>(machine.sample());
    machine.tree.write("proc/diskstats", diskstats(2048, 0, 0));
    require(valid(machine.sample().disks[0].read, 2048 * 512), "A disk without diskseq");
    // A failed disk scan restarts the rates, also when no binding changes.
    machine.tree.write("sys/block/nvme0n1/hidden", "x\n");
    machine.collector.rescan();
    machine.tree.write("sys/block/nvme0n1/hidden", "0\n");
    machine.collector.rescan();
    machine.tree.write("proc/diskstats", diskstats(4096, 0, 0));
    require(machine.sample().disks[0].read.status == Status::warming_up,
            "No rate across a failed disk scan without diskseq");
    // The names stay in their order, so only the disk check asks for the scan.
    std::string swapped = " 259 1 nvme0n1 1 0 9 1 1 0 0 1 0 0 2 0 0 0 0 0 0\n";
    swapped += " 259 0 nvme0n1p1 1 0 8 1 0 0 0 0 0 1 1 0 0 0 0 0 0\n";
    swapped += "   7 0 loop0 1 0 8 1 0 0 0 0 0 1 1\n";
    machine.tree.write("proc/diskstats", swapped);
    require(machine.sample().disks[0].read.detail == kDiskChanged &&
                machine.collector.rescan_wanted(),
            "Another device with the number of the disk asks for a scan");
}
// Linux before 6.1 gives no device number to a hidden disk (an NVMe multipath path), so its
// record in /proc/diskstats has 0:0. Two such records next to two disks (the Codex scenario).
void hidden_path_tests() {
    Machine machine("collector-hidden-paths");
    const std::string disk = "sys/block/nvme1n1/";
    machine.tree.write(disk + "size", "1000\n");
    machine.tree.write(disk + "dev", "259:5\n");
    machine.tree.write(disk + "wwid", "eui.0200000000000003\n");
    machine.tree.write(disk + "diskseq", "2\n");
    machine.tree.folder(disk + "device");
    machine.tree.write("sys/block/nvme0c0n1/hidden", "1\n");
    machine.tree.write("sys/block/nvme0c1n1/hidden", "1\n");
    const auto records = [](unsigned read) {
        auto text = diskstats(read, 0, 0);
        text += std::format(" 259 5 nvme1n1 1 0 {} 1 0 0 0 0 0 1 1 0 0 0 0 0 0\n", read);
        text += "   0 0 nvme0c0n1 1 0 8 1 0 0 0 0 0 1 1 0 0 0 0 0 0\n";
        return text + "   0 0 nvme0c1n1 1 0 8 1 0 0 0 0 0 1 1 0 0 0 0 0 0\n";
    };
    machine.tree.write("proc/diskstats", records(0));
    machine.collector.configure({});
    static_cast<void>(machine.sample());
    machine.tree.write("proc/diskstats", records(2048));
    const auto second = machine.sample();
    require(second.disks.size() == 2 && valid(second.disks[0].read, 2048 * 512) &&
                valid(second.disks[1].read, 2048 * 512),
            "Two disks keep their rates next to two hidden paths with 0:0");
}
// The temperature of a disk that the disk checks reject.
void disk_temperature_tests() {
    Machine machine("collector-disk-temperature");
    loadbar::Settings settings;
    machine.collector.configure(settings);
    auto first = machine.sample();
    machine.collector.sample_temperatures(first);
    require(first.disks[0].temperature.metric.status == Status::valid, "A disk temperature");
    // Another disk gets the name, the number and the controller of the first one.
    machine.tree.write("sys/block/nvme0n1/diskseq", "2\n");
    auto replaced = machine.sample();
    machine.collector.sample_temperatures(replaced);
    const auto &other = replaced.disks[0].temperature.metric;
    require(other.status == Status::unavailable && other.detail == kDiskChanged,
            "No temperature of another disk under the old identity");
    // The disk changes after its counters and before its temperature.
    machine.collector.rescan();
    static_cast<void>(machine.sample());
    auto late = machine.sample();
    require(late.disks[0].read.status == Status::valid, "The counters of the disk");
    machine.tree.write("sys/block/nvme0n1/diskseq", "3\n");
    machine.collector.sample_temperatures(late);
    const auto &changed = late.disks[0].temperature.metric;
    require(changed.status == Status::unavailable && changed.detail == kDiskChanged &&
                late.disks[0].read.detail == kDiskChanged &&
                late.disks[0].active.status == Status::unavailable &&
                machine.collector.rescan_wanted(),
            "No temperature and no rate of a disk that changed before the sensor read");
    // A disk that is not in /proc/diskstats has no temperature either.
    machine.collector.rescan();
    machine.tree.write("proc/diskstats", "   7 0 loop0 1 0 8 1 0 0 0 0 0 1 1\n");
    auto gone = machine.sample();
    machine.collector.sample_temperatures(gone);
    const auto &absent = gone.disks[0].temperature.metric;
    require(absent.status == Status::unavailable &&
                absent.detail == L"Disk is not present in /proc/diskstats",
            "No temperature of a disk that went away");
}
// Two namespaces of one controller. One changes after the counters and before its temperature
// check, so the source goes, and each namespace shows it in the same sample.
void namespace_rejection_tests() {
    Machine machine("collector-namespace-rejection");
    const std::string controller = "sys/devices/nvme0/";
    machine.tree.write(controller + "hwmon4/name", "nvme\n");
    machine.tree.write(controller + "hwmon4/temp1_label", "Composite\n");
    machine.tree.write(controller + "hwmon4/temp1_input", "32850\n");
    machine.tree.write(controller + "device/power/runtime_status", "active\n");
    machine.tree.remove("sys/block/nvme0n1/device");
    machine.tree.link("sys/block/nvme0n1/device", "../../devices/nvme0");
    machine.tree.write("sys/block/nvme0n2/size", "1000\n");
    machine.tree.write("sys/block/nvme0n2/dev", "259:2\n");
    machine.tree.write("sys/block/nvme0n2/diskseq", "2\n");
    machine.tree.write("sys/block/nvme0n2/wwid", "eui.0200000000000002\n");
    machine.tree.link("sys/block/nvme0n2/device", "../../devices/nvme0");
    machine.tree.write("proc/diskstats",
                       diskstats(0, 0, 0) + " 259 2 nvme0n2 1 0 8 1 0 0 0 0 0 1 1 0 0 0 0 0 0\n");
    machine.collector.configure({});
    auto first = machine.sample();
    machine.collector.sample_temperatures(first);
    require(first.disks.size() == 2 && valid(first.disks[0].temperature.metric, 32.85) &&
                valid(first.disks[1].temperature.metric, 32.85),
            "Two namespaces show the temperature of their controller");
    auto late = machine.sample();
    machine.tree.write("sys/block/nvme0n2/diskseq", "3\n");
    machine.collector.sample_temperatures(late);
    for (const auto &disk : late.disks) {
        require(disk.temperature.metric.status == Status::unavailable &&
                    disk.temperature.metric.detail == kDiskChanged,
                "Each namespace of a rejected controller shows the rejection in the same sample");
    }
}
// The disk goes away after its counters and before its temperature read, so the sensor read
// fails. The check after the sensor read still runs.
void disk_removal_tests() {
    Machine machine("collector-disk-removal");
    machine.collector.configure({});
    static_cast<void>(machine.sample());
    auto removed = machine.sample();
    require(removed.disks[0].read.status == Status::valid, "The rates of the disk");
    machine.tree.remove("sys/block/nvme0n1");
    machine.collector.sample_temperatures(removed);
    require(removed.disks[0].temperature.metric.status != Status::valid &&
                removed.disks[0].read.detail == kDiskChanged && machine.collector.rescan_wanted(),
            "No rate of a disk that went away before its temperature read");
}
// A diskseq read that fails one time. The disk has no rate and no temperature until the scan.
void disk_rejection_tests() {
    Machine machine("collector-disk-rejection");
    machine.collector.configure({});
    auto first = machine.sample();
    machine.collector.sample_temperatures(first);
    require(first.disks[0].temperature.metric.status == Status::valid, "A disk temperature");
    machine.tree.remove("sys/block/nvme0n1/diskseq");
    machine.tree.folder("sys/block/nvme0n1/diskseq");
    auto failed = machine.sample();
    machine.collector.sample_temperatures(failed);
    require(failed.disks[0].read.detail == kDiskChanged && machine.collector.rescan_wanted(),
            "A diskseq that cannot be read");
    machine.tree.remove("sys/block/nvme0n1/diskseq");
    machine.tree.write("sys/block/nvme0n1/diskseq", "1\n");
    auto later = machine.sample();
    machine.collector.sample_temperatures(later);
    require(later.disks[0].read.status == Status::unavailable &&
                later.disks[0].temperature.metric.status == Status::unavailable,
            "No rate and no temperature of a rejected disk before the scan");
    machine.collector.rescan();
    require(machine.sample().disks[0].read.status == Status::warming_up,
            "The scan binds the disk again, and its rates prime");
    // The read fails only in the check after the sensor read. The rejection lasts until the scan.
    auto late = machine.sample();
    machine.tree.remove("sys/block/nvme0n1/diskseq");
    machine.tree.folder("sys/block/nvme0n1/diskseq");
    machine.collector.sample_temperatures(late);
    machine.tree.remove("sys/block/nvme0n1/diskseq");
    machine.tree.write("sys/block/nvme0n1/diskseq", "1\n");
    auto next = machine.sample();
    machine.collector.sample_temperatures(next);
    require(late.disks[0].read.detail == kDiskChanged &&
                next.disks[0].read.status == Status::unavailable &&
                next.disks[0].temperature.metric.status == Status::unavailable,
            "A rejection after the sensor read lasts until the scan");
}
// The interval is 5 seconds, so the scan comes before the next read of the sensor.
void rejected_temperature_tests() {
    Machine machine("collector-rejected-temperature");
    loadbar::Settings settings;
    settings.interval_ms = 5000;
    machine.collector.configure(settings);
    auto first = machine.sample();
    machine.collector.sample_temperatures(first);
    require(first.disks[0].temperature.metric.status == Status::valid, "A disk temperature");
    machine.tree.remove("sys/block/nvme0n1/diskseq");
    machine.tree.folder("sys/block/nvme0n1/diskseq");
    auto failed = machine.sample();
    machine.collector.sample_temperatures(failed);
    machine.tree.remove("sys/block/nvme0n1/diskseq");
    machine.tree.write("sys/block/nvme0n1/diskseq", "1\n");
    machine.collector.rescan();
    auto after = machine.sample();
    machine.collector.sample_temperatures(after);
    require(failed.disks[0].temperature.metric.status == Status::unavailable &&
                after.disks[0].temperature.metric.status == Status::warming_up,
            "No temperature from before a rejection after the scan");
}
// Each failure of the index reads is a binding failure. A failure of a value of the confirmed
// interface is a counter failure.
void interface_read_tests() {
    const Tree tree("collector-interface");
    loadbar::linux_test::write_machine(tree);
    const os::InterfaceBinding wlan{"wlan0", 3};
    require(os::read_interface(tree.root(), wlan).has_value(), "An interface that stays");
    const auto binding = [](const os::Checked<os::InterfaceCounters> &counters) {
        return !counters && counters.error().kind == os::FailureKind::binding;
    };
    require(binding(os::read_interface(tree.root(), {"wlan0", 4})),
            "An interface with another index than the binding");
    // The final index read gives another index, or it fails.
    const std::array<os::Result<std::string>, 2> finals{
        os::Result<std::string>("7"), std::unexpected(os::Error{L"Read failure", EIO})};
    for (const auto &final : finals) {
        unsigned index_reads = 0;
        const os::AttributeReader replaced = [&](const std::filesystem::path &path) {
            if (path.filename() == "ifindex" && index_reads++ != 0) {
                return final;
            }
            return os::read_attribute(path);
        };
        require(binding(os::read_interface(tree.root(), wlan, replaced)) && index_reads == 2,
                "No counters when the final index read differs or fails");
    }
    tree.write("sys/class/net/wlan0/ifindex", "2147483651\n");
    require(binding(os::read_interface(tree.root(), {"wlan0", 2147483651})),
            "An index outside the int range is malformed");
    tree.write("sys/class/net/wlan0/ifindex", "3\n");
    const auto counter = [](const os::Checked<os::InterfaceCounters> &counters) {
        return !counters && counters.error().kind == os::FailureKind::counter;
    };
    tree.remove(kReceived);
    tree.folder(kReceived);
    require(counter(os::read_interface(tree.root(), wlan)),
            "A counter that cannot be read is a counter failure");
    tree.remove(kReceived);
    tree.write(kReceived, "1000\n");
    // The sample check of the wanted interface reads the state first, so this read is direct.
    tree.write("sys/class/net/wlan0/operstate", "bad\n");
    require(counter(os::read_interface(tree.root(), wlan)),
            "An unknown operational state is a counter failure, not a disconnection");
}
// The final index read of a sample fails. The rx_bytes file is a FIFO, so the test changes the
// index file while the sample waits for the counter. The binding goes until the next scan.
void network_binding_failure_tests() {
    Machine machine("collector-network-binding-failure");
    loadbar::Settings settings;
    settings.network_id = L"wlan0";
    machine.collector.configure(settings);
    static_cast<void>(machine.sample());
    const auto index = machine.tree.root() / "sys/class/net/wlan0/ifindex";
    const auto fifo = machine.tree.root() / kReceived;
    std::filesystem::remove(fifo);
    require(::mkfifo(fifo.c_str(), 0600) == 0, "Make a fixture FIFO");
    ssize_t written = -1;
    std::thread writer([&index, &fifo, &written] {
        // The open succeeds only while the sample waits in its open of the FIFO.
        for (int attempt = 0; attempt < 5000; ++attempt) {
            const os::FileDescriptor input(::open(fifo.c_str(), O_WRONLY | O_NONBLOCK | O_CLOEXEC));
            if (input) {
                std::filesystem::remove(index);
                std::filesystem::create_directory(index);
                written = ::write(input.get(), "3000\n", 5);
                return;
            }
            std::this_thread::sleep_for(1ms);
        }
    });
    const auto failed = machine.sample();
    writer.join();
    require(written == 5 && gauge(failed, Gauge::download).status == Status::error &&
                machine.collector.rescan_wanted(),
            "A failed final index read removes the binding and asks for a scan");
    std::filesystem::remove(index);
    std::filesystem::remove(fifo);
    loadbar::linux_test::write_machine(machine.tree);
    const auto restored = gauge(machine.sample(), Gauge::download);
    require(restored.status == Status::unavailable && restored.detail == kInterfaceChanged,
            "No rate before the scan, also when the interface is as before");
    machine.collector.rescan();
    require(gauge(machine.sample(), Gauge::download).status == Status::warming_up,
            "The scan binds the interface again, and its rate primes");
}
void network_appearance_tests() {
    Machine machine("collector-network-appearance");
    loadbar::Settings settings;
    machine.tree.remove("sys/class/net/wlan0");
    machine.tree.write("proc/net/route", kRouteHeader);
    machine.collector.configure(settings);
    static_cast<void>(machine.sample());
    static_cast<void>(machine.sample());
    require(!machine.collector.rescan_wanted(), "No interface and no change");
    // The interface comes back with its default route while no interface is bound.
    loadbar::linux_test::write_machine(machine.tree);
    const auto unbound = machine.sample();
    require(gauge(unbound, Gauge::download).detail == kNoDevice &&
                machine.collector.rescan_wanted(),
            "A new default interface asks for a scan");
    machine.collector.rescan();
    require(gauge(machine.sample(), Gauge::download).status == Status::warming_up,
            "The scan binds the new interface");
}
void write_ethernet(const Tree &tree) {
    const std::string base = "sys/class/net/eth0/";
    tree.write(base + "type", "1\n");
    tree.write(base + "ifindex", "2\n");
    tree.write(base + "operstate", "up\n");
    tree.folder(base + "device");
    tree.write(base + "statistics/rx_bytes", "0\n");
    tree.write(base + "statistics/tx_bytes", "0\n");
}
// Ethernet comes up with a better default route while Wi-Fi stays up and bound.
void network_route_tests() {
    Machine machine("collector-network-route");
    loadbar::Settings settings;
    machine.collector.configure(settings);
    static_cast<void>(machine.sample());
    write_ethernet(machine.tree);
    std::string routes = kRouteHeader;
    routes += "wlan0\t00000000\t0100A8C0\t0003\t0\t0\t600\t00000000\t0\t0\t0\n";
    routes += "eth0\t00000000\t0100A8C0\t0003\t0\t0\t100\t00000000\t0\t0\t0\n";
    machine.tree.write("proc/net/route", routes);
    static_cast<void>(machine.sample());
    require(machine.collector.rescan_wanted(), "A new default route asks for a scan");
    machine.collector.rescan();
    const auto moved = machine.sample();
    require(moved.network_id == L"eth0" && !machine.collector.rescan_wanted(),
            "The scan follows the default route");

    settings.network_id = L"eth0";
    machine.collector.configure(settings);
    require(gauge(machine.sample(), Gauge::download).status == Status::warming_up,
            "A settings change restarts the rate of the same interface");
    machine.tree.write("proc/net/route", kRouteHeader);
    const auto fixed = machine.sample();
    require(fixed.network_id == L"eth0" && !machine.collector.rescan_wanted(),
            "An explicit selection does not follow the routes");
}
// Ethernet comes up while Wi-Fi is bound. The default routes of both stay as they are.
void network_link_tests() {
    Machine machine("collector-network-link");
    write_ethernet(machine.tree);
    machine.tree.write("sys/class/net/eth0/operstate", "down\n");
    std::string routes = kRouteHeader;
    routes += "wlan0\t00000000\t0100A8C0\t0003\t0\t0\t600\t00000000\t0\t0\t0\n";
    routes += "eth0\t00000000\t0100A8C0\t0003\t0\t0\t100\t00000000\t0\t0\t0\n";
    machine.tree.write("proc/net/route", routes);
    machine.collector.configure({});
    require(machine.sample().network_id == L"wlan0" && !machine.collector.rescan_wanted(),
            "An interface that is down is not the automatic choice");
    machine.tree.write("sys/class/net/eth0/operstate", "up\n");
    static_cast<void>(machine.sample());
    require(machine.collector.rescan_wanted(), "A link that changes the choice asks for a scan");
    machine.collector.rescan();
    require(machine.sample().network_id == L"eth0", "The scan binds the new choice");
}
// The automatic choice stays up but loses its default route; then the route table is malformed.
// In both samples the old binding gives no rate, and the sample asks for a scan.
void network_confirm_tests() {
    Machine machine("collector-network-confirm");
    machine.collector.configure({});
    static_cast<void>(machine.sample());
    machine.tree.write(kReceived, "2000\n");
    require(valid(gauge(machine.sample(), Gauge::download), 1000), "The automatic choice");
    machine.tree.write(kReceived, "3000\n");
    machine.tree.write("proc/net/route", kRouteHeader);
    const auto removed = gauge(machine.sample(), Gauge::download);
    require(removed.status == Status::unavailable && removed.detail == kInterfaceChanged &&
                machine.collector.rescan_wanted(),
            "A choice without its default route gives no rate");
    // The route returns before the scan. The binding and its baselines are gone until the scan.
    std::string route = kRouteHeader;
    route += "wlan0\t00000000\t0100A8C0\t0003\t0\t0\t600\t00000000\t0\t0\t0\n";
    machine.tree.write("proc/net/route", route);
    machine.tree.write(kReceived, "5000\n");
    const auto back = gauge(machine.sample(), Gauge::download);
    require(back.status == Status::unavailable && back.detail == kInterfaceChanged &&
                machine.collector.rescan_wanted(),
            "No rate across a binding that a sample could not confirm");
    machine.collector.rescan();
    machine.tree.write(kReceived, "6000\n");
    require(gauge(machine.sample(), Gauge::download).status == Status::warming_up,
            "The scan binds the interface again, and its rate primes");
    machine.tree.write("proc/net/route", "bad\n");
    const auto malformed = gauge(machine.sample(), Gauge::download);
    require(malformed.status == Status::error && machine.collector.rescan_wanted(),
            "A route table that cannot be read gives no rate");
    // A selected interface needs no route, so the route table that cannot be read stays.
    loadbar::Settings settings;
    settings.network_id = L"wlan0";
    machine.collector.configure(settings);
    static_cast<void>(machine.sample());
    machine.tree.write(kReceived, "7000\n");
    require(valid(gauge(machine.sample(), Gauge::download), 1000) &&
                !machine.collector.rescan_wanted(),
            "Route changes do not affect a selected interface");
}
// With the bonding driver, the kernel puts the file bonding_masters into /sys/class/net. The scan
// skips it, so the automatic and the selected interface keep their rates (the Codex scenario).
void network_entry_tests() {
    Machine machine("collector-network-entry");
    machine.tree.write("sys/class/net/bonding_masters", "\n");
    machine.collector.configure({});
    static_cast<void>(machine.sample());
    machine.tree.write(kReceived, "2000\n");
    require(valid(gauge(machine.sample(), Gauge::download), 1000),
            "The automatic interface keeps its rate next to the file bonding_masters");
    loadbar::Settings settings;
    settings.network_id = L"wlan0";
    machine.collector.configure(settings);
    static_cast<void>(machine.sample());
    machine.tree.write(kReceived, "3000\n");
    require(valid(gauge(machine.sample(), Gauge::download), 1000),
            "The selected interface keeps its rate next to the file bonding_masters");
    settings.network_id = L"bonding_masters";
    machine.collector.configure(settings);
    const auto file = gauge(machine.sample(), Gauge::download);
    require(file.status == Status::unavailable && file.detail == kNoDevice,
            "A selected name that is a file is not present");
    // The counter reader uses the same check of the entry.
    machine.tree.remove("sys/class/net/wlan0");
    machine.tree.write("sys/class/net/wlan0", "\n");
    const auto counters = os::read_interface(machine.tree.root(), {"wlan0", 3});
    require(!counters && counters.error().kind == os::FailureKind::binding &&
                counters.error().error.code == ENOENT,
            "A counter read of a name that is a file: not present");
}
// /proc/diskstats cannot be read just before a scan, so the disk name check is unknown. A disk
// that comes after the scan is found by the first sample that reads the file.
void disk_name_recovery_tests() {
    Machine machine("collector-disk-names");
    machine.tree.remove("proc/diskstats");
    machine.collector.configure({});
    machine.tree.write("proc/diskstats", diskstats(0, 0, 0) + "   8 0 sda 1 0 8 1 0 0 0 0 0 1 1\n");
    static_cast<void>(machine.sample());
    require(machine.collector.rescan_wanted(), "A disk name check that recovers asks for a scan");
}
// A route and a disk that come after the reads of a scan and before the first sample.
void scan_window_tests() {
    const Tree tree("collector-scan-window");
    loadbar::linux_test::write_machine(tree);
    FakeClock clock;
    os::Inventory inventory;
    os::TemperatureCadence cadence;
    std::function<void()> after_scan = [] {};
    auto io = fake_io(tree, clock);
    io.discover = [&] {
        auto discovery = os::discover_devices(tree.root(), inventory.disk_history);
        after_scan();
        return discovery;
    };
    os::Collector collector(inventory, cadence, std::move(io));
    const loadbar::Settings settings;
    collector.configure(settings);
    static_cast<void>(collector.sample_counters());
    require(!collector.rescan_wanted(), "No change after the scan");
    after_scan = [&] {
        write_ethernet(tree);
        std::string routes = kRouteHeader;
        routes += "eth0\t00000000\t0100A8C0\t0003\t0\t0\t100\t00000000\t0\t0\t0\n";
        tree.write("proc/net/route", routes);
    };
    collector.rescan();
    static_cast<void>(collector.sample_counters());
    require(collector.rescan_wanted(), "A route that changed during a scan asks for a scan");
    after_scan = [&] {
        tree.write("proc/diskstats", diskstats(0, 0, 0) + "   8 0 sda 1 0 8 1 0 0 0 0 0 1 1\n");
    };
    collector.rescan();
    static_cast<void>(collector.sample_counters());
    require(collector.rescan_wanted(), "A disk that came during a scan asks for a scan");
}
// Ethernet gets the only default route while Wi-Fi is the explicit choice. Then the automatic
// choice comes back.
void network_choice_tests() {
    Machine machine("collector-network-choice");
    write_ethernet(machine.tree);
    loadbar::Settings settings;
    settings.network_id = L"wlan0";
    machine.collector.configure(settings);
    static_cast<void>(machine.sample());
    std::string routes = kRouteHeader;
    routes += "eth0\t00000000\t0100A8C0\t0003\t0\t0\t100\t00000000\t0\t0\t0\n";
    machine.tree.write("proc/net/route", routes);
    require(machine.sample().network_id == L"wlan0" && !machine.collector.rescan_wanted(),
            "An explicit choice does not follow the routes");
    settings.network_id.clear();
    machine.collector.configure(settings);
    const auto automatic = machine.sample();
    require(automatic.network_id == L"eth0" &&
                gauge(automatic, Gauge::download).status == Status::warming_up,
            "The automatic choice scans again and primes");
}
void network_change_tests() {
    Machine machine("collector-network");
    loadbar::Settings settings;
    machine.collector.configure(settings);
    static_cast<void>(machine.sample());
    machine.tree.write("sys/class/net/wlan0/ifindex", "7\n");
    const auto replaced = machine.sample();
    const auto &failure = gauge(replaced, Gauge::download);
    require(failure.status == Status::unavailable && failure.detail == kInterfaceChanged,
            "A replaced interface");
    require(machine.collector.rescan_wanted(), "A replaced interface asks for a scan");
    machine.collector.rescan();
    require(machine.collector.catalog().networks[0].runtime_id == 7, "The scan finds the index");
    const auto rebound = machine.sample();
    require(gauge(rebound, Gauge::download).status == Status::warming_up, "A new binding primes");

    // An automatic choice that goes down is no longer the choice. A selected interface stays.
    machine.tree.write("sys/class/net/wlan0/operstate", "down\n");
    const auto down = machine.sample();
    require(gauge(down, Gauge::upload).detail == kInterfaceChanged &&
                machine.collector.rescan_wanted(),
            "An automatic choice that goes down asks for a scan");
    machine.collector.rescan();
    require(gauge(machine.sample(), Gauge::download).detail == kNoDevice,
            "No automatic choice while the interface is down");
    settings.network_id = L"wlan0";
    machine.collector.configure(settings);
    const auto selected = machine.sample();
    require(gauge(selected, Gauge::upload).status == Status::unavailable &&
                gauge(selected, Gauge::upload).detail == L"Interface is disconnected" &&
                !machine.collector.rescan_wanted(),
            "A selected interface that is down is disconnected");
    machine.tree.write("sys/class/net/wlan0/operstate", "bad\n");
    require(gauge(machine.sample(), Gauge::upload).status == Status::error &&
                machine.collector.rescan_wanted(),
            "An unknown operational state is a read failure, not a disconnection");
    machine.tree.write("sys/class/net/wlan0/operstate", "up\n");

    settings.network_id = L"eth9";
    machine.collector.configure(settings);
    const auto missing = machine.sample();
    require(gauge(missing, Gauge::download).detail == kNoDevice,
            "A selected interface that is not there");
    settings.network_visible = false;
    settings.gpu_visible = false;
    machine.collector.configure(settings);
    const auto hidden = machine.sample();
    require(gauge(hidden, Gauge::download).timestamp == loadbar::Clock::time_point{} &&
                gauge(hidden, Gauge::gpu_3d).detail.empty(),
            "Hidden families have no reading");
}
} // namespace

void run_linux_collector_tests() {
    rate_tests();
    cpu_counter_tests();
    failure_tests();
    processor_change_tests();
    catalog_mark_tests();
    processor_scan_tests();
    disk_change_tests();
    network_choice_tests();
    disk_failure_tests();
    interval_tests();
    disk_sequence_tests();
    disk_without_sequence_tests();
    hidden_path_tests();
    disk_temperature_tests();
    namespace_rejection_tests();
    disk_removal_tests();
    disk_rejection_tests();
    rejected_temperature_tests();
    interface_read_tests();
    network_binding_failure_tests();
    network_appearance_tests();
    network_route_tests();
    network_link_tests();
    network_confirm_tests();
    network_entry_tests();
    scan_window_tests();
    disk_name_recovery_tests();
    network_change_tests();
}
#endif
