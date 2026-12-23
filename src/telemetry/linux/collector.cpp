// Linux only. The guard leaves an empty translation unit for the Windows clang-tidy target,
// which reads every .cpp file under src/ and tests/ with Windows flags.
#if defined(__linux__)
#include "telemetry/linux/collector.hpp"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <format>
#include <functional>
#include <initializer_list>
#include <stdexcept>
#include <tuple>
#include <utility>

namespace loadbar::linux_os {
namespace {
constexpr const wchar_t *kNoGpu = L"GPU metrics are not collected in the Linux build";
constexpr const wchar_t *kNoDisk = L"Disk is not present in /proc/diskstats";
constexpr const wchar_t *kDiskChanged = L"Disk changed since the last device scan";
constexpr const wchar_t *kNoDevice = L"Select an available, unambiguous device in Settings";
constexpr const wchar_t *kInterfaceChanged =
    L"Network interface changed since the last device scan";
// io_ticks may pass the elapsed time by a few milliseconds of jiffy rounding. More than this
// share is not rounding, so it stays an error.
constexpr double kBusyTolerance = 110;
Metric unavailable(Clock::time_point now, Unit unit, std::wstring_view reason) {
    return {0, Status::unavailable, unit, now, {}, std::wstring(reason)};
}
// A file or device that is not there is unavailable; other failures are errors.
Metric failed(Clock::time_point now, Unit unit, const Error &error) {
    const bool absent = error.code == ENOENT || error.code == ENODEV;
    return {0, absent ? Status::unavailable : Status::error, unit, now, {}, error_text(error)};
}
Metric provider_exception(Clock::time_point now, Unit unit, std::wstring_view family) {
    return {0, Status::error, unit, now, {}, std::wstring(family) + L" provider exception"};
}
Metric discovery_failed(Clock::time_point now, Unit unit, const Error &error) {
    return {0, Status::error, unit, now, {}, error_text(error)};
}
Metric &gauge(Snapshot &snapshot, Gauge index) {
    return snapshot.gauges[static_cast<std::size_t>(index)];
}
bool same_topology(std::span<const Processor> left, std::span<const Processor> right) {
    return std::ranges::equal(left, right, [](const Processor &a, const Processor &b) {
        return a.id == b.id && a.core == b.core && a.mapped == b.mapped &&
               a.efficiency_class == b.efficiency_class && a.low_power == b.low_power;
    });
}
void retain_inventory(std::vector<Device> &devices, std::vector<Device> &previous,
                      std::wstring &detail, std::wstring_view family,
                      const std::optional<Error> &error) {
    if (error) {
        devices = previous;
        detail += std::format(L"{} discovery failed: {}. ", family, error_text(*error));
    } else if (previous != devices) {
        previous = devices;
    }
}
std::wstring processor_identity(ProcessorId id) {
    return std::format(L"processor:{},{}", id.group, id.number);
}
Metric utilization(const std::optional<CpuTimes> &before, CpuTimes after, Clock::time_point now,
                   Clock::duration interval) {
    Metric metric{0, Status::warming_up, Unit::percent, now, {}, L"First sample/reset"};
    if (!before) {
        return metric;
    }
    // No counter can go back. iowait can, and a sum hides it when another counter grows more.
    if (!std::ranges::equal(after.counters, before->counters, std::greater_equal<>{})) {
        metric.detail = L"CPU counters went back; new baseline";
        return metric;
    }
    const auto total = after.total - before->total;
    if (total == 0 || interval <= Clock::duration::zero()) {
        metric.detail = L"No CPU time passed since the last sample";
        return metric;
    }
    const auto busy = static_cast<double>(after.busy - before->busy);
    metric.value = 100.0 * busy / static_cast<double>(total);
    metric.status = Status::valid;
    metric.interval = interval;
    metric.detail.clear();
    return metric;
}
// Rate gives sectors per second; every sector in /proc/diskstats has 512 bytes.
Metric disk_bytes(Metric sectors) {
    sectors.value *= 512;
    return sectors;
}
// Rate gives milliseconds with I/O in flight per second, so 1000 is 100%.
Metric disk_busy(Metric ticks) {
    ticks.unit = Unit::percent;
    if (ticks.status != Status::valid) {
        return ticks;
    }
    ticks.value /= 10;
    if (!std::isfinite(ticks.value) || ticks.value > kBusyTolerance) {
        ticks.status = Status::error;
        ticks.detail = std::format(L"Invalid disk busy time: {:.1f}%", ticks.value);
        return ticks;
    }
    ticks.value = std::min(ticks.value, 100.0);
    return ticks;
}
NetworkProvider::Reader interface_reader(Path root) {
    return [root = std::move(root)](const InterfaceBinding &binding) {
        return read_interface(root, binding);
    };
}
// FNV-1a of the block device names. A changed set of names shows that a disk appeared or went
// away. A separator after each name keeps "ab", "c" apart from "a", "bc".
std::uint64_t name_signature(std::span<const DiskLine> lines) noexcept {
    std::uint64_t value = 14695981039346656037ULL;
    const auto step = [&value](unsigned byte) { value = (value ^ byte) * 1099511628211ULL; };
    for (const auto &line : lines) {
        for (const char character : line.name) {
            step(static_cast<unsigned char>(character));
        }
        step(0x100U);
    }
    return value;
}
// The names in /proc/diskstats. Empty when the read fails.
std::optional<std::uint64_t> disk_name_signature(const Path &path, std::string &text,
                                                 std::vector<DiskLine> &lines) {
    if (!read_file(path, kProcFileLimit, text) || !parse_diskstats(text, lines)) {
        return std::nullopt;
    }
    return name_signature(lines);
}
// False when the disk has another sequence number than at the scan, or none. A disk without a
// bound number has only the name and device number checks. Such a disk exists only when no disk
// of this process gave a number (a kernel before Linux 5.15), because a complete disk scan fails
// otherwise.
bool same_sequence(const Path &root, const DiskSequences &sequences, const std::wstring &id,
                   const std::string &name) {
    const auto bound = sequences.find(id);
    if (bound == sequences.end()) {
        return true;
    }
    const auto text = read_attribute(root / "sys/block" / name / "diskseq");
    return text && parse_number(*text, kDiskSequence) == bound->second;
}
// The binding of each disk: identity, kernel name, device number and sequence number.
bool same_disk_bindings(const std::vector<Device> &left, const DiskSequences &left_sequences,
                        const std::vector<Device> &right, const DiskSequences &right_sequences) {
    const auto sequence = [](const DiskSequences &sequences, const std::wstring &id) {
        const auto found = sequences.find(id);
        return found == sequences.end() ? std::nullopt : std::optional{found->second};
    };
    return std::ranges::equal(left, right, [&](const Device &a, const Device &b) {
        return a.id == b.id && a.device_path == b.device_path && a.runtime_id == b.runtime_id &&
               sequence(left_sequences, a.id) == sequence(right_sequences, b.id);
    });
}
} // namespace
void CpuSamples::configure(const std::vector<Processor> &topology) {
    topology_ = topology;
    reindex();
    // A processor that the scan removed primes again when it returns. The others keep theirs.
    std::erase_if(previous_, [&](const auto &entry) { return !indices_.contains(entry.first); });
}
void CpuSamples::reset() noexcept {
    previous_.clear();
    previous_time_.reset();
}
void CpuSamples::reindex() {
    std::ranges::sort(topology_, [](const Processor &a, const Processor &b) {
        return a.core == b.core ? a.id < b.id : a.core < b.core;
    });
    indices_.clear();
    for (std::size_t index = 0; index < topology_.size(); ++index) {
        auto &processor = topology_[index];
        indices_.try_emplace(processor.id.group * 64 + processor.id.number, index);
        processor.utilization.identity = processor_identity(processor.id);
    }
}
bool CpuSamples::apply(std::vector<Processor> &output, std::span<const CpuLine> lines,
                       Clock::time_point now) {
    const auto previous_count = topology_.size();
    for (const auto &line : lines) {
        if (indices_.contains(line.cpu)) {
            continue;
        }
        // A CPU outside the topology keeps its identity until a completed scan removes it.
        if (topology_.size() >= kMaximumCpus) {
            throw std::length_error("CPU identity retention exhausted");
        }
        const ProcessorId id{line.cpu / 64, line.cpu % 64};
        topology_.push_back({id, 100000U + line.cpu, false, {}, {}});
        topology_.back().utilization.identity = processor_identity(id);
        indices_.emplace(line.cpu, topology_.size() - 1);
    }
    if (topology_.size() != previous_count) {
        reindex();
    }
    output = topology_;
    seen_.assign(output.size(), false);
    const auto interval = previous_time_ ? now - *previous_time_ : Clock::duration::zero();
    for (const auto &line : lines) {
        const auto index = indices_.at(line.cpu);
        const auto found = previous_.find(line.cpu);
        std::optional<CpuTimes> before;
        if (found != previous_.end()) {
            before = found->second;
        }
        auto &metric = output[index].utilization;
        auto identity = std::move(metric.identity);
        metric = utilization(before, line.times, now, interval);
        metric.identity = std::move(identity);
        previous_.insert_or_assign(line.cpu, line.times);
        seen_[index] = true;
    }
    for (std::size_t index = 0; index < output.size(); ++index) {
        if (seen_[index]) {
            continue;
        }
        const auto &id = output[index].id;
        // A CPU that went offline primes a new baseline when it returns.
        previous_.erase(id.group * 64 + id.number);
        auto &metric = output[index].utilization;
        auto identity = std::move(metric.identity);
        metric = unavailable(now, Unit::percent, L"Logical processor counter absent");
        metric.identity = std::move(identity);
    }
    previous_time_ = now;
    return topology_.size() != previous_count;
}
void CpuSamples::fail(std::vector<Processor> &output, const Metric &failure) const {
    output = topology_;
    for (auto &processor : output) {
        auto identity = std::move(processor.utilization.identity);
        processor.utilization = failure;
        processor.utilization.identity = std::move(identity);
    }
}
Checked<InterfaceCounters> read_interface(const Path &root, const InterfaceBinding &binding) {
    return read_interface(root, binding, read_attribute);
}
Checked<InterfaceCounters> read_interface(const Path &root, const InterfaceBinding &binding,
                                          const AttributeReader &read) {
    // An entry that is not an interface folder, for example the file bonding_masters, is not
    // present.
    const auto folder = interface_folder(root, binding.name);
    if (!folder || !*folder) {
        auto error = folder ? Error{L"Interface " + wide(binding.name) + L" is not present", ENOENT}
                            : folder.error();
        return std::unexpected(ReadFailure{FailureKind::binding, std::move(error)});
    }
    const auto base = root / "sys/class/net" / binding.name;
    const auto index = read(base / "ifindex");
    const auto state = read(base / "operstate");
    const auto received = read(base / "statistics/rx_bytes");
    const auto sent = read(base / "statistics/tx_bytes");
    // Each read opens the name again. An interface that is replaced during the reads has another
    // index after them, so the counters can belong to two interfaces.
    const auto index_after = read(base / "ifindex");
    for (const auto *text : {&index, &index_after}) {
        if (!*text) {
            return std::unexpected(ReadFailure{FailureKind::binding, text->error()});
        }
    }
    if (*index != *index_after || parse_interface_index(*index) != binding.index) {
        const Error changed{L"Interface index of " + wide(binding.name) + L" changed", ENODEV};
        return std::unexpected(ReadFailure{FailureKind::binding, changed});
    }
    // The identity is confirmed, so the other failures are failures of the values.
    for (const auto *text : {&state, &received, &sent}) {
        if (!*text) {
            return std::unexpected(ReadFailure{FailureKind::counter, text->error()});
        }
    }
    const auto received_bytes = parse_number(*received, kAnyU64);
    const auto sent_bytes = parse_number(*sent, kAnyU64);
    const auto link = parse_link_state(*state);
    if (!received_bytes || !sent_bytes || !link) {
        const Error malformed{L"Read the counters and state of interface " + wide(binding.name), 0};
        return std::unexpected(ReadFailure{FailureKind::counter, malformed});
    }
    // "unknown" is the state of an interface whose driver reports none (for example WireGuard).
    const bool connected = *link == LinkState::up || *link == LinkState::unknown;
    return InterfaceCounters{*received_bytes, *sent_bytes, connected};
}
Checked<std::array<Metric, 2>> NetworkProvider::sample(const InterfaceBinding &binding) {
    if (interface_ != binding) {
        reset();
        interface_ = binding;
    }
    if (last_error_ && now_() < retry_) {
        return std::unexpected(ReadFailure{FailureKind::counter, *last_error_});
    }
    auto counters = reader_(binding);
    // Timestamp the completed observation, not the start of unrelated CPU/disk collection.
    const auto observed = now_();
    if (!counters && counters.error().kind == FailureKind::binding) {
        // The collector removes the binding and resets this provider (see unbind_network).
        return std::unexpected(std::move(counters.error()));
    }
    if (!counters) {
        download_.reset();
        upload_.reset();
        last_error_ = std::move(counters.error().error);
        retry_ = observed + std::chrono::seconds(delay_);
        delay_ = std::min(delay_ * 2, 30U);
        return std::unexpected(ReadFailure{FailureKind::counter, *last_error_});
    }
    last_error_.reset();
    retry_ = {};
    delay_ = 1;
    if (!counters->connected) {
        download_.reset();
        upload_.reset();
        Metric disconnected{0, Status::unavailable, Unit::bytes_per_second, observed};
        disconnected.detail = L"Interface is disconnected";
        return std::array{disconnected, disconnected};
    }
    return std::array{download_.sample(counters->received, observed),
                      upload_.sample(counters->sent, observed)};
}
void NetworkProvider::reset() noexcept {
    download_.reset();
    upload_.reset();
    interface_.reset();
    last_error_.reset();
    retry_ = {};
    delay_ = 1;
}
bool same_catalog(const Catalog &left, const Catalog &right) {
    return left.disks == right.disks && left.gpus == right.gpus &&
           left.networks == right.networks && left.detail == right.detail &&
           same_topology(left.processors, right.processors);
}
Collector::Collector(Inventory &inventory, TemperatureCadence &cadence, CollectorIo io)
    : inventory_(inventory), io_(std::move(io)), stat_path_(io_.root / "proc/stat"),
      meminfo_path_(io_.root / "proc/meminfo"), diskstats_path_(io_.root / "proc/diskstats"),
      network_provider_(interface_reader(io_.root), io_.now),
      temperatures_(cadence, io_.root, io_.now) {}
void Collector::configure(const Settings &settings) {
    settings_ = settings;
    cpu_samples_.reset();
    disk_rates_.clear();
    network_provider_.reset();
    network_binding_.reset();
    network_.reset();
    network_discovery_error_.reset();
    temperatures_.configure(settings);
    rescan();
}
void Collector::rescan() {
    disk_names_ = disk_name_signature(diskstats_path_, text_, disk_lines_);
    auto discovery =
        io_.discover ? io_.discover() : discover_devices(io_.root, inventory_.disk_history);
    auto &catalog = discovery.catalog;
    // Failed scans cannot establish disappearance; keep the last complete inventory.
    retain_inventory(catalog.disks, inventory_.disks, catalog.detail, L"Disk",
                     discovery.disk_error);
    retain_inventory(catalog.networks, inventory_.networks, catalog.detail, L"Network",
                     discovery.network_error);
    if (discovery.route_error) {
        const auto text = error_text(*discovery.route_error);
        catalog.detail += L"Network route discovery failed: " + text + L". ";
    }
    if (discovery.cpu_error) {
        const auto text = error_text(*discovery.cpu_error);
        catalog.processors = inventory_.processors;
        catalog.detail += L"CPU topology discovery failed: " + text + L". ";
    } else {
        inventory_.processors = catalog.processors;
    }
    // A complete scan also removes a CPU that only /proc/stat showed. A failed scan keeps it.
    if (!discovery.cpu_error || !same_topology(catalog.processors, catalog_.processors)) {
        cpu_samples_.configure(catalog.processors);
    }
    // A scan that changes the binding of any disk (identity, name, number or sequence number)
    // restarts the rates of all disks (a limit of the first build). So does a failed disk scan,
    // because its samples confirm no disk. A scan that changes only labels keeps them.
    if (discovery.disk_error || !same_disk_bindings(catalog.disks, discovery.disk_sequences,
                                                    catalog_.disks, disk_sequences_)) {
        disk_rates_.clear();
    }
    if (!discovery.disk_error) {
        // Only a complete scan binds the disks again.
        disk_sequences_ = std::move(discovery.disk_sequences);
        rejected_disks_.clear();
    }
    disk_discovery_error_ = std::move(discovery.disk_error);
    network_scan_error_ = std::move(discovery.network_error);
    network_route_error_ = std::move(discovery.route_error);
    catalog_ = std::move(catalog);
    rescan_wanted_ = false;

    const bool automatic_network = settings_.network_id.empty();
    auto network = network_route_error_ && automatic_network
                       ? std::nullopt
                       : select_device(catalog_.networks, settings_.network_id);
    const auto &network_error =
        network_scan_error_ || !automatic_network ? network_scan_error_ : network_route_error_;
    // Routes and display labels do not change an explicitly bound interface's counters.
    const bool network_rebound =
        network.has_value() != network_.has_value() ||
        (network && network_ &&
         (network->runtime_id != network_->runtime_id || network->id != network_->id));
    // A sample that could not confirm the binding removed it, so the scan binds again.
    if (network_rebound || !network_binding_ ||
        network_error.has_value() != network_discovery_error_.has_value()) {
        network_provider_.reset();
        network_binding_.reset();
        if (settings_.network_visible && network && !network_error) {
            network_binding_ = InterfaceBinding{utf8(network->id), network->runtime_id};
        }
    }
    network_discovery_error_ = network_error;
    network_ = std::move(network);
    temperatures_.rescan(catalog_, disk_discovery_error_.has_value(), disk_sequences_);
}
Snapshot Collector::sample_counters() {
    Snapshot snapshot;
    snapshot.timestamp = io_.now();
    // The temperature pass fills these readings before delivery.
    snapshot.disk_discovery = {};
    snapshot.cpu_temperature = {.metric = {.unit = Unit::celsius}};
    snapshot.gpu_temperature = {.metric = {.unit = Unit::celsius}};
    // A provider exception fails only its own family.
    try {
        cpu(snapshot);
    } catch (...) {
        const auto failure = provider_exception(io_.now(), Unit::percent, L"CPU");
        cpu_samples_.fail(snapshot.processors, failure);
    }
    try {
        memory(snapshot);
    } catch (...) {
        gauge(snapshot, Gauge::ram) = provider_exception(io_.now(), Unit::percent, L"RAM");
        snapshot.ram_used_bytes = gauge(snapshot, Gauge::ram);
        snapshot.ram_used_bytes.unit = Unit::bytes;
    }
    try {
        disks(snapshot);
    } catch (...) {
        for (auto &disk : snapshot.disks) {
            disk.read = provider_exception(io_.now(), Unit::bytes_per_second, L"Disk");
            disk.write = disk.read;
            disk.active = disk.read;
            disk.active.unit = Unit::percent;
            disk.read.identity = disk.write.identity = disk.active.identity = disk.id;
        }
    }
    try {
        network(snapshot);
    } catch (...) {
        for (const auto kind : {Gauge::download, Gauge::upload}) {
            gauge(snapshot, kind) = provider_exception(io_.now(), gauge_unit(kind), L"Network");
        }
    }
    gpu(snapshot);
    if (settings_.network_visible) {
        for (const auto kind : {Gauge::download, Gauge::upload}) {
            gauge(snapshot, kind).identity = snapshot.network_id;
        }
    }
    return snapshot;
}
void Collector::sample_temperatures(Snapshot &snapshot) {
    temperatures_.sample();
    for (auto &disk : snapshot.disks) {
        const auto device = std::ranges::find(catalog_.disks, disk.id, &Device::id);
        // A hidden disk, a failed disk scan and a rejected disk give no rates and no temperature
        // to check.
        if (device == catalog_.disks.end() || disk_discovery_error_ ||
            disk_hidden(settings_.hidden_disks, disk.id) || rejected_disks_.contains(disk.id)) {
            continue;
        }
        // This check comes after the sensor read, also after a failed one, so it also finds a
        // disk that changed or went away before it. The rates of this sample can then be of the
        // old disk, so they go too.
        if (!same_sequence(io_.root, disk_sequences_, disk.id, utf8(device->device_path))) {
            reject_disk(disk, kDiskChanged);
        }
    }
    // The last step, after each check of this pass: a rejected source gives its reason to each
    // of its disks, also to the other namespaces of the controller.
    temperatures_.copy_to(snapshot);
}
void Collector::reject_disk(DiskReading &reading, const wchar_t *reason) {
    disk_rates_.erase(reading.id);
    rejected_disks_.insert_or_assign(reading.id, reason);
    temperatures_.reject_disk(reading.id, reason);
    rescan_wanted_ = true;
    const auto now = io_.now();
    reading.read = reading.write = unavailable(now, Unit::bytes_per_second, reason);
    reading.active = unavailable(now, Unit::percent, reason);
    reading.read.identity = reading.write.identity = reading.active.identity = reading.id;
}
void Collector::cpu(Snapshot &snapshot) {
    auto parsed = read_file(stat_path_, kProcFileLimit, text_);
    if (parsed) {
        parsed = parse_proc_stat(text_, cpu_lines_);
    }
    const auto observed = io_.now();
    if (!parsed) {
        cpu_samples_.fail(snapshot.processors, failed(observed, Unit::percent, parsed.error()));
        return;
    }
    // A CPU that the scan did not see asks for a scan, which gives it its core and class.
    const bool added = cpu_samples_.apply(snapshot.processors, cpu_lines_, observed);
    rescan_wanted_ = rescan_wanted_ || added;
}
void Collector::memory(Snapshot &snapshot) {
    std::optional<MemoryInfo> info;
    auto parsed = read_file(meminfo_path_, kProcFileLimit, text_);
    if (parsed) {
        auto values = parse_meminfo(text_);
        if (values) {
            info = *values;
        } else {
            parsed = std::unexpected(values.error());
        }
    }
    const auto observed = io_.now();
    if (info) {
        set_physical_memory(snapshot, info->total, info->available, observed);
    } else {
        gauge(snapshot, Gauge::ram) = failed(observed, Unit::percent, parsed.error());
        snapshot.ram_used_bytes = gauge(snapshot, Gauge::ram);
        snapshot.ram_used_bytes.unit = Unit::bytes;
    }
    snapshot.ram_used_bytes.identity = L"physical-memory";
    gauge(snapshot, Gauge::ram).identity = L"physical-memory";
}
void Collector::disks(Snapshot &snapshot) {
    const auto &devices = catalog_.disks;
    snapshot.disks.clear();
    snapshot.disks.reserve(devices.size());
    const Metric empty_rate{.unit = Unit::bytes_per_second};
    for (const auto &device : devices) {
        // The disk counters and the temperature pass populate the diagnostics before delivery.
        snapshot.disks.push_back({device.id,
                                  device.label,
                                  empty_rate,
                                  empty_rate,
                                  {},
                                  {.metric = {.unit = Unit::celsius}}});
    }
    const auto now = io_.now();
    if (disk_discovery_error_) {
        snapshot.disk_discovery = discovery_failed(now, Unit::percent, *disk_discovery_error_);
        for (auto &reading : snapshot.disks) {
            if (disk_hidden(settings_.hidden_disks, reading.id)) {
                continue;
            }
            reading.active = snapshot.disk_discovery;
            reading.active.identity = reading.id;
            reading.read = reading.write = reading.active;
            reading.read.unit = reading.write.unit = Unit::bytes_per_second;
        }
        return;
    }
    snapshot.disk_discovery = {.timestamp = now};
    if (devices.empty()) {
        snapshot.disk_discovery.detail = L"No physical disk discovered";
    }
    // Read also when no disk is shown: a changed list of names finds a disk that appeared.
    auto parsed = read_file(diskstats_path_, kProcFileLimit, text_);
    if (parsed) {
        parsed = parse_diskstats(text_, disk_lines_);
    }
    const auto observed = io_.now();
    if (parsed) {
        // A check that was unknown at the scan (a failed read) asks for a scan as well.
        const auto names = name_signature(disk_lines_);
        rescan_wanted_ = rescan_wanted_ || !disk_names_ || *disk_names_ != names;
        disk_names_ = names;
    }
    for (std::size_t i = 0; i < snapshot.disks.size(); ++i) {
        auto &reading = snapshot.disks[i];
        // A hidden disk gets no baseline. Only configure changes the hidden disks, and it
        // removes every baseline, so a disk that is shown again primes again.
        if (disk_hidden(settings_.hidden_disks, reading.id)) {
            continue;
        }
        const auto &device = devices[i];
        if (!parsed) {
            reading.read = reading.write = failed(observed, Unit::bytes_per_second, parsed.error());
            reading.active = failed(observed, Unit::percent, parsed.error());
            reading.read.identity = reading.write.identity = reading.active.identity = device.id;
            continue;
        }
        const auto rejected = rejected_disks_.find(device.id);
        if (rejected != rejected_disks_.end()) {
            reading.read = unavailable(observed, Unit::bytes_per_second, rejected->second);
            reading.write = reading.read;
            reading.active = unavailable(observed, Unit::percent, rejected->second);
            reading.read.identity = reading.write.identity = reading.active.identity = device.id;
            continue;
        }
        auto &rates = disk_rates_[device.id];
        if (rates.name.empty()) {
            rates.name = utf8(device.device_path);
        }
        // The parser allows one record for each name and for each number other than 0:0. The
        // kernel writes a dev file only for a major number other than 0, so the record with the
        // number of the disk is the only candidate. Its name must be the name of the disk.
        const auto major = static_cast<unsigned>(device.runtime_id >> 32U);
        const auto minor = static_cast<unsigned>(device.runtime_id & 0xFFFFFFFFU);
        const auto line = std::ranges::find_if(disk_lines_, [&](const DiskLine &candidate) {
            return candidate.major == major && candidate.minor == minor;
        });
        if (line == disk_lines_.end() || line->name != rates.name) {
            // The disk went away, or another device has its number.
            reject_disk(reading, line == disk_lines_.end() ? kNoDisk : kDiskChanged);
            continue;
        }
        // The sequence number is read after the counters, so this also finds an earlier change.
        if (!same_sequence(io_.root, disk_sequences_, device.id, rates.name)) {
            reject_disk(reading, kDiskChanged);
            continue;
        }
        reading.read = disk_bytes(rates.read.sample(line->sectors_read, observed));
        reading.write = disk_bytes(rates.write.sample(line->sectors_written, observed));
        reading.active = disk_busy(rates.busy.sample(line->io_ticks, observed));
        reading.read.identity = reading.write.identity = reading.active.identity = device.id;
    }
}
void Collector::network(Snapshot &snapshot) {
    if (network_) {
        snapshot.network_id = network_->id;
        snapshot.network_label = network_->label;
    }
    if (!settings_.network_visible) {
        if (!network_) {
            snapshot.network_label = L"Network";
        }
        for (auto kind : {Gauge::download, Gauge::upload}) {
            gauge(snapshot, kind) = {.unit = Unit::bytes_per_second};
        }
        return;
    }
    const auto now = io_.now();
    if (network_discovery_error_) {
        auto metric = discovery_failed(now, Unit::bytes_per_second, *network_discovery_error_);
        gauge(snapshot, Gauge::download) = metric;
        gauge(snapshot, Gauge::upload) = std::move(metric);
        return;
    }
    // The binding that the settings want now, by the rule of the scan. A difference, also a read
    // failure, removes the binding.
    std::optional<Error> error;
    const auto wanted = wanted_interface(io_.root, utf8(settings_.network_id), error);
    if (!wanted) {
        error = wanted.error();
    }
    const auto *reason = network_ ? kInterfaceChanged : kNoDevice;
    if (error || *wanted != network_binding_) {
        unbind_network(snapshot, error ? discovery_failed(now, Unit::bytes_per_second, *error)
                                       : unavailable(now, Unit::bytes_per_second, reason));
        return;
    }
    if (!network_binding_) {
        // The settings want no interface that is present, and none is bound.
        const auto metric = unavailable(now, Unit::bytes_per_second, reason);
        gauge(snapshot, Gauge::download) = metric;
        gauge(snapshot, Gauge::upload) = metric;
        return;
    }
    const auto values = network_provider_.sample(*network_binding_);
    if (values) {
        gauge(snapshot, Gauge::download) = (*values)[0];
        gauge(snapshot, Gauge::upload) = (*values)[1];
        return;
    }
    const auto failure = failed(io_.now(), Unit::bytes_per_second, values.error().error);
    if (values.error().kind == FailureKind::binding) {
        unbind_network(snapshot, failure);
        return;
    }
    gauge(snapshot, Gauge::download) = failure;
    gauge(snapshot, Gauge::upload) = failure;
}
void Collector::unbind_network(Snapshot &snapshot, const Metric &reason) {
    network_binding_.reset();
    network_provider_.reset();
    rescan_wanted_ = true;
    gauge(snapshot, Gauge::download) = reason;
    gauge(snapshot, Gauge::upload) = reason;
}
void Collector::gpu(Snapshot &snapshot) const {
    snapshot.gpu_label = L"GPU";
    const auto now = io_.now();
    for (const auto kind : {Gauge::gpu_3d, Gauge::gpu_decode, Gauge::gpu_memory}) {
        gauge(snapshot, kind) = Metric{};
        if (settings_.gpu_visible) {
            gauge(snapshot, kind) = unavailable(now, gauge_unit(kind), kNoGpu);
        }
    }
    snapshot.gpu_memory_bytes = gauge(snapshot, Gauge::gpu_memory);
    snapshot.gpu_memory_bytes.unit = Unit::bytes;
}
} // namespace loadbar::linux_os
#endif
