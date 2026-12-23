// Linux only. The guard leaves an empty translation unit for the Windows clang-tidy target,
// which reads every .cpp file under src/ and tests/ with Windows flags.
#if defined(__linux__)
#include "telemetry/linux/temperature.hpp"
#include "fixture.hpp"
#include "telemetry/linux/discovery.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <format>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {
using loadbar::Status;
using loadbar::linux_test::FakeClock;
using loadbar::linux_test::require;
using loadbar::linux_test::Tree;
using namespace std::chrono_literals;
namespace os = loadbar::linux_os;

constexpr const char *kPackage = "sys/class/hwmon/hwmon9/temp1_input";
constexpr const char *kComposite = "sys/block/nvme0n1/device/hwmon4/temp1_input";
constexpr const char *kPower = "sys/block/nvme0n1/device/device/power/runtime_status";
constexpr const char *kChanged = "Temperature sensor changed since the last device scan";
bool valid(const loadbar::TemperatureReading &reading, double expected) {
    const auto &metric = reading.metric;
    return metric.status == Status::valid && std::abs(metric.value - expected) < 1e-9;
}
// Temperature sources over the fake machine, with the catalog of its discovery.
struct Machine {
    explicit Machine(std::string_view name) : tree(name) {
        loadbar::linux_test::write_machine(tree);
        discover();
    }
    void discover() {
        os::DiskHistory history;
        auto discovery = os::discover_devices(tree.root(), history);
        catalog = std::move(discovery.catalog);
        sequences = std::move(discovery.disk_sequences);
    }
    os::TemperatureSources sources(os::TemperatureCadence &cadence) {
        return {cadence, tree.root(), [this] { return clock.now; }};
    }
    // Applies the settings, then scans as the collector does.
    void configure(os::TemperatureSources &sources, bool failed = false) const {
        sources.configure(settings);
        rescan(sources, failed);
    }
    void rescan(os::TemperatureSources &sources, bool failed = false) const {
        sources.rescan(catalog, failed, sequences);
    }
    loadbar::Snapshot sample(os::TemperatureSources &sources) const {
        loadbar::Snapshot snapshot;
        for (const auto &disk : catalog.disks) {
            snapshot.disks.push_back({disk.id, disk.label});
        }
        sources.sample();
        sources.copy_to(snapshot);
        return snapshot;
    }
    Tree tree;
    FakeClock clock;
    loadbar::Catalog catalog;
    os::DiskSequences sequences;
    loadbar::Settings settings;
};
// The names of the files that were opened in one folder since the last call.
class OpenWatch {
  public:
    explicit OpenWatch(const std::filesystem::path &folder)
        : descriptor_(::inotify_init1(IN_CLOEXEC | IN_NONBLOCK)) {
        const bool watched = ::inotify_add_watch(descriptor_.get(), folder.c_str(), IN_OPEN) >= 0;
        require(descriptor_ && watched, "Watch a fixture folder");
    }
    [[nodiscard]] std::vector<std::string> opened() const {
        std::vector<std::string> names;
        alignas(inotify_event) std::array<char, 4096> buffer{};
        for (;;) {
            const auto count = ::read(descriptor_.get(), buffer.data(), buffer.size());
            if (count <= 0) {
                return names;
            }
            std::size_t offset = 0;
            while (offset < static_cast<std::size_t>(count)) {
                inotify_event event{};
                std::memcpy(&event, buffer.data() + offset, sizeof event);
                // The name has a NUL byte at its end.
                if (event.len != 0) {
                    names.emplace_back(buffer.data() + offset + sizeof event);
                }
                offset += sizeof event + event.len;
            }
        }
    }

