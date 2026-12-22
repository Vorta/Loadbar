// Linux only. The guard leaves an empty translation unit for the Windows clang-tidy target,
// which reads every .cpp file under src/ and tests/ with Windows flags.
#if defined(__linux__)
#include "app/linux/readings.hpp"

#include "model/presentation.hpp"
#include "model/temperature.hpp"

#include <algorithm>
#include <cstddef>
#include <format>
#include <string_view>

namespace loadbar::linux_os {
Readings readings(const Snapshot &snapshot, const Settings &settings, const Catalog *catalog,
                  Clock::time_point now) {
    Readings result;
    auto &keys = result.keys;
    auto &values = result.values;
    const auto rows = snapshot.processors.size() + kGaugeCount + 3 +
                      4 * std::max(std::size_t{1}, snapshot.disks.size());
    keys.reserve(rows);
    values.reserve(rows);
    const auto interval = settings.interval_ms;
    const auto add_temperature = [&](std::wstring_view label, const TemperatureReading &reading) {
        keys.emplace_back(label);
        values.push_back(settings.show_temperatures ? temperature_details(reading, now, interval)
                                                    : L"Disabled — sampling paused");
    };
    add_temperature(L"CPU temperature", snapshot.cpu_temperature);
    add_temperature(L"RAM temperature", snapshot.ram_temperature);
    if (settings.gpu_visible) {
        add_temperature(L"GPU temperature", snapshot.gpu_temperature);
    }
    for (const auto &cpu : snapshot.processors) {
        const auto metric = aged_metric(cpu.utilization, now, interval);
        keys.push_back(std::format(L"{} · G{} LP{}",
                                   cpu.mapped ? std::format(L"Core {}", cpu.core) : L"Unmapped",
                                   cpu.id.group, cpu.id.number));
        values.push_back(std::format(L"{} — {} {}", metric_text(metric), status_text(metric.status),
                                     metric.detail));
    }
    for (std::size_t index = 0; index < kGaugeCount; ++index) {
        const auto gauge = static_cast<Gauge>(index);
        if (!gauge_visible(gauge, settings)) {
            if (gauge == Gauge::gpu_3d || gauge == Gauge::download) {
                keys.emplace_back(gauge == Gauge::gpu_3d ? L"GPU" : L"Network");
                values.emplace_back(L"Hidden — sampling paused");
            }
            continue;
        }
        const auto metric = aged_metric(snapshot.gauges[index], now, interval);
        keys.emplace_back(gauge == Gauge::gpu_memory ? snapshot.gpu_memory_label
                                                     : gauge_name(gauge));
        const std::wstring_view label = gauge == Gauge::ram ? std::wstring_view(L"Physical memory")
                                        : index < 4 ? std::wstring_view(snapshot.gpu_label)
                                                    : std::wstring_view(snapshot.network_label);
        auto reading =
            gauge == Gauge::ram ? ram_summary(snapshot, now, interval) : metric_text(metric);
        if (gauge == Gauge::ram && metric.status != Status::valid) {
            reading += L"; " + retention_text(metric, now);
        }
        if (is_rate_gauge(gauge)) {
            reading += L"; " + peak_text(metric);
        }
        values.push_back(std::format(L"{} — {}; {}; {}", reading, status_text(metric.status), label,
                                     metric.detail));
    }
    // Not the brace initialization of Windows: with GCC 15.2, an allocation failure in it frees a
    // member two times (the allocation test found it).
    DiskReading missing_disk;
    missing_disk.label = L"Physical disk discovery";
    missing_disk.active = snapshot.disk_discovery;
    missing_disk.read = missing_disk.write = snapshot.disk_discovery;
    missing_disk.read.unit = missing_disk.write.unit = Unit::bytes_per_second;
    for (std::size_t i = 0; i < std::max(std::size_t{1}, snapshot.disks.size()); ++i) {
        const auto &disk = snapshot.disks.empty() ? missing_disk : snapshot.disks[i];
        if (!disk_visible(disk.id, settings)) {
            keys.push_back(disk.label);
            values.emplace_back(L"Hidden — sampling paused");
            continue;
        }
        for (const auto direction : {Gauge::disk_active, Gauge::disk_read, Gauge::disk_write}) {
            const auto &source = direction == Gauge::disk_active ? disk.active
                                 : direction == Gauge::disk_read ? disk.read
                                                                 : disk.write;
            const auto metric = aged_metric(source, now, interval);
            keys.push_back(disk.label + L" · " + gauge_name(direction));
            values.push_back(std::format(
                L"{} — {}; {}{}", metric_text(metric), status_text(metric.status), metric.detail,
                is_rate_gauge(direction) ? L"; " + peak_text(metric) : L""));
        }
        add_temperature(disk.label + L" · Temperature", disk.temperature);
    }
    if (catalog != nullptr && !catalog->detail.empty()) {
        keys.emplace_back(L"Device discovery");
        values.push_back(catalog->detail);
    }
    return result;
}
} // namespace loadbar::linux_os
#endif
