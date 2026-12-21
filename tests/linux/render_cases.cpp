// Linux only. The guard leaves an empty translation unit for the Windows clang-tidy target,
// which reads every .cpp file under src/ and tests/ with Windows flags.
#if defined(__linux__)
#include "render_cases.hpp"

#include "model/layout.hpp"
#include "model/session_peaks.hpp"
#include "platform/linux/settings_file.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <format>
#include <random>
#include <system_error>
#include <utility>

namespace loadbar::linux_test {
namespace {
constexpr auto kGib = 1073741824ULL;
Metric valid(double value, Unit unit = Unit::percent) {
    return Metric{value,         Status::valid,           unit,
                  render_time(), std::chrono::seconds(1), L"Invented value"};
}
// Calls `apply` for each metric that a bar can show.
template <class Apply> void each_metric(Snapshot &snapshot, Apply apply) {
    for (auto &processor : snapshot.processors) {
        apply(processor.utilization);
    }
    for (auto &gauge : snapshot.gauges) {
        apply(gauge);
    }
    for (auto &disk : snapshot.disks) {
        apply(disk.read);
        apply(disk.write);
        apply(disk.active);
        apply(disk.temperature.metric);
    }
    apply(snapshot.ram_used_bytes);
    apply(snapshot.cpu_temperature.metric);
}
// The first frame (tick 0) of the fixture of tests/readme_frames.cpp, which made the README
// pictures: 8 P and 16 E logical processors, RAM, a GPU, a network and two disks.
Snapshot readme_snapshot() {
    Snapshot snapshot;
    const auto now = render_time();
    snapshot.timestamp = now;
    constexpr std::array activity{12., 24., 44., 68., 88., 73., 42., 18.};
    std::mt19937 random(0x4C6F6164U);
    for (unsigned i = 0; i < 24; ++i) {
        snapshot.processors.push_back(
            {{0, i}, i, true, valid(static_cast<double>(random() % 101)), i < 8 ? 1U : 0U});
    }
    set_physical_memory(snapshot, 64 * kGib, 35 * kGib, now);
    snapshot.cpu_temperature.metric = valid(66, Unit::celsius);
    snapshot.cpu_temperature.sensor = L"Invented CPU package";
    snapshot.gpu_id = L"invented-gpu";
    snapshot.gpu_label = L"Example GPU (invented)";
    snapshot.gpu_memory_label = L"Dedicated GPU memory";
    snapshot.gauges[1] = valid(activity[2]);
    snapshot.gauges[2] = valid(activity[5] / 2);
    snapshot.gauges[3] = valid(50);
    snapshot.gpu_memory_capacity = 16 * kGib;
    snapshot.gpu_memory_bytes = valid(8.0 * kGib, Unit::bytes);
    snapshot.gpu_temperature.metric = valid(58, Unit::celsius);
    snapshot.gpu_temperature.sensor = L"Invented GPU sensor";
    snapshot.network_id = L"invented-network";
    snapshot.network_label = L"Example network (invented)";
    snapshot.gauges[4] = valid(activity[0] * 1024 * 1024, Unit::bytes_per_second);
    snapshot.gauges[5] = valid(activity[3] * 128 * 1024, Unit::bytes_per_second);
    snapshot.gauges[4].identity = snapshot.gauges[5].identity = snapshot.network_id;
    for (unsigned disk = 0; disk < 2; ++disk) {
        snapshot.disks.push_back({std::format(L"invented-disk-{}", disk),
                                  std::format(L"Example disk {}", disk + 1),
                                  valid(activity[disk] * 1024 * 1024, Unit::bytes_per_second),
                                  valid(activity[disk + 4] * 256 * 1024, Unit::bytes_per_second),
                                  valid(activity[disk + 2])});
        auto &reading = snapshot.disks.back();
        reading.read.identity = reading.write.identity = reading.active.identity = reading.id;
        reading.temperature.metric = valid(42 + disk * 5, Unit::celsius);
        reading.temperature.sensor = L"Invented drive composite";
    }
    return snapshot;
}
// The README snapshot as the Linux build shows it: no GPU data and `disks` disks.
Snapshot linux_snapshot(std::size_t disks) {
    auto snapshot = readme_snapshot();
    const Snapshot empty;
    for (const auto gauge : {Gauge::gpu_3d, Gauge::gpu_decode, Gauge::gpu_memory}) {
        snapshot.gauges[std::to_underlying(gauge)] = empty.gauges[std::to_underlying(gauge)];
    }
    snapshot.gpu_id.clear();
    snapshot.gpu_label = empty.gpu_label;
    snapshot.gpu_memory_label = empty.gpu_memory_label;
    snapshot.gpu_memory_bytes = empty.gpu_memory_bytes;
    snapshot.gpu_memory_capacity = 0;
    snapshot.gpu_temperature = empty.gpu_temperature;
    snapshot.disks.resize(disks);
    return snapshot;
}
// Every metric gets the same status, as at the start of a sample or after a failed one.
Snapshot with_status(Snapshot snapshot, Status status) {
    each_metric(snapshot, [status](Metric &metric) {
        metric.value = 0;
        metric.status = status;
        metric.detail = L"Invented state";
    });
    return snapshot;
}
} // namespace
Clock::time_point render_time() {
    return Clock::time_point{} + std::chrono::seconds(1000);
}
std::vector<RenderCase> render_cases() {
    Settings readme;
    readme.cpu_squares = true;
    readme.edge = Edge::top;
    readme.thickness = 60;
    auto linux_settings = linux_os::first_settings();
    linux_settings.edge = Edge::top;
    linux_settings.thickness = 60;
    // Each case is the first sample of a session: its rates are their own session peaks. A
    // second observation of the same time is an error, so each case has its own SessionPeaks.
    const auto peaked = [](Snapshot snapshot) {
        SessionPeaks peaks;
        peaks.observe(snapshot);
        return snapshot;
    };
    std::vector<RenderCase> cases;
    cases.push_back({"readme", peaked(readme_snapshot()), readme});
    readme.always_show_readout = false;
    cases.push_back({"readme-graphics", peaked(readme_snapshot()), readme});
    const auto valid_snapshot = peaked(linux_snapshot(1));
    cases.push_back({"valid", valid_snapshot, linux_settings});
    auto hover_settings = linux_settings;
    hover_settings.always_show_readout = false;
    cases.push_back({"hover", valid_snapshot, hover_settings, true});
    cases.push_back(
        {"warming-up", with_status(linux_snapshot(1), Status::warming_up), linux_settings});
    auto stale = valid_snapshot;
    // A valid value older than three sample intervals (at least 3 s) is stale.
    each_metric(stale, [](Metric &metric) {
        if (metric.status == Status::valid) {
            metric.timestamp -= std::chrono::seconds(10);
        }
    });
    cases.push_back({"stale", stale, linux_settings});
    cases.push_back(
        {"unavailable", with_status(linux_snapshot(1), Status::unavailable), linux_settings});
    cases.push_back({"error", with_status(linux_snapshot(1), Status::error), linux_settings});
    auto retained = valid_snapshot;
    // Each reading is missing from the last sample, and the bar keeps its last valid value.
    each_metric(retained, [](Metric &metric) {
        if (metric.status == Status::valid) {
            metric.retained = ObservedValue{metric.value, metric.timestamp, metric.session_peak};
            metric.value = 0;
            metric.status = Status::unavailable;
            metric.detail = L"Invented missing reading";
        }
    });
    cases.push_back({"retained", retained, linux_settings});
    auto hidden = linux_settings;
    hidden.network_visible = false;
    cases.push_back({"hidden-family", valid_snapshot, hidden});
    auto many = linux_snapshot(1);
    many.processors.clear();
    // Six performance cores with two threads each and ten efficient cores.
    for (unsigned i = 0; i < 22; ++i) {
        const bool performance = i < 12;
        many.processors.push_back({{0, i},
                                   performance ? i / 2 : i - 6,
                                   true,
                                   valid(static_cast<double>((i * 37 + 11) % 101)),
                                   performance ? 1U : 0U});
    }
    cases.push_back({"many-cpus", peaked(std::move(many)), linux_settings});
    cases.push_back({"two-disks", peaked(linux_snapshot(2)), linux_settings});
    return cases;
}
SurfaceSize surface_size(int width, int height, int scale) {
    return {width * scale,
            height * scale,
            {static_cast<float>(width), static_cast<float>(height), static_cast<float>(scale), 1}};
}
int case_thickness(const RenderCase &item, Edge edge, int length, int requested) {
    auto settings = item.settings;
    settings.edge = edge;
    // The minimum is at most kMaximumThicknessDips + 1, so it fits in an int.
    const auto minimum = minimum_thickness(
        static_cast<float>(length), static_cast<float>(kMaximumThicknessDips), edge,
        item.snapshot.processors, 1, settings, disk_widget_count(item.snapshot.disks, settings));
    return std::max(requested, static_cast<int>(std::ceil(minimum)));
}
std::optional<int> parse_whole(std::string_view text, int lowest, int highest) {
    int value{};
    const auto *end = text.data() + text.size();
    const auto [last, error] = std::from_chars(text.data(), end, value);
    if (error != std::errc{} || last != end || value < lowest || value > highest) {
        return std::nullopt;
    }
    return value;
}
bool cairo_can_make(const SurfaceSize &size) noexcept {
    return size.width <= kMaximumSurfacePixels && size.height <= kMaximumSurfacePixels;
}
} // namespace loadbar::linux_test
#endif
