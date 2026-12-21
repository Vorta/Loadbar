// Linux only. The guard leaves an empty translation unit for the Windows clang-tidy target,
// which reads every .cpp file under src/ and tests/ with Windows flags.
#if defined(__linux__)
#include "telemetry/linux/temperature.hpp"

#include "telemetry/linux/proc.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <format>
#include <limits>
#include <string_view>
#include <system_error>
#include <utility>

namespace loadbar::linux_os {
namespace {
constexpr std::size_t kMaximumHwmonEntries = 1024;
constexpr std::size_t kMaximumSensors = 64;
constexpr const wchar_t *kNoRam = L"RAM temperature is not collected in the Linux build";
constexpr const wchar_t *kNoGpu = L"GPU temperature is not collected in the Linux build";
constexpr const wchar_t *kNoDrive = L"Drive temperature interface unavailable";
constexpr const wchar_t *kChanged = L"Temperature sensor changed since the last device scan";
TemperatureReading missing(Clock::time_point now, std::wstring text,
                           Status status = Status::unavailable) {
    return {{0, status, Unit::celsius, now, {}, std::move(text)}};
}
TemperatureReading awaiting(std::wstring_view source) {
    auto text = std::wstring(source) + L" temperature awaiting observation";
    return missing({}, std::move(text), Status::warming_up);
}
// A sensor that is not there (any longer) is unavailable; other read failures are errors.
TemperatureReading failed(Clock::time_point now, const Error &error) {
    const bool absent = error.code == ENOENT || error.code == ENODEV || error.code == ENXIO;
    return missing(now, error_text(error), absent ? Status::unavailable : Status::error);
}
Path attribute(const HwmonSensor &sensor, std::string_view suffix) {
    return sensor.folder / (sensor.channel + std::string(suffix));
}
// "Package id " and a decimal package number.
bool package_label(std::string_view label) noexcept {
    constexpr std::string_view prefix = "Package id ";
    // cpuinfo_topology::pkg_id is a u32 (arch/x86/include/asm/processor.h).
    constexpr Range package{0, std::numeric_limits<std::uint32_t>::max()};
    return label.starts_with(prefix) &&
           parse_number(label.substr(prefix.size()), package).has_value();
}
bool composite_label(std::string_view label) noexcept {
    return label == "Composite";
}
// "temp<N>_label", where N is a positive decimal channel number without a leading zero.
bool channel_label(std::string_view name) noexcept {
    constexpr std::string_view prefix = "temp", suffix = "_label";
    if (!name.starts_with(prefix) || !name.ends_with(suffix) ||
        name.size() <= prefix.size() + suffix.size()) {
        return false;
    }
    const auto number = name.substr(prefix.size(), name.size() - prefix.size() - suffix.size());
    // The channel of the hwmon core is an int, and the file of channel n has the number n + 1
    // (include/linux/hwmon.h).
    constexpr Range channel{1, std::numeric_limits<std::int32_t>::max()};
    return number.front() != '0' && parse_number(number, channel).has_value();
}
// The same channels of the same folders, with the same drivers and labels.
bool same_sensors(const std::vector<HwmonSensor> &left, const std::vector<HwmonSensor> &right) {
    return std::ranges::equal(left, right, [](const HwmonSensor &a, const HwmonSensor &b) {
        return a.folder == b.folder && a.channel == b.channel && a.driver == b.driver &&
               a.label == b.label;
    });
}
// A source uses each channel whose label begins with `prefix`. Such a label must pass `valid`,
// else the search fails, so a malformed label cannot hide a sensor. Other labels are other
// channels.
struct LabelRule {
    std::string_view prefix;
    bool (*valid)(std::string_view) noexcept;
};
constexpr LabelRule kPackageRule{"Package id ", package_label};
constexpr LabelRule kCompositeRule{"Composite", composite_label};
// The channels of one hwmon entry of `driver` that `rule` selects. An entry of another driver, an
// entry without a name and an entry that went away have no channel. Other read failures are
// errors, so a sensor set that is not complete is never used.
Result<std::vector<HwmonSensor>> hwmon_sensors(const Path &hwmon, std::string_view driver,
                                               const LabelRule &rule) {
    std::error_code code;
    const auto folder = std::filesystem::canonical(hwmon, code);
    if (code) {
        if (code.value() == ENOENT) {
            return std::vector<HwmonSensor>{};
        }
        return std::unexpected(Error{L"Resolve " + wide(hwmon.native()), code.value()});
    }
    const auto entry_driver = read_attribute(folder / "name");
    if (!entry_driver && entry_driver.error().code != ENOENT) {
        return std::unexpected(entry_driver.error());
    }
    if (!entry_driver || *entry_driver != driver) {
        return std::vector<HwmonSensor>{};
    }
    const auto names = list_directory(folder, kMaximumHwmonEntries);
    if (!names) {
        return std::unexpected(names.error());
    }
    std::vector<HwmonSensor> sensors;
    for (const auto &name : *names) {
        // temp<N>_label names the input temp<N>_input of the same channel.
        if (!channel_label(name)) {
            continue;
        }
        auto label = read_attribute(folder / name);
        if (!label && label.error().code == ENOENT) {
            continue;
        }
        if (!label) {
            return std::unexpected(label.error());
        }
        if (!label->starts_with(rule.prefix)) {
            continue;
        }
        if (!rule.valid(*label)) {
            return std::unexpected(
                Error{L"Malformed sensor label " + wide((folder / name).native()), 0});
        }
        if (sensors.size() == kMaximumSensors) {
            auto operation = L"List the sensors of " + wide(folder.native()) + L" over the limit";
            return std::unexpected(Error{std::move(operation), E2BIG});
        }
        HwmonSensor sensor;
        sensor.folder = folder;
        sensor.channel = name.substr(0, name.size() - 6);
        sensor.driver = driver;
        sensor.label = std::move(*label);
        sensor.name = wide(sensor.label);
        sensors.push_back(std::move(sensor));
    }
    return sensors;
}
// False when the entry has another driver or the channel has another label than at the binding.
// A failed read also gives false: the reading goes, and the scan that follows reports the error.
bool unchanged(const HwmonSensor &sensor) {
    return read_attribute(sensor.folder / "name").value_or("") == sensor.driver &&
           read_attribute(attribute(sensor, "_label")).value_or("") == sensor.label;
}
} // namespace
TemperatureSources::TemperatureSources(TemperatureCadence &cadence, Path root, Now now)
    : cadence_(cadence), root_(std::move(root)), now_(std::move(now)) {}
void TemperatureSources::configure(const Settings &settings) {
    interval_ = std::chrono::milliseconds(std::max(1000U, settings.interval_ms));
    enabled_ = settings.show_temperatures;
    gpu_visible_ = settings.gpu_visible;
    hidden_disks_ = settings.hidden_disks;
    // A new source waits for the process-wide cadence: cadence_.cpu for the CPU, and
    // cadence_.latest_drive for each disk controller (see bind_drive).
    cpu_ = {};
    cpu_bound_ = false;
    drives_.clear();
    controllers_.clear();
    rescan_wanted_ = false;
}
void TemperatureSources::rescan(const Catalog &catalog, bool disk_discovery_failed,
                                const DiskSequences &sequences) {
    rescan_wanted_ = false;
    if (enabled_) {
        const auto bound = std::move(cpu_.sensors);
        bind_cpu();
        const auto &reason = cpu_.missing.metric;
        if (!cpu_bound_ || cpu_.rejected || !same_sensors(bound, cpu_.sensors)) {
            rebind(cpu_, L"CPU");
        } else if (cpu_.sensors.empty() && (cpu_.reading.metric.status != reason.status ||
                                            cpu_.reading.metric.detail != reason.detail)) {
            // Two searches found no sensor, for other reasons. Nothing is read, so the cadence
            // stays.
            cpu_.reading = cpu_.missing;
            cpu_.reading.metric.timestamp = now_();
        }
        cpu_bound_ = true;
    }
    std::erase_if(drives_, [&](const auto &entry) {
        return disk_discovery_failed ||
               !std::ranges::contains(catalog.disks, entry.first, &Device::id);
    });
    const bool drives = enabled_ && !disk_discovery_failed;
    for (const auto &device : catalog.disks) {
        // Disk discovery limits the disks to the 1,024 of the model.
        if (!drives || disk_hidden(hidden_disks_, device.id)) {
            continue;
        }
        auto &drive = drives_[device.id];
        drive.device = device;
        const auto sequence = sequences.find(device.id);
        const bool known = sequence != sequences.end();
        bind_drive(drive, known ? std::optional{sequence->second} : std::nullopt);
    }
    // A controller source keeps the disks that are bound to it, and stays while it has one.
    std::erase_if(controllers_, [&](auto &entry) {
        std::erase_if(entry.second.disks, [&](const auto &disk) {
            const auto drive = drives_.find(disk.first);
            return drive == drives_.end() || drive->second.source != entry.first;
        });
        return entry.second.disks.empty();
    });
}
void TemperatureSources::sample() {
    if (!enabled_) {
        return;
    }
    try {
        if (due(cpu_, cadence_.cpu, now_())) {
            cadence_.cpu = read(cpu_);
        }
    } catch (...) {
        const auto now = now_();
        cadence_.cpu = now;
        cpu_.reading = missing(now, L"CPU temperature provider exception", Status::error);
        back_off(cpu_, now);
    }
    // One read for each controller, also when several namespaces share it.
    for (auto &entry : controllers_) {
        auto &source = entry.second;
        try {
            if (due(source, source.last_attempt, now_())) {
                source.last_attempt = cadence_.latest_drive = read(source);
            }
        } catch (...) {
            const auto now = now_();
            source.last_attempt = cadence_.latest_drive = now;
            source.reading = missing(now, L"Drive temperature provider exception", Status::error);
            back_off(source, now);
        }
    }
}
void TemperatureSources::copy_to(Snapshot &snapshot) const {
    const TemperatureReading paused{.metric = {.unit = Unit::celsius}};
    if (!enabled_) {
        snapshot.cpu_temperature = snapshot.gpu_temperature = snapshot.ram_temperature = paused;
        for (auto &disk : snapshot.disks) {
            disk.temperature = paused;
        }
        return;
    }
    snapshot.cpu_temperature = cpu_.reading;
    snapshot.ram_temperature = missing({}, kNoRam);
    snapshot.gpu_temperature = gpu_visible_ ? missing({}, kNoGpu) : paused;
    for (auto &disk : snapshot.disks) {
        const auto found = drives_.find(disk.id);
        if (found != drives_.end()) {
            // A disk without a sensor has no source.
            const auto source = controllers_.find(found->second.source);
            const bool bound = source != controllers_.end();
            disk.temperature = bound ? source->second.reading : found->second.missing;
        } else if (disk_hidden(hidden_disks_, disk.id)) {
            disk.temperature = paused;
        } else {
            disk.temperature = missing({}, kNoDrive);
        }
    }
}
void TemperatureSources::reject_disk(std::wstring_view disk, std::wstring_view reason) {
    const auto drive = drives_.find(disk);
    const auto source =
        drive == drives_.end() ? controllers_.end() : controllers_.find(drive->second.source);
    if (source != controllers_.end()) {
        reject(source->second, reason);
    }
}
void TemperatureSources::reject(Source &source, std::wstring_view reason) {
    source.rejected = true;
    source.reading = missing(now_(), std::wstring(reason));
    rescan_wanted_ = true;
}
bool TemperatureSources::due(const Source &source, const std::optional<Clock::time_point> &last,
                             Clock::time_point now) const noexcept {
    return !source.rejected && now >= source.next && (!last || now - *last >= interval_);
}
Clock::time_point TemperatureSources::read(Source &source) {
    if (source.sensors.empty()) {
        const auto now = now_();
        source.reading = source.missing;
        source.reading.metric.timestamp = now;
        // A missing sensor is searched again on the next device scan, not on each sample.
        source.next = now + std::chrono::seconds(30);
        return now;
    }
    std::vector<Result<std::string>> texts;
    texts.reserve(source.sensors.size());
    bool asleep = false;
    for (const auto &sensor : source.sensors) {
        // The power check comes just before each read of a sensor file of a controller.
        if (!source.power.empty() && !awake(source)) {
            asleep = true;
            break;
        }
        texts.push_back(read_attribute(attribute(sensor, "_input")));
    }
    // The checks come after the values, so a sensor that changed before a value read fails them.
    // They also run when the power check stopped the read. The driver and label files hold kernel
    // text, so their reads do not wake the disk.
    if (!std::ranges::all_of(source.sensors, unchanged)) {
        const auto now = now_();
        reject(source, kChanged);
        return now;
    }
    if (asleep) {
        return source.reading.metric.timestamp;
    }
    const HwmonSensor *hottest = nullptr;
    double hottest_celsius{};
    for (std::size_t index = 0; index < texts.size(); ++index) {
        const auto &text = texts[index];
        // The hwmon core reads a temperature into a long (include/linux/hwmon.h).
        constexpr SignedRange milli_celsius{std::numeric_limits<std::int64_t>::min(),
                                            std::numeric_limits<std::int64_t>::max()};
        const auto value = text ? parse_signed(*text, milli_celsius) : std::nullopt;
        const auto celsius = static_cast<double>(value.value_or(0)) / 1000;
        if (!value || !valid_temperature(celsius)) {
            const auto now = now_();
            if (text) {
                source.reading = missing(now, L"Invalid temperature observation", Status::error);
            } else {
                source.reading = failed(now, text.error());
            }
            back_off(source, now);
            return now;
        }
        if (!hottest || celsius > hottest_celsius) {
            hottest = &source.sensors[index];
            hottest_celsius = celsius;
        }
    }
    const auto now = now_();
    TemperatureReading reading;
    reading.metric = {hottest_celsius, Status::valid, Unit::celsius, now, {}, {}};
    reading.sensor = hottest->name;
    if (source.sensors.size() > 1) {
        reading.sensor = std::format(L"Hottest of {}: {}", source.sensors.size(), hottest->name);
    }
    source.reading = std::move(reading);
    source.failures = 0;
    source.next = now + interval_;
    return now;
}
bool TemperatureSources::awake(Source &source) {
    const auto state = read_attribute(source.power);
    if (state && (*state == "active" || *state == "unsupported")) {
        return true;
    }
    const auto now = now_();
    constexpr std::array<std::string_view, 3> asleep{"suspended", "suspending", "resuming"};
    if (state && std::ranges::contains(asleep, *state)) {
        source.reading = missing(now, L"Drive is sleeping; temperature query skipped");
        source.next = now + interval_;
        return false;
    }
    // "error" is the state after a failed power change. Other text is no state of the kernel.
    const auto *reason = state && *state == "error" ? L"Drive power management failed"
                                                    : L"Invalid drive power state";
    source.reading = state ? missing(now, reason, Status::error) : failed(now, state.error());
    back_off(source, now);
    return false;
}
void TemperatureSources::back_off(Source &source, Clock::time_point now) {
    source.failures = std::min(source.failures + 1, 5U);
    const Clock::duration delay = std::chrono::seconds(std::min(30U, 1U << source.failures));
    source.next = now + std::max(interval_, delay);
}
void TemperatureSources::rebind(Source &source, std::wstring_view name) {
    source.rejected = false;
    source.next = {};
    source.failures = 0;
    if (source.sensors.empty()) {
        source.reading = source.missing;
        source.reading.metric.timestamp = now_();
    } else {
        source.reading = awaiting(name);
    }
}
void TemperatureSources::bind_cpu() {
    cpu_.sensors.clear();
    const auto hwmon = root_ / "sys/class/hwmon";
    const auto entries = list_directory(hwmon, kMaximumHwmonEntries);
    if (!entries) {
        cpu_.missing = failed({}, entries.error());
        return;
    }
    for (const auto &entry : *entries) {
        auto sensors = hwmon_sensors(hwmon / entry, "coretemp", kPackageRule);
        if (!sensors) {
            cpu_.sensors.clear();
            cpu_.missing = failed({}, sensors.error());
            return;
        }
        for (auto &sensor : *sensors) {
            sensor.name += L" (hwmon coretemp)";
            cpu_.sensors.push_back(std::move(sensor));
        }
    }
    if (cpu_.sensors.empty()) {
        cpu_.missing = missing({}, L"No CPU package sensor (hwmon coretemp) was found");
    }
}
void TemperatureSources::bind_drive(Drive &drive, std::optional<std::uint64_t> sequence) {
    drive.source.clear();
    drive.missing = missing(now_(), kNoDrive);
    // NVMe registers its hwmon entry under the controller. Without multipath the controller is
    // the device of the namespace. A multipath namespace head is under the subsystem, so the
    // search finds no sensor for it (a limit of the first build).
    const auto controller = root_ / "sys/block" / utf8(drive.device.device_path) / "device";
    const auto entries = list_directory(controller, kMaximumHwmonEntries);
    if (!entries) {
        if (entries.error().code != ENOENT) {
            drive.missing = failed(now_(), entries.error());
        }
        return;
    }
    for (const auto &entry : *entries) {
        if (!entry.starts_with("hwmon")) {
            continue;
        }
        auto sensors = hwmon_sensors(controller / entry, "nvme", kCompositeRule);
        if (!sensors) {
            drive.missing = failed(now_(), sensors.error());
            return;
        }
        if (sensors->empty()) {
            continue;
        }
        for (auto &sensor : *sensors) {
            sensor.name = L"NVMe " + sensor.name + L" sensor (hwmon)";
        }
        // The namespaces of one controller find the same resolved folder and share its source.
        auto key = sensors->front().folder;
        const auto [found, added] = controllers_.try_emplace(key);
        auto &source = found->second;
        // A disk that the source did not serve, or a disk with a new sequence number, can be
        // another disk at the same controller folder. The reading can then be of the old disk.
        const auto disk = source.disks.find(drive.device.id);
        const bool same_disk = disk != source.disks.end() && disk->second == sequence;
        const bool same = !source.rejected && same_disk && same_sensors(source.sensors, *sensors);
        source.sensors = std::move(*sensors);
        source.disks.insert_or_assign(drive.device.id, sequence);
        if (added) {
            // A new source waits one interval after the latest drive read, as on Windows.
            source.last_attempt = cadence_.latest_drive;
            source.reading = awaiting(L"Drive");
        } else if (!same) {
            rebind(source, L"Drive");
        }
        // The device of the controller is the PCI function, which has the runtime power state.
        // A sysfs power attribute holds kernel state, so its read does not wake the disk.
        source.power = key.parent_path() / "device/power/runtime_status";
        drive.source = std::move(key);
        return;
    }
}
} // namespace loadbar::linux_os
#endif
