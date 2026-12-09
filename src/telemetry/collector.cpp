#include "telemetry/collector.hpp"

#include <algorithm>
#include <cmath>
#include <combaseapi.h>
#include <format>
#include <initializer_list>
#include <map>

namespace loadbar {
namespace {
Metric unavailable(Clock::time_point now, Unit unit, std::wstring_view reason) {
    return {0, Status::unavailable, unit, now, {}, std::wstring(reason)};
}
Metric failed(Clock::time_point now, Unit unit, const Error &error) {
    return {0,    error.code == ERROR_NOT_READY ? Status::warming_up : Status::error,
            unit, now,
            {},   error_text(error)};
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
               a.efficiency_class == b.efficiency_class;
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
} // namespace
bool same_catalog(const Catalog &left, const Catalog &right) {
    return left.disks == right.disks && left.gpus == right.gpus &&
           left.networks == right.networks && left.detail == right.detail &&
           same_topology(left.processors, right.processors);
}
void CpuSamples::configure(const std::vector<Processor> &topology) {
    // A successful scan still prunes PDH-only identities, even if mapped topology is unchanged.
    if (topology_.size() == discovered_.size() && same_topology(discovered_, topology)) {
        return;
    }
    discovered_ = topology;
    topology_ = topology;
    reindex();
}
void CpuSamples::reindex() {
    std::ranges::sort(topology_, [](const Processor &a, const Processor &b) {
        return a.core == b.core ? a.id < b.id : a.core < b.core;
    });
    indices_.clear();
    for (std::size_t index = 0; index < topology_.size(); ++index) {
        auto &processor = topology_[index];
        indices_.try_emplace(processor.id, index);
        processor.utilization.identity =
            std::format(L"processor:{},{}", processor.id.group, processor.id.number);
    }
}
void CpuSamples::apply(std::vector<Processor> &output, const std::vector<CounterItem> &items,
                       Clock::time_point now) {
    output = topology_;
    const auto previous_count = topology_.size();
    seen_.assign(output.size(), false);
    for (const auto &item : items) {
        const auto id = parse_processor(item.name);
        if (!id) {
            continue;
        }
        const auto known = indices_.find(*id);
        std::size_t index{};
        if (known != indices_.end()) {
            index = known->second;
        } else {
            // Missing/error arrays are not evidence of processor removal. Retain only identity
            // metadata; DisplayContinuity owns the last value. A completed topology scan prunes it.
            if (topology_.size() >= 65536) {
                throw std::length_error("CPU identity retention exhausted");
            }
            index = topology_.size();
            topology_.push_back({*id, 100000U + id->group * 64 + id->number, false, {}});
            topology_.back().utilization.identity =
                std::format(L"processor:{},{}", id->group, id->number);
            indices_.emplace(*id, index);
            output.push_back(topology_.back());
            seen_.push_back(false);
        }
        auto &metric = output[index].utilization;
        auto identity = std::move(metric.identity);
        metric = !seen_[index]
                     ? item.metric
                     : failed(now, Unit::percent, {L"Duplicate CPU counter", ERROR_DUP_NAME});
        metric.identity = std::move(identity);
        seen_[index] = true;
    }
    for (std::size_t index = 0; index < output.size(); ++index) {
        if (!seen_[index]) {
            auto &metric = output[index].utilization;
            auto identity = std::move(metric.identity);
            metric = unavailable(now, Unit::percent, L"Logical processor counter absent");
            metric.identity = std::move(identity);
        }
    }
    if (topology_.size() != previous_count) {
        reindex();
        std::ranges::sort(output, [](const Processor &a, const Processor &b) {
            return a.core == b.core ? a.id < b.id : a.core < b.core;
        });
    }
}
const std::vector<EngineSample> &GpuSamples::read(const std::vector<CounterItem> &items,
                                                  std::uint64_t selected_luid) {
    for (auto &[name, entry] : identities_) {
        (void)name;
        entry.seen = false;
    }
    std::size_t count{};
    for (const auto &item : items) {
        auto found = identities_.find(item.name);
        std::optional<EngineId> uncached;
        const std::optional<EngineId> *identity{};
        if (found == identities_.end() && identities_.size() < kMaximumCachedNames) {
            found = identities_.try_emplace(item.name, Entry{parse_engine(item.name), true}).first;
        }
        if (found != identities_.end()) {
            found->second.seen = true;
            identity = &found->second.identity;
        } else {
            uncached = parse_engine(item.name);
            identity = &uncached;
        }
        if (!*identity || (*identity)->luid != selected_luid ||
            ((*identity)->type != L"3D" && (*identity)->type != L"VideoDecode")) {
            continue;
        }
        if (count == samples_.size()) {
            samples_.emplace_back();
        }
        samples_[count].id = **identity;
        samples_[count].metric = item.metric;
        ++count;
    }
    samples_.resize(count);
    std::erase_if(identities_, [](const auto &entry) { return !entry.second.seen; });
    return samples_;
}
void GpuSamples::deactivate() {
    identities_.clear();
    std::vector<EngineSample>{}.swap(samples_);
    aggregation_.release();
}
CounterSource::CounterSource(std::vector<std::wstring> paths, Unit unit)
    : paths_(std::move(paths)), unit_(unit) {}
void CounterSource::reset() {
    query_.reset();
    open_ = false;
    retry_ = {};
    delay_ = 1;
}
void CounterSource::deactivate() {
    reset();
    query_.deactivate();
    std::vector<std::vector<CounterItem>>{}.swap(arrays_);
    last_error_ = {};
}
Result<std::span<const std::vector<CounterItem>>>
CounterSource::sample(decltype(&Clock::now) clock) {
    if (delay_ > 1 && clock() < retry_) {
        return std::unexpected(last_error_);
    }
    const auto result = (open_ ? Result<void>{} : query_.open(paths_)).and_then([&] {
        open_ = true;
        return query_.collect(&PdhCollectQueryData, clock);
    });
    if (!result) {
        last_error_ = result.error();
        retry_ = clock() + std::chrono::seconds(delay_);
        delay_ = std::min(delay_ * 2, 30U);
        query_.reset();
        open_ = false;
        return std::unexpected(last_error_);
    }
    arrays_.resize(paths_.size());
    for (std::size_t index = 0; index < paths_.size(); ++index) {
        auto values = query_.array(index, unit_, arrays_[index]);
        if (!values) {
            if (values.error().code != ERROR_NOT_READY) {
                last_error_ = values.error();
                retry_ = clock() + std::chrono::seconds(delay_);
                delay_ = std::min(delay_ * 2, 30U);
            }
            return std::unexpected(values.error());
        }
    }
    delay_ = 1;
    return arrays_;
}
Collector::Collector(DeviceInventory &devices, CpuSamples &processors, TemperatureCadence &cadence,
                     Discover discover)
    : known_devices_(devices), discover_(std::move(discover)), cpu_samples_(processors),
      cpu_({L"\\Processor Information(*)\\% Processor Time"}, Unit::percent),
      disk_io_(
          {L"\\PhysicalDisk(*)\\Disk Read Bytes/sec", L"\\PhysicalDisk(*)\\Disk Write Bytes/sec"},
          Unit::bytes_per_second),
      disk_idle_({L"\\PhysicalDisk(*)\\% Idle Time"}, Unit::percent),
      gpu_engines_({L"\\GPU Engine(*)\\Utilization Percentage"}, Unit::percent),
      gpu_memory_({L"\\GPU Adapter Memory(*)\\Dedicated Usage"}, Unit::bytes),
      gpu_shared_({L"\\GPU Adapter Memory(*)\\Shared Usage"}, Unit::bytes), temperatures_(cadence) {
}
void Collector::configure(const Settings &settings, bool reset, bool reset_gpu, bool reset_network,
                          bool reset_temperatures, DeviceRefresh refresh) {
    bool cpu_changed{}, disk_rebound{}, gpu_trust_changed{};
    if (refresh == DeviceRefresh::scan) {
        auto discovery = discover_ ? discover_() : discover_devices();
        auto &catalog = discovery.catalog;
        // Failed scans cannot establish disappearance or a safe counter binding.
        retain_inventory(catalog.disks, known_devices_.disks, catalog.detail, L"Disk",
                         discovery.disk_error);
        retain_inventory(catalog.gpus, known_devices_.gpus, catalog.detail, L"GPU",
                         discovery.gpu_error);
        retain_inventory(catalog.networks, known_devices_.networks, catalog.detail, L"Network",
                         discovery.network_error);
        if (discovery.route_error) {
            catalog.detail +=
                L"Network route discovery failed: " + error_text(*discovery.route_error) + L". ";
        }
        if (discovery.cpu_error) {
            catalog.processors = cpu_samples_.discovered();
            catalog.detail += L"CPU topology discovery failed: " +
                              error_text(*discovery.cpu_error) +
                              L". Keeping known processor identities. ";
        } else {
            cpu_samples_.configure(catalog.processors);
        }
        cpu_changed = !same_topology(catalog.processors, catalog_.processors);
        disk_rebound = catalog.disks != catalog_.disks;
        gpu_trust_changed = discovery.gpu_error.has_value() != gpu_discovery_error_.has_value();
        disk_discovery_error_ = std::move(discovery.disk_error);
        gpu_discovery_error_ = std::move(discovery.gpu_error);
        network_scan_error_ = std::move(discovery.network_error);
        network_route_error_ = std::move(discovery.route_error);
        catalog_ = std::move(catalog);
    }
    auto gpu = select_device(catalog_.gpus, settings.gpu_id);
    const bool automatic_network = settings.network_id.empty();
    auto network = network_route_error_ && automatic_network
                       ? std::nullopt
                       : select_device(catalog_.networks, settings.network_id);
    const auto &network_error =
        network_scan_error_ || !automatic_network ? network_scan_error_ : network_route_error_;
    // Routes and display labels do not change an explicitly bound interface's counters.
    const bool network_rebound =
        network.has_value() != network_.has_value() ||
        (network && network_ &&
         (network->runtime_id != network_->runtime_id || network->id != network_->id));
    const bool reset_network_binding =
        reset || reset_network || network_rebound || settings.network_visible != network_visible_ ||
        network_error.has_value() != network_discovery_error_.has_value();
    const bool reset_gpu_binding = reset || reset_gpu || gpu != gpu_ ||
                                   settings.gpu_visible != gpu_visible_ || gpu_trust_changed;
    network_discovery_error_ = network_error;
    if (reset || cpu_changed) {
        cpu_.reset();
    }
    const bool disk_sampling =
        !disk_discovery_error_ && std::ranges::any_of(catalog_.disks, [&](const auto &disk) {
            return disk_visible(disk.id, settings);
        });
    if (!disk_sampling && disk_sampling_) {
        disk_io_.deactivate();
        disk_idle_.deactivate();
    } else if (disk_sampling && (reset || disk_rebound || !disk_sampling_)) {
        disk_io_.reset();
        disk_idle_.reset();
    }
    if (reset_network_binding) {
        network_provider_.reset();
        network_binding_.reset();
        if (settings.network_visible && network && !network_discovery_error_) {
            InterfaceBinding binding{network->runtime_id};
            const auto code = IIDFromString(network->id.c_str(), &binding.guid);
            if (FAILED(code) || binding.guid == GUID{}) {
                network_discovery_error_ =
                    Error{L"Decode network interface GUID",
                          FAILED(code) ? static_cast<DWORD>(code) : ERROR_INVALID_DATA};
            } else {
                network_binding_ = binding;
            }
        }
    }
    if (reset_gpu_binding) {
        const bool sampling_gpu = settings.gpu_visible && gpu.has_value() && !gpu_discovery_error_;
        if (sampling_gpu) {
            gpu_engines_.reset();
        } else {
            // Observation continuity is separate from the inactive counter buffers.
            gpu_engines_.deactivate();
            gpu_samples_.deactivate();
        }
        if (sampling_gpu && gpu->memory_scope_known && gpu->capacity != 0) {
            gpu_memory_.reset();
        } else {
            gpu_memory_.deactivate();
        }
        gpu_shared_.deactivate();
        gpu_shared_idle_since_.reset();
    }
    hidden_disks_ = settings.hidden_disks;
    disk_sampling_ = disk_sampling;
    network_ = std::move(network);
    gpu_ = std::move(gpu);
    network_visible_ = settings.network_visible;
    gpu_visible_ = settings.gpu_visible;
    gpu_temperatures_enabled_ = gpu_visible_ && settings.show_temperatures;
    const std::optional<Device> no_gpu;
    temperatures_.configure(catalog_, gpu_discovery_error_ ? no_gpu : gpu_, settings,
                            reset || reset_temperatures, disk_discovery_error_.has_value(),
                            reset_gpu_binding);
}
void Collector::cpu(Snapshot &snapshot, Clock::time_point now) {
    auto values = cpu_.sample();
    if (values) {
        cpu_samples_.apply(snapshot.processors, (*values)[0], now);
    } else {
        snapshot.processors = cpu_samples_.topology();
        for (auto &processor : snapshot.processors) {
            auto identity = std::move(processor.utilization.identity);
            processor.utilization = failed(now, Unit::percent, values.error());
            processor.utilization.identity = std::move(identity);
        }
    }
}
template <class ReadIo, class ReadIdle>
void collect_disk_impl(Snapshot &snapshot, const std::vector<Device> &devices,
                       Clock::time_point now, const ReadIo &read_io, const ReadIdle &read_idle,
                       const Error *discovery_error, const HiddenDiskIds &hidden_disks) {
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
    if (discovery_error) {
        snapshot.disk_discovery = {
            0, Status::error, Unit::percent, now, {}, error_text(*discovery_error)};
        for (auto &reading : snapshot.disks) {
            if (disk_hidden(hidden_disks, reading.id)) {
                continue;
            }
            reading.active = snapshot.disk_discovery;
            reading.active.identity = reading.id;
            reading.read = reading.write = reading.active;
            reading.read.unit = reading.write.unit = Unit::bytes_per_second;
        }
        // Keep raw errors: DisplayContinuity supplies only the last valid presentation.
        // Never collect against potentially reassigned PhysicalDisk numbers until rediscovery.
        return;
    }
    snapshot.disk_discovery = {.timestamp = now};
    if (devices.empty()) {
        snapshot.disk_discovery.detail = L"No physical disk discovered";
        return;
    }
    if (std::ranges::none_of(
            devices, [&](const auto &device) { return !disk_hidden(hidden_disks, device.id); })) {
        return;
    }
    try {
        auto values = read_io();
        if (values && values->size() != 2) {
            values = std::unexpected(Error{L"Disk I/O counter array count", ERROR_INVALID_DATA});
        }
        for (std::size_t i = 0; i < snapshot.disks.size(); ++i) {
            auto &reading = snapshot.disks[i];
            if (disk_hidden(hidden_disks, reading.id)) {
                continue;
            }
            const auto &device = devices[i];
            reading.read = values ? disk_counter((*values)[0], device, now)
                                  : failed(now, Unit::bytes_per_second, values.error());
            reading.write = values ? disk_counter((*values)[1], device, now)
                                   : failed(now, Unit::bytes_per_second, values.error());
            reading.read.identity = reading.write.identity = device.id;
        }
    } catch (...) {
        for (auto &reading : snapshot.disks) {
            if (disk_hidden(hidden_disks, reading.id)) {
                continue;
            }
            reading.read = reading.write =
                failed(now, Unit::bytes_per_second,
                       {L"Disk provider exception", ERROR_UNHANDLED_EXCEPTION});
            reading.read.identity = reading.write.identity = reading.id;
        }
    }
    // A missing idle counter must not suppress successfully collected throughput.
    try {
        auto values = read_idle();
        if (values && values->size() != 1) {
            values = std::unexpected(Error{L"Disk idle counter array count", ERROR_INVALID_DATA});
        }
        for (std::size_t i = 0; i < snapshot.disks.size(); ++i) {
            auto &reading = snapshot.disks[i];
            if (disk_hidden(hidden_disks, reading.id)) {
                continue;
            }
            reading.active =
                values
                    ? disk_active_time(disk_counter((*values)[0], devices[i], now, Unit::percent))
                    : failed(now, Unit::percent, values.error());
            reading.active.identity = reading.id;
        }
    } catch (...) {
        for (auto &reading : snapshot.disks) {
            if (disk_hidden(hidden_disks, reading.id)) {
                continue;
            }
            reading.active = failed(now, Unit::percent,
                                    {L"Disk idle provider exception", ERROR_UNHANDLED_EXCEPTION});
            reading.active.identity = reading.id;
        }
    }
}
void collect_disk_readings(Snapshot &snapshot, const std::vector<Device> &devices,
                           Clock::time_point now, const DiskCounterRead &read_io,
                           const DiskCounterRead &read_idle, const Error *discovery_error,
                           const HiddenDiskIds &hidden_disks) {
    collect_disk_impl(snapshot, devices, now, read_io, read_idle, discovery_error, hidden_disks);
}
void Collector::disk(Snapshot &snapshot, Clock::time_point now) {
    collect_disk_impl(
        snapshot, catalog_.disks, now, [&] { return disk_io_.sample(); },
        [&] { return disk_idle_.sample(); },
        disk_discovery_error_ ? &*disk_discovery_error_ : nullptr, hidden_disks_);
}
void Collector::network(Snapshot &snapshot, Clock::time_point now) {
    if (network_) {
        snapshot.network_id = network_->id;
        snapshot.network_label = network_->label;
    }
    if (!network_visible_) {
        if (!network_) {
            snapshot.network_label = L"Network";
        }
        for (auto kind : {Gauge::download, Gauge::upload}) {
            gauge(snapshot, kind) = {.unit = Unit::bytes_per_second};
        }
        return;
    }
    if (network_discovery_error_) {
        auto metric = discovery_failed(now, Unit::bytes_per_second, *network_discovery_error_);
        gauge(snapshot, Gauge::download) = metric;
        gauge(snapshot, Gauge::upload) = std::move(metric);
        return;
    }
    if (!network_binding_) {
        for (auto kind : {Gauge::download, Gauge::upload}) {
            gauge(snapshot, kind) = unavailable(
                now, gauge_unit(kind), L"Select an available, unambiguous device in Settings");
        }
        return;
    }
    const auto values = network_provider_.sample(*network_binding_);
    gauge(snapshot, Gauge::download) =
        values ? (*values)[0] : failed(now, Unit::bytes_per_second, values.error());
    gauge(snapshot, Gauge::upload) =
        values ? (*values)[1] : failed(now, Unit::bytes_per_second, values.error());
}
template <class ReadEngines, class ReadDedicated, class ReadShared>
std::optional<Clock::time_point>
collect_gpu_impl(Snapshot &snapshot, const Device &device, Clock::time_point now,
                 const ReadEngines &read_engines, const ReadDedicated &read_dedicated,
                 const ReadShared &read_shared, GpuSamples &cache) {
    snapshot.gpu_label = device.label;
    snapshot.gpu_id = device.id;
    snapshot.gpu_memory_label = L"GPU VRAM";
    snapshot.gpu_memory_capacity = device.capacity;
    // Query failures are isolated: an engine failure must not suppress either memory source.
    const auto read = [](const auto &source) -> decltype(source()) {
        try {
            auto values = source();
            if (values && values->size() != 1) {
                return std::unexpected(Error{L"GPU counter array count", ERROR_INVALID_DATA});
            }
            return values;
        } catch (...) {
            return std::unexpected(Error{L"GPU provider exception", ERROR_UNHANDLED_EXCEPTION});
        }
    };
    const auto values = read(read_engines);
    if (values) {
        cache.read((*values)[0], device.runtime_id);
        gauge(snapshot, Gauge::gpu_3d) = cache.aggregate(device.runtime_id, L"3D", now);
        gauge(snapshot, Gauge::gpu_decode) =
            cache.aggregate(device.runtime_id, L"VideoDecode", now);
    } else {
        gauge(snapshot, Gauge::gpu_3d) = failed(now, Unit::percent, values.error());
        gauge(snapshot, Gauge::gpu_decode) = gauge(snapshot, Gauge::gpu_3d);
    }
    auto &selected = gauge(snapshot, Gauge::gpu_memory);
    const auto memory_reading = [&](const auto &source, std::uint64_t capacity) {
        // Discovery can already prove this source cannot yield a valid percentage.
        if (!device.memory_scope_known || !capacity) {
            return memory_percentage({}, device, capacity, now);
        }
        const auto values = read(source);
        return values ? memory_percentage((*values)[0], device, capacity, now,
                                          &snapshot.gpu_memory_bytes)
                      : failed(now, Unit::percent, values.error());
    };
    selected = memory_reading(read_dedicated, device.capacity);
    if (selected.status == Status::valid) {
        return selected.timestamp;
    }
    const auto dedicated = std::move(selected);
    selected = memory_reading(read_shared, device.shared_capacity);
    if (selected.status == Status::valid) {
        snapshot.gpu_memory_label = L"GPU shared";
        snapshot.gpu_memory_capacity = device.shared_capacity;
    } else if (dedicated.status == Status::error) {
        selected.status = Status::error;
    }
    selected.detail += L"; dedicated: " + status_text(dedicated.status) + L" " + dedicated.detail;
    selected.detail += L"; shared percentage uses the reported adapter shared-memory limit";
    if (selected.status != Status::valid) {
        snapshot.gpu_memory_bytes = selected;
        snapshot.gpu_memory_bytes.unit = Unit::bytes;
    }
    return std::nullopt;
}
std::optional<Clock::time_point> collect_gpu_readings(Snapshot &snapshot, const Device &device,
                                                      Clock::time_point now,
                                                      const DiskCounterRead &read_engines,
                                                      const DiskCounterRead &read_dedicated,
                                                      const DiskCounterRead &read_shared) {
    GpuSamples cache;
    return collect_gpu_impl(snapshot, device, now, read_engines, read_dedicated, read_shared,
                            cache);
}
void Collector::update_gpu_shared_lifetime(std::optional<Clock::time_point> dedicated_at) {
    constexpr auto kSharedIdleGrace = std::chrono::seconds(5);
    if (!dedicated_at || !gpu_shared_.has_sampling_state()) {
        gpu_shared_idle_since_.reset();
    } else if (!gpu_shared_idle_since_) {
        gpu_shared_idle_since_ = dedicated_at;
    } else if (*dedicated_at - *gpu_shared_idle_since_ >= kSharedIdleGrace) {
        gpu_shared_.deactivate();
        gpu_shared_idle_since_.reset();
    }
}
void Collector::gpu(Snapshot &snapshot, Clock::time_point now) {
    if (!gpu_visible_) {
        snapshot.gpu_id = gpu_ ? gpu_->id : L"";
        snapshot.gpu_label = gpu_ ? gpu_->label : L"GPU";
        if (gpu_) {
            snapshot.gpu_memory_label = gpu_->integrated ? L"GPU shared" : L"GPU VRAM";
            snapshot.gpu_memory_capacity =
                gpu_->integrated ? gpu_->shared_capacity : gpu_->capacity;
        }
        for (auto kind : {Gauge::gpu_3d, Gauge::gpu_decode, Gauge::gpu_memory}) {
            gauge(snapshot, kind) = {};
        }
        snapshot.gpu_memory_bytes = {.unit = Unit::bytes};
        return;
    }
    if (gpu_discovery_error_) {
        if (gpu_) {
            snapshot.gpu_id = gpu_->id;
            snapshot.gpu_label = gpu_->label;
        }
        auto metric = discovery_failed(now, Unit::percent, *gpu_discovery_error_);
        gauge(snapshot, Gauge::gpu_3d) = metric;
        gauge(snapshot, Gauge::gpu_decode) = metric;
        gauge(snapshot, Gauge::gpu_memory) = std::move(metric);
        return;
    }
    if (gpu_) {
        const auto dedicated_at = collect_gpu_impl(
            snapshot, *gpu_, now, [&] { return gpu_engines_.sample(); },
            [&] { return gpu_memory_.sample(); }, [&] { return gpu_shared_.sample(); },
            gpu_samples_);
        update_gpu_shared_lifetime(dedicated_at);
    } else {
        for (auto kind : {Gauge::gpu_3d, Gauge::gpu_decode, Gauge::gpu_memory}) {
            gauge(snapshot, kind) = unavailable(
                now, gauge_unit(kind), L"Select an available, unambiguous device in Settings");
        }
    }
}

void collect_physical_memory(Snapshot &snapshot, decltype(&GlobalMemoryStatusEx) read,
                             decltype(&Clock::now) clock) {
    MEMORYSTATUSEX memory{};
    memory.dwLength = sizeof(memory);
    const bool success = read(&memory) != FALSE;
    const auto error = success ? ERROR_SUCCESS : GetLastError();
    const auto observed = clock();
    if (success) {
        set_physical_memory(snapshot, memory.ullTotalPhys, memory.ullAvailPhys, observed);
    } else {
        gauge(snapshot, Gauge::ram) =
            failed(observed, Unit::percent, {L"GlobalMemoryStatusEx", error});
        snapshot.ram_used_bytes = gauge(snapshot, Gauge::ram);
        snapshot.ram_used_bytes.unit = Unit::bytes;
    }
    snapshot.ram_used_bytes.identity = L"physical-memory";
    gauge(snapshot, Gauge::ram).identity = L"physical-memory";
}

Snapshot Collector::sample_counters(Clock::time_point now) {
    // The following thermal pass populates CPU and GPU status before delivery.
    Snapshot snapshot{.timestamp = now,
                      .disk_discovery = {},
                      .cpu_temperature = {.metric = {.unit = Unit::celsius}},
                      .gpu_temperature = {.metric = {.unit = Unit::celsius}}};
    const auto isolate = [&](auto &&collect, std::initializer_list<Gauge> affected) {
        try {
            collect();
        } catch (...) {
            for (auto item : affected) {
                gauge(snapshot, item) = failed(now, gauge_unit(item),
                                               {L"Provider exception", ERROR_UNHANDLED_EXCEPTION});
            }
        }
    };
    try {
        cpu(snapshot, now);
    } catch (...) {
        snapshot.processors = cpu_samples_.topology();
        for (auto &processor : snapshot.processors) {
            auto identity = std::move(processor.utilization.identity);
            processor.utilization =
                failed(now, Unit::percent, {L"CPU provider exception", ERROR_UNHANDLED_EXCEPTION});
            processor.utilization.identity = std::move(identity);
        }
    }
    collect_physical_memory(snapshot);
    disk(snapshot, now);
    isolate([&] { network(snapshot, now); }, {Gauge::download, Gauge::upload});
    isolate([&] { gpu(snapshot, now); }, {Gauge::gpu_3d, Gauge::gpu_decode, Gauge::gpu_memory});
    if (gpu_visible_) {
        const auto &memory_status = gauge(snapshot, Gauge::gpu_memory);
        if (memory_status.status != Status::valid) {
            snapshot.gpu_memory_bytes = memory_status;
            snapshot.gpu_memory_bytes.unit = Unit::bytes;
        }
    }
    if (network_visible_) {
        for (auto kind : {Gauge::download, Gauge::upload}) {
            gauge(snapshot, kind).identity = snapshot.network_id;
        }
    }
    return snapshot;
}

void Collector::sample_temperatures(Snapshot &snapshot) {
    temperatures_.sample(snapshot, hidden_disks_);
    if (gpu_temperatures_enabled_ && gpu_discovery_error_) {
        snapshot.gpu_temperature.metric =
            discovery_failed(Clock::now(), Unit::celsius, *gpu_discovery_error_);
    }
}

void Collector::suspend_temperatures() {
    temperatures_.suspend();
}
SamplingWorker::SamplingWorker(HWND target, UINT message, Latest<Delivery> &destination,
                               SessionPeaks &peaks, DisplayContinuity &continuity,
                               DeviceInventory &devices, CpuSamples &processors,
                               TemperatureCadence &cadence, Settings settings,
                               std::uint64_t generation, std::uint64_t worker_id,
                               bool initially_paused)
    : SamplingWorker(target, message, destination, peaks, continuity, devices, processors, cadence,
                     std::move(settings), generation, worker_id, initially_paused, nullptr) {}
SamplingWorker::SamplingWorker(HWND target, UINT message, Latest<Delivery> &destination,
                               SessionPeaks &peaks, DisplayContinuity &continuity,
                               DeviceInventory &devices, CpuSamples &processors,
                               TemperatureCadence &cadence, Settings settings,
                               std::uint64_t generation, std::uint64_t worker_id,
                               bool initially_paused, std::unique_ptr<TestIo> test_io)
    : target_(target), message_(message), destination_(destination), peaks_(peaks),
      continuity_(continuity), known_devices_(devices), cpu_samples_(processors),
      temperature_cadence_(cadence), test_io_(std::move(test_io)), settings_(std::move(settings)),
      paused_(initially_paused), generation_(generation), worker_id_(worker_id),
      thread_([this](const std::stop_token &token) { run(token); }) {}
SamplingWorker::~SamplingWorker() {
    stop();
}
void SamplingWorker::configure(Settings settings, bool paused, bool reset, DeviceRefresh refresh) {
    {
        std::lock_guard lock(mutex_);
        // Preserve family resets even if several UI changes coalesce before collection.
        if (settings.gpu_id != settings_.gpu_id || settings.gpu_visible != settings_.gpu_visible) {
            ++gpu_generation_;
        }
        if (settings.network_id != settings_.network_id ||
            settings.network_visible != settings_.network_visible) {
            ++network_generation_;
        }
        if (settings.show_temperatures != settings_.show_temperatures) {
            ++temperature_generation_;
        }
        settings_ = std::move(settings);
        const bool pause_changed = paused_ != paused;
        paused_ = paused;
        if (reset || pause_changed) {
            ++reset_generation_;
        }
        if (refresh == DeviceRefresh::scan || pause_changed) {
            ++discovery_generation_;
        }
        ++generation_;
    }
    changed_.notify_all();
}
void SamplingWorker::stop() {
    if (thread_.joinable()) {
        thread_.request_stop();
        changed_.notify_all();
        thread_.join();
    }
}
bool SamplingWorker::current(std::uint64_t generation, const std::stop_token &token) {
    std::lock_guard lock(mutex_);
    return generation == generation_ && !paused_ && !token.stop_requested();
}
bool SamplingWorker::notify(WPARAM failure_id) const noexcept {
    // Healthy posts coalesce. A worker-ID hint can reach Settings during native modal loops.
    // The main message pump also watches the thread handle if Explorer fills its queue.
    return (test_io_ ? test_io_->post : &PostMessageW)(target_, message_, failure_id, 0) != FALSE;
}
void SamplingWorker::run(const std::stop_token &token) noexcept {
    const auto initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool failed{};
    try {
        Collector collector(known_devices_, cpu_samples_, temperature_cadence_,
                            test_io_ ? std::move(test_io_->discover) : Collector::Discover{});
        std::uint64_t applied{}, applied_reset{}, applied_gpu{}, applied_network{},
            applied_temperature{}, applied_discovery{};
        std::shared_ptr<const Catalog> catalog;
        auto next_discovery = Clock::time_point{};
        Settings settings;
        std::uint64_t generation{}, reset_generation{}, gpu_generation{}, network_generation{};
        std::uint64_t temperature_generation{}, discovery_generation{};
        bool copied_settings{}, collecting{};
        while (!token.stop_requested()) {
            {
                std::unique_lock lock(mutex_);
                if (paused_ && collecting) {
                    lock.unlock();
                    collector.suspend_temperatures();
                    collecting = false;
                    lock.lock();
                }
                changed_.wait(lock, token, [&] { return !paused_; });
                if (token.stop_requested()) {
                    break;
                }
                if (!copied_settings || generation != generation_) {
                    settings = settings_;
                    generation = generation_;
                    reset_generation = reset_generation_;
                    gpu_generation = gpu_generation_;
                    network_generation = network_generation_;
                    temperature_generation = temperature_generation_;
                    discovery_generation = discovery_generation_;
                    copied_settings = true;
                }
            }
            const auto begin = Clock::now();
            const bool scan = applied_discovery != discovery_generation || begin >= next_discovery;
            if (applied != generation || scan) {
                if (!current(generation, token)) {
                    continue;
                }
                collector.configure(settings, applied_reset != reset_generation,
                                    applied_gpu != gpu_generation,
                                    applied_network != network_generation,
                                    applied_temperature != temperature_generation,
                                    scan ? DeviceRefresh::scan : DeviceRefresh::keep);
                applied_gpu = gpu_generation;
                applied_network = network_generation;
                applied_reset = reset_generation;
                applied_temperature = temperature_generation;
                applied = generation;
                if (!current(generation, token)) {
                    continue;
                }
                if (scan) {
                    applied_discovery = discovery_generation;
                    next_discovery = begin + std::chrono::seconds(30);
                    if (!catalog || !same_catalog(*catalog, collector.catalog())) {
                        catalog = std::make_shared<const Catalog>(collector.catalog());
                    }
                }
            }
            if (!current(generation, token)) {
                continue;
            }
            collecting = true;
            const auto now = Clock::now();
            auto snapshot = test_io_ && test_io_->counters ? test_io_->counters(now)
                                                           : collector.sample_counters(now);
            if (!current(generation, token)) {
                continue;
            }
            if (test_io_ && test_io_->temperatures) {
                test_io_->temperatures(snapshot, Clock::now());
            } else {
                collector.sample_temperatures(snapshot);
            }
            // This check commits the sample to the generation active at this instant. Later
            // UI changes cannot relabel it, and can reject delivery without losing valid peaks.
            if (!current(generation, token)) {
                continue;
            }
            peaks_.observe(snapshot, settings);
            continuity_.observe(snapshot, settings);
            snapshot.generation = generation;
            destination_.publish(Delivery{std::move(snapshot), catalog, worker_id_},
                                 [&] { return notify(); });
            const auto finished = Clock::now();
            const auto period = std::chrono::milliseconds(settings.interval_ms);
            const auto deadline = begin + period > finished ? begin + period : finished + period;
            std::unique_lock lock(mutex_);
            changed_.wait_until(lock, token, deadline, [&] { return generation_ != generation; });
        }
    } catch (...) {
        failed = true;
    }
    if (SUCCEEDED(initialized)) {
        CoUninitialize();
    }
    if (failed && !token.stop_requested()) {
        notify(static_cast<WPARAM>(worker_id_));
    }
}
} // namespace loadbar