  private:
    os::FileDescriptor descriptor_;
};
bool sensor_read(const std::vector<std::string> &names) {
    return std::ranges::any_of(names,
                               [](const std::string &name) { return name.ends_with("_input"); });
}
void read_tests() {
    Machine machine("temperature-reads");
    os::TemperatureCadence cadence;
    auto sources = machine.sources(cadence);
    machine.configure(sources);
    const auto first = machine.sample(sources);
    const auto &cpu = first.cpu_temperature;
    // The first Linux build reads no device limit.
    require(valid(cpu, 51) && cpu.sensor == L"Package id 0 (hwmon coretemp)" && !cpu.warning &&
                !cpu.critical,
            "CPU package temperature from coretemp");
    const auto &drive = first.disks[0].temperature;
    require(valid(drive, 32.85) && drive.sensor == L"NVMe Composite sensor (hwmon)" &&
                !drive.warning && !drive.critical,
            "NVMe composite temperature");
    require(first.ram_temperature.metric.status == Status::unavailable &&
                first.ram_temperature.metric.detail ==
                    L"RAM temperature is not collected in the Linux build",
            "RAM temperature is not available");
    require(first.gpu_temperature.metric.status == Status::unavailable &&
                first.gpu_temperature.metric.detail ==
                    L"GPU temperature is not collected in the Linux build",
            "GPU temperature is not available");

    // One read for each interval, also when the samples come faster.
    machine.tree.write(kPackage, "60000\n");
    machine.tree.write(kComposite, "40000\n");
    machine.clock.advance(500ms);
    const auto early = machine.sample(sources);
    require(valid(early.cpu_temperature, 51) && valid(early.disks[0].temperature, 32.85) &&
                early.cpu_temperature.metric.timestamp == cpu.metric.timestamp,
            "No read before the interval passed");
    machine.clock.advance(500ms);
    const auto next = machine.sample(sources);
    require(valid(next.cpu_temperature, 60) && valid(next.disks[0].temperature, 40),
            "A read after the interval");

    // The cadence belongs to the process, so a new source does not read sooner.
    os::TemperatureSources replacement = machine.sources(cadence);
    machine.configure(replacement);
    machine.tree.write(kPackage, "70000\n");
    machine.clock.advance(200ms);
    const auto replaced = machine.sample(replacement);
    require(replaced.cpu_temperature.metric.status == Status::warming_up &&
                replaced.disks[0].temperature.metric.status == Status::warming_up,
            "A new source waits for the interval of the last read");
    machine.clock.advance(800ms);
    require(valid(machine.sample(replacement).cpu_temperature, 70), "A new source reads");
}
void failure_tests() {
    Machine machine("temperature-failures");
    os::TemperatureCadence cadence;
    auto sources = machine.sources(cadence);
    machine.configure(sources);
    static_cast<void>(machine.sample(sources));
    machine.tree.write(kPackage, "hot\n");
    machine.clock.advance(1s);
    const auto invalid = machine.sample(sources);
    require(invalid.cpu_temperature.metric.status == Status::error &&
                invalid.cpu_temperature.metric.detail == L"Invalid temperature observation",
            "A malformed temperature is an error");
    // The first failure waits two seconds before the next read.
    machine.tree.write(kPackage, "52000\n");
    machine.clock.advance(1s);
    require(machine.sample(sources).cpu_temperature.metric.status == Status::error,
            "No read during the back-off");
    machine.clock.advance(1s);
    require(valid(machine.sample(sources).cpu_temperature, 52), "A read after the back-off");

    machine.tree.remove(kComposite);
    machine.clock.advance(1s);
    require(machine.sample(sources).disks[0].temperature.metric.status == Status::unavailable,
            "A sensor file that went away is unavailable");
    machine.tree.write(kComposite, "33000\n");
    machine.tree.write(kPower, "suspended\n");
    machine.clock.advance(2s);
    const auto sleeping = machine.sample(sources).disks[0].temperature.metric;
    require(sleeping.status == Status::unavailable &&
                sleeping.detail == L"Drive is sleeping; temperature query skipped",
            "No sensor read on a sleeping drive");

    machine.tree.remove("sys/class/hwmon/hwmon9");
    machine.rescan(sources);
    machine.clock.advance(1s);
    const auto none = machine.sample(sources).cpu_temperature.metric;
    require(none.status == Status::unavailable &&
                none.detail == L"No CPU package sensor (hwmon coretemp) was found",
            "No coretemp entry");
}
// A label that begins with "Package id " or "Composite" belongs to the source and must be
// complete. Other labels are other channels.
void label_tests() {
    Machine machine("temperature-labels");
    // The hotter of two packages has a malformed label, so the cooler one is not the maximum.
    machine.tree.write("sys/class/hwmon/hwmon9/temp2_label", "Package id bad\n");
    machine.tree.write("sys/class/hwmon/hwmon9/temp2_input", "85000\n");
    machine.tree.write("sys/block/nvme0n1/device/hwmon4/temp1_label", "Composite backup\n");
    os::TemperatureCadence cadence;
    auto sources = machine.sources(cadence);
    machine.configure(sources);
    const auto first = machine.sample(sources);
    const auto &cpu = first.cpu_temperature.metric;
    require(cpu.status == Status::error && cpu.detail.contains(L"Malformed sensor label"),
            "A package label needs a decimal package number");
    const auto &drive = first.disks[0].temperature.metric;
    require(drive.status == Status::error && drive.detail.contains(L"Malformed sensor label"),
            "A label that begins with Composite is exactly Composite");
    machine.tree.write("sys/class/hwmon/hwmon9/temp2_label", "Core 0\n");
    machine.tree.write("sys/block/nvme0n1/device/hwmon4/temp1_label", "Sensor 1\n");
    machine.rescan(sources);
    machine.clock.advance(1s);
    const auto other = machine.sample(sources);
    require(valid(other.cpu_temperature, 51) && other.disks[0].temperature.metric.detail ==
                                                    L"Drive temperature interface unavailable",
            "Other labels are other channels");
    machine.tree.write("sys/class/hwmon/hwmon9/temp1_label", "Core 1\n");
    // Each of these channels has a package label, but no positive decimal channel number.
    for (const std::string channel : {"tempBad", "temp0", "temp01", "temp"}) {
        machine.tree.write("sys/class/hwmon/hwmon9/" + channel + "_label", "Package id 0\n");
        machine.tree.write("sys/class/hwmon/hwmon9/" + channel + "_input", "80000\n");
    }
    machine.rescan(sources);
    machine.clock.advance(1s);
    require(machine.sample(sources).cpu_temperature.metric.detail ==
                L"No CPU package sensor (hwmon coretemp) was found",
            "A channel needs a positive decimal number");
}
// A scan that binds other CPU sensors, or none, before the next read is due.
void rebind_tests() {
    Machine machine("temperature-rebind");
    os::TemperatureCadence cadence;
    auto sources = machine.sources(cadence);
    machine.configure(sources);
    require(valid(machine.sample(sources).cpu_temperature, 51), "The first package sensor");
    const std::string second = "sys/class/hwmon/hwmon10/";
    machine.tree.write(second + "name", "coretemp\n");
    machine.tree.write(second + "temp1_label", "Package id 1\n");
    machine.tree.write(second + "temp1_input", "70000\n");
    machine.rescan(sources);
    machine.clock.advance(250ms);
    require(machine.sample(sources).cpu_temperature.metric.status == Status::warming_up,
            "Other sensors have no value before their first read");
    machine.clock.advance(750ms);
    require(valid(machine.sample(sources).cpu_temperature, 70), "The new sensors at the cadence");

    machine.tree.remove("sys/class/hwmon/hwmon9/temp1_label");
    machine.tree.remove(second + "temp1_label");
    machine.rescan(sources);
    machine.clock.advance(250ms);
    const auto gone = machine.sample(sources).cpu_temperature.metric;
    require(gone.status == Status::unavailable &&
                gone.detail == L"No CPU package sensor (hwmon coretemp) was found",
            "No value at once when a scan finds no sensor");
    // A source without a sensor waits 30 seconds; a sensor that a scan finds does not wait.
    machine.clock.advance(1s);
    static_cast<void>(machine.sample(sources));
    machine.tree.write(second + "temp1_label", "Package id 1\n");
    machine.rescan(sources);
    machine.clock.advance(1s);
    require(valid(machine.sample(sources).cpu_temperature, 70), "A new binding stops the wait");
}
// Another disk at the controller folder of the first disk, found by a scan before the next read.
void replacement_tests() {
    Machine machine("temperature-replacement");
    os::TemperatureCadence cadence;
    auto sources = machine.sources(cadence);
    machine.configure(sources);
    require(valid(machine.sample(sources).disks[0].temperature, 32.85), "The first disk");
    machine.tree.write("sys/block/nvme0n1/wwid", "eui.0200000000000002\n");
    machine.tree.write("sys/block/nvme0n1/diskseq", "2\n");
    machine.tree.write(kComposite, "27000\n");
    machine.discover();
    machine.rescan(sources);
    machine.clock.advance(250ms);
    const auto other = machine.sample(sources).disks[0];
    require(other.id == L"wwid:eui.0200000000000002" &&
                other.temperature.metric.status == Status::warming_up,
            "No value of the old disk for another disk");
    machine.clock.advance(750ms);
    require(valid(machine.sample(sources).disks[0].temperature, 27), "The other disk reads");

    // The same identity with a new sequence number can be another disk too.
    machine.tree.write("sys/block/nvme0n1/diskseq", "3\n");
    machine.discover();
    machine.rescan(sources);
    machine.clock.advance(250ms);
    require(machine.sample(sources).disks[0].temperature.metric.status == Status::warming_up,
            "No value of the old disk for a new sequence number");
    // Another sensor list in the same folder.
    machine.clock.advance(750ms);
    require(valid(machine.sample(sources).disks[0].temperature, 27), "The disk reads again");
    machine.tree.write("sys/block/nvme0n1/device/hwmon4/temp3_label", "Composite\n");
    machine.tree.write("sys/block/nvme0n1/device/hwmon4/temp3_input", "28000\n");
    machine.rescan(sources);
    machine.clock.advance(250ms);
    require(machine.sample(sources).disks[0].temperature.metric.status == Status::warming_up,
            "Other sensors of a controller have no value before their first read");
}
// The model shows at most 1,024 disks. Each scan binds each of them again.
void disk_limit_tests() {
    Machine machine("temperature-disk-limit");
    auto &disks = machine.catalog.disks;
    for (unsigned number = 1; number < 1024; ++number) {
        auto disk = disks.front();
        disk.id = std::format(L"path:test{}", number);
        disk.device_path = std::format(L"test{}", number);
        disks.push_back(std::move(disk));
    }
    os::TemperatureCadence cadence;
    auto sources = machine.sources(cadence);
    machine.configure(sources);
    require(valid(machine.sample(sources).disks[0].temperature, 32.85), "The first of 1,024 disks");
    machine.tree.write("sys/block/nvme0n1/device/hwmon4/temp3_label", "Composite\n");
    machine.tree.write("sys/block/nvme0n1/device/hwmon4/temp3_input", "28000\n");
    machine.rescan(sources);
    machine.clock.advance(250ms);
    require(machine.sample(sources).disks[0].temperature.metric.status == Status::warming_up,
            "A scan of 1,024 disks binds each disk again");
}
// Another sensor has the bound channel now: `file` of the coretemp entry gets `text`.
void change_test(const std::string &file, std::string_view text) {
    Machine machine("temperature-change");
    os::TemperatureCadence cadence;
    auto sources = machine.sources(cadence);
    machine.configure(sources);
    static_cast<void>(machine.sample(sources));
    machine.tree.write("sys/class/hwmon/hwmon9/" + file, text);
    machine.clock.advance(1s);
    const auto changed = machine.sample(sources).cpu_temperature.metric;
    require(changed.status == Status::unavailable && os::utf8(changed.detail) == kChanged &&
                sources.rescan_wanted(),
            "A changed sensor gives no value and asks for a scan");
    // The source stays rejected until a scan, also when the sensor is as before again.
    loadbar::linux_test::write_machine(machine.tree);
    machine.clock.advance(1s);
    const auto restored = machine.sample(sources).cpu_temperature.metric;
    require(restored.status == Status::unavailable && os::utf8(restored.detail) == kChanged,
            "A restored sensor gives no value before the scan");
    machine.rescan(sources);
    require(!sources.rescan_wanted(), "A scan binds the sensors again");
    machine.clock.advance(1s);
    require(valid(machine.sample(sources).cpu_temperature, 51), "The bound sensor again");
}
// Each read of a drive checks the power state first. Only "active" and "unsupported" read.
void power_tests() {
    Machine machine("temperature-power");
    machine.tree.remove(kPower);
    const OpenWatch watch(machine.tree.root() / "sys/block/nvme0n1/device/hwmon4");
    os::TemperatureCadence cadence;
    auto sources = machine.sources(cadence);
    machine.configure(sources);
    const auto absent = machine.sample(sources).disks[0].temperature.metric;
    require(absent.status == Status::unavailable && !sensor_read(watch.opened()),
            "No sensor read without a power state");
    machine.tree.write(kPower, "suspended\n");
    machine.clock.advance(2s);
    const auto sleeping = machine.sample(sources).disks[0].temperature.metric;
    require(sleeping.detail == L"Drive is sleeping; temperature query skipped",
            "A power state that appears after the binding");
    require(!sensor_read(watch.opened()), "No sensor read on a sleeping controller");
    // The identity check runs also when the power check stops the read.
    const std::string label = "sys/block/nvme0n1/device/hwmon4/temp1_label";
    machine.tree.write(label, "Other\n");
    machine.clock.advance(2s);
    const auto changed = machine.sample(sources).disks[0].temperature.metric;
    require(os::utf8(changed.detail) == kChanged && sources.rescan_wanted() &&
                !sensor_read(watch.opened()),
            "A sleeping controller whose sensor changed asks for a scan");
    machine.tree.write(label, "Composite\n");
    machine.rescan(sources);
    for (const auto *state : {"error\n", "on\n"}) {
        machine.tree.write(kPower, state);
        machine.clock.advance(30s);
        const auto refused = machine.sample(sources).disks[0].temperature.metric;
        require(refused.status == Status::error && !sensor_read(watch.opened()),
                "No sensor read in the error state or with an unknown state");
    }
    machine.tree.write(kPower, "unsupported\n");
    machine.clock.advance(30s);
    require(valid(machine.sample(sources).disks[0].temperature, 32.85),
            "A controller without runtime power management reads");
}
// Two CPU sensor searches find no sensor: first none is there, then a `name` file cannot be read.
// The reading shows the new reason at once, and the read cadence stays.
void empty_search_tests() {
    Machine machine("temperature-empty-search");
    machine.tree.remove("sys/class/hwmon/hwmon9");
    os::TemperatureCadence cadence;
    auto sources = machine.sources(cadence);
    machine.configure(sources);
    const auto absent = machine.sample(sources).cpu_temperature.metric;
    require(absent.status == Status::unavailable &&
                absent.detail == L"No CPU package sensor (hwmon coretemp) was found",
            "No CPU sensor");
    const auto last_read = cadence.cpu;
    // The clock moves before the scan, so a scan that sets the cadence changes it.
    machine.tree.folder("sys/class/hwmon/hwmon9/name");
    machine.clock.advance(250ms);
    machine.rescan(sources);
    const auto failed = machine.sample(sources).cpu_temperature.metric;
    require(failed.status == Status::error && cadence.cpu == last_read,
            "An empty search with another reason shows that reason");
}
// A controller that goes to sleep after the read of its first sensor: the power check before the
// second sensor stops the read. The first input is a FIFO, so the test changes the state while
// the read waits for the value.
void power_change_tests() {
    Machine machine("temperature-power-change");
    const std::string sensors = "sys/block/nvme0n1/device/hwmon4/";
    machine.tree.write(sensors + "temp3_label", "Composite\n");
    machine.tree.write(sensors + "temp3_input", "30000\n");
    const auto fifo = machine.tree.root() / sensors / "temp1_input";
    std::filesystem::remove(fifo);
    require(::mkfifo(fifo.c_str(), 0600) == 0, "Make a fixture FIFO");
    os::TemperatureCadence cadence;
    auto sources = machine.sources(cadence);
    machine.configure(sources);
    const OpenWatch watch(machine.tree.root() / sensors);
    ssize_t written = -1;
    std::thread writer([&machine, &fifo, &written] {
        // The open succeeds only while the sample waits in its open of the FIFO.
        for (int attempt = 0; attempt < 5000; ++attempt) {
            const os::FileDescriptor input(::open(fifo.c_str(), O_WRONLY | O_NONBLOCK | O_CLOEXEC));
            if (input) {
                machine.tree.write(kPower, "suspended\n");
                written = ::write(input.get(), "32850\n", 6);
                return;
            }
            std::this_thread::sleep_for(1ms);
        }
    });
    const auto reading = machine.sample(sources).disks[0].temperature.metric;
    writer.join();
    const auto opened = watch.opened();
    require(written == 6 && std::ranges::count(opened, std::string("temp1_input")) == 1 &&
                std::ranges::count(opened, std::string("temp3_input")) == 0 &&
                reading.detail == L"Drive is sleeping; temperature query skipped",
            "A power check before each sensor read of a controller");
}
void namespace_tests() {
    Machine machine("temperature-namespaces");
    // Two namespaces of one controller: both device links lead to the same controller folder.
    const std::string controller = "sys/devices/nvme0/";
    machine.tree.write(controller + "hwmon4/name", "nvme\n");
    machine.tree.write(controller + "hwmon4/temp1_label", "Composite\n");
    machine.tree.write(controller + "hwmon4/temp1_input", "32850\n");
    machine.tree.write(controller + "device/power/runtime_status", "active\n");
    machine.tree.remove("sys/block/nvme0n1/device");
    machine.tree.link("sys/block/nvme0n1/device", "../../devices/nvme0");
    machine.tree.write("sys/block/nvme0n2/size", "1000\n");
    machine.tree.write("sys/block/nvme0n2/dev", "259:1\n");
    machine.tree.write("sys/block/nvme0n2/diskseq", "2\n");
    machine.tree.write("sys/block/nvme0n2/wwid", "eui.0200000000000002\n");
    machine.tree.link("sys/block/nvme0n2/device", "../../devices/nvme0");
    machine.discover();
    require(machine.catalog.disks.size() == 2, "Two namespaces");
    const OpenWatch watch(machine.tree.root() / controller / "hwmon4");
    os::TemperatureCadence cadence;
    auto sources = machine.sources(cadence);
    machine.configure(sources);
    static_cast<void>(watch.opened());
    const auto first = machine.sample(sources);
    require(std::ranges::count(watch.opened(), std::string("temp1_input")) == 1,
            "One read of a controller sensor for each interval");
    require(valid(first.disks[0].temperature, 32.85) && valid(first.disks[1].temperature, 32.85),
            "Each namespace shows the temperature of its controller");
}
// A controller source whose disks are all hidden or gone goes, so its sensors are not read.
void hidden_tests() {
    Machine machine("temperature-hidden");
    os::TemperatureCadence cadence;
    auto sources = machine.sources(cadence);
    machine.configure(sources);
    static_cast<void>(machine.sample(sources));
    const OpenWatch watch(machine.tree.root() / "sys/block/nvme0n1/device/hwmon4");
    machine.settings.hidden_disks = {loadbar::linux_test::kNvmeId};
    machine.configure(sources);
    machine.clock.advance(1s);
    static_cast<void>(machine.sample(sources));
    require(!sensor_read(watch.opened()), "No read of a controller whose disks are hidden");
    machine.settings.hidden_disks.clear();
    machine.configure(sources);
    machine.clock.advance(1s);
    static_cast<void>(machine.sample(sources));
    require(sensor_read(watch.opened()), "A controller whose disk is shown again is read");
    machine.catalog.disks.clear();
    machine.rescan(sources);
    machine.clock.advance(1s);
    static_cast<void>(machine.sample(sources));
    require(!sensor_read(watch.opened()), "No read of a controller whose disks a scan removed");
}
// The CPU sensors of `machine` after one change of the tree: no value, and an error status.
void cpu_read_error(std::string_view name, void (*change)(const Tree &), const char *message) {
    Machine machine(name);
    change(machine.tree);
    os::TemperatureCadence cadence;
    auto sources = machine.sources(cadence);
    machine.configure(sources);
    const auto metric = machine.sample(sources).cpu_temperature.metric;
    require(metric.status == Status::error, message);
}
// A second, hotter package sensor in hwmon10.
void write_second_package(const Tree &tree) {
    tree.write("sys/class/hwmon/hwmon10/name", "coretemp\n");
    tree.write("sys/class/hwmon/hwmon10/temp1_label", "Package id 1\n");
    tree.write("sys/class/hwmon/hwmon10/temp1_input", "86000\n");
}
// A failed read during the sensor search gives no value: a smaller sensor set can show the cooler
// package as the maximum.
void sensor_search_tests() {
    cpu_read_error(
        "temperature-label-error",
        [](const Tree &tree) {
            write_second_package(tree);
            tree.remove("sys/class/hwmon/hwmon10/temp1_label");
            tree.folder("sys/class/hwmon/hwmon10/temp1_label");
        },
        "A package label that cannot be read");
    cpu_read_error(
        "temperature-name-error",
        [](const Tree &tree) {
            write_second_package(tree);
            tree.remove("sys/class/hwmon/hwmon10/name");
            tree.folder("sys/class/hwmon/hwmon10/name");
        },
        "A driver name that cannot be read");
    cpu_read_error(
        "temperature-entry-error",
        [](const Tree &tree) { tree.link("sys/class/hwmon/hwmon10", "hwmon10"); },
        "An hwmon entry that cannot be resolved");
    cpu_read_error(
        "temperature-sensor-limit",
        [](const Tree &tree) {
            for (unsigned channel = 1; channel <= 65; ++channel) {
                const auto base = std::format("sys/class/hwmon/hwmon10/temp{}", channel);
                tree.write(base + "_label", std::format("Package id {}\n", channel));
                tree.write(base + "_input", "40000\n");
            }
            tree.write("sys/class/hwmon/hwmon10/name", "coretemp\n");
        },
        "More package sensors than the limit");
}
// A drive whose controller folder or power state cannot be read has no value and no read.
void drive_read_tests() {
    Machine machine("temperature-drive-reads");
    os::TemperatureCadence cadence;
    auto sources = machine.sources(cadence);
    const std::string controller = "sys/block/nvme0n1/device";
    machine.tree.remove(controller + "/device/power");
    machine.tree.folder(controller + "/device/power/runtime_status");
    const OpenWatch watch(machine.tree.root() / controller / "hwmon4");
    machine.configure(sources);
    const auto unknown = machine.sample(sources).disks[0].temperature.metric;
    require(unknown.status == Status::error && !sensor_read(watch.opened()),
            "No sensor read when the power state cannot be read");
    // The controller folder of the namespace cannot be listed.
    machine.tree.remove(controller);
    machine.tree.link(controller, "device");
    machine.configure(sources);
    machine.clock.advance(1s);
    require(machine.sample(sources).disks[0].temperature.metric.status == Status::error,
            "A controller folder that cannot be listed");
}
void choice_tests() {
    Machine machine("temperature-choice");
    const std::string second = "sys/class/hwmon/hwmon10/";
    machine.tree.write(second + "name", "coretemp\n");
    machine.tree.write(second + "temp1_label", "Package id 1\n");
    machine.tree.write(second + "temp1_input", "70000\n");
    os::TemperatureCadence cadence;
    auto sources = machine.sources(cadence);
    machine.configure(sources);
    const auto hottest = machine.sample(sources).cpu_temperature;
    require(valid(hottest, 70) && hottest.sensor == L"Hottest of 2: Package id 1 (hwmon coretemp)",
            "The hottest package of two");

    machine.settings.show_temperatures = false;
    machine.configure(sources);
    machine.clock.advance(1s);
    const auto off = machine.sample(sources);
    require(off.cpu_temperature.metric.status == Status::unavailable &&
                off.cpu_temperature.metric.detail.empty() &&
                off.disks[0].temperature.metric.detail.empty(),
            "Temperatures that are turned off have no reading");
    machine.settings.show_temperatures = true;
    machine.settings.gpu_visible = false;
    machine.configure(sources, true);
    machine.clock.advance(1s);
    const auto failed = machine.sample(sources);
    require(failed.disks[0].temperature.metric.detail == L"Drive temperature interface unavailable",
            "No drive source after a failed disk scan");
    require(failed.gpu_temperature.metric.detail.empty(), "A hidden GPU has no reading");
}
} // namespace

void run_linux_temperature_tests() {
    read_tests();
    failure_tests();
    choice_tests();
    label_tests();
    rebind_tests();
    replacement_tests();
    disk_limit_tests();
    change_test("temp1_label", "Package id 1\n");
    change_test("name", "acpitz\n");
    power_tests();
    power_change_tests();
    empty_search_tests();
    namespace_tests();
    hidden_tests();
    sensor_search_tests();
    drive_read_tests();
}
#endif
