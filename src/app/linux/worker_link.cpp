// Linux only. The guard leaves an empty translation unit for the Windows clang-tidy target,
// which reads every .cpp file under src/ and tests/ with Windows flags.
#if defined(__linux__)
#include "app/linux/worker_link.hpp"

#include "telemetry/linux/discovery.hpp"

#include <algorithm>
#include <cmath>
#include <tuple>
#include <utility>

namespace loadbar::linux_os {
namespace {
constexpr const wchar_t *kWorkerStopped = L"Sampling worker stopped";
Metric &gauge(Snapshot &snapshot, Gauge kind) noexcept {
    return snapshot.gauges[static_cast<std::size_t>(kind)];
}
// The readings with no source in the Linux telemetry (see docs/metrics.md).
auto without_source(Snapshot &snapshot) noexcept {
    return std::tie(gauge(snapshot, Gauge::gpu_3d), gauge(snapshot, Gauge::gpu_decode),
                    gauge(snapshot, Gauge::gpu_memory), snapshot.gpu_memory_bytes,
                    snapshot.gpu_temperature, snapshot.ram_temperature);
}
// The inputs of the readable thickness, as on Windows.
bool placement_inputs_changed(const Snapshot &before, const Snapshot &after,
                              const Settings &settings) {
    return disk_widget_count(before.disks, settings) != disk_widget_count(after.disks, settings) ||
           !std::ranges::equal(
               before.processors, after.processors, [](const Processor &a, const Processor &b) {
                   return a.id == b.id && a.core == b.core && a.mapped == b.mapped &&
                          a.efficiency_class == b.efficiency_class && a.low_power == b.low_power;
               });
}
} // namespace

WorkerLink::Update WorkerLink::deliver(std::optional<Delivery> delivery, const Settings &settings) {
    if (!delivery || !accept_delivery(*delivery, worker_id_, generation_)) {
        return {};
    }
    const bool place = placement_inputs_changed(snapshot_, delivery->snapshot, settings);
    snapshot_ = std::move(delivery->snapshot);
    if (delivery->catalog) {
        catalog_ = std::move(delivery->catalog);
    }
    failed_ = false;
    ++revision_;
    return {true, place};
}
WorkerLink::Update WorkerLink::fail(std::optional<Delivery> delivery, const Settings &settings) {
    auto update = deliver(std::move(delivery), settings);
    failed_ = true;
    set_snapshot_status(snapshot_, Status::error, kWorkerStopped);
    ++revision_;
    update.changed = true;
    return update;
}
bool WorkerLink::set_suspended(bool suspended) {
    const bool before = activity_.paused();
    activity_.suspended = suspended;
    if (activity_.paused() == before) {
        return false;
    }
    ++generation_;
    if (!failed_) {
        const std::tuple<Metric, Metric, Metric, Metric, TemperatureReading, TemperatureReading>
            kept = without_source(snapshot_);
        set_snapshot_status(snapshot_, Status::warming_up, L"Priming after session change");
        without_source(snapshot_) = kept;
        ++revision_;
    }
    return true;
}
void WorkerLink::select_network(const std::wstring &preference) {
    const auto device = catalog_ ? select_device(catalog_->networks, preference) : std::nullopt;
    const std::wstring identity = device ? device->id : std::wstring{};
    if (identity == snapshot_.network_id) {
        return;
    }
    Metric rate{.unit = Unit::bytes_per_second};
    rate.identity = identity;
    if (failed_) {
        rate.status = Status::error;
        rate.detail = kWorkerStopped;
    } else if (device) {
        rate.status = Status::warming_up;
        rate.detail = L"Priming after network selection";
    } else {
        rate.detail = L"Select an available, unambiguous device in Settings";
    }
    snapshot_.network_id = identity;
    snapshot_.network_label = device ? device->label : L"Select network";
    gauge(snapshot_, Gauge::download) = rate;
    gauge(snapshot_, Gauge::upload) = std::move(rate);
    ++revision_;
}
void WorkerLink::next_worker() noexcept {
    ++worker_id_;
    ++generation_;
}
bool WorkerLink::expire(Clock::time_point now, const Settings &settings) {
    if (!expire_snapshot(snapshot_, now, settings.interval_ms, settings)) {
        return false;
    }
    ++revision_;
    return true;
}
std::optional<Clock::time_point> WorkerLink::next_refresh(Clock::time_point now,
                                                          const Settings &settings,
                                                          bool details) const noexcept {
    if (paused()) {
        return std::nullopt;
    }
    auto result = next_stale_deadline(snapshot_, settings.interval_ms, settings);
    if (details) {
        const auto age = next_retention_deadline(snapshot_, now, settings.interval_ms, settings);
        if (age && (!result || *age < *result)) {
            result = age;
        }
    }
    return result;
}
float text_scale(double resolution) noexcept {
    if (!std::isfinite(resolution) || resolution <= 0) {
        return 1;
    }
    return static_cast<float>(std::clamp(resolution / 96, 1.0, 2.25));
}
} // namespace loadbar::linux_os
#endif
