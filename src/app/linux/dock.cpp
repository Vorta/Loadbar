// Linux only. The guard leaves an empty translation unit for the Windows clang-tidy target,
// which reads every .cpp file under src/ and tests/ with Windows flags.
#if defined(__linux__)
#include "app/linux/dock.hpp"

#include "model/placement.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <utility>

namespace loadbar::linux_os {
namespace {
bool fits_int(std::int64_t value) noexcept {
    return value >= std::numeric_limits<int>::min() && value <= std::numeric_limits<int>::max();
}
// True when the two rectangles have a common part of at least `size` pixels in each direction.
bool overlaps(Rect a, Rect b, std::int64_t size) noexcept {
    return static_cast<std::int64_t>(std::min(a.right, b.right)) - std::max(a.left, b.left) >=
               size &&
           static_cast<std::int64_t>(std::min(a.bottom, b.bottom)) - std::max(a.top, b.top) >= size;
}
std::int64_t thickness_of(Rect rectangle, Edge edge) noexcept {
    return horizontal(edge) ? static_cast<std::int64_t>(rectangle.bottom) - rectangle.top
                            : static_cast<std::int64_t>(rectangle.right) - rectangle.left;
}
// A bar of `thickness` at the side `edge` of the free area, along the whole side. The thickness
// is at most the thickness of the free area, so the sums fit in an int.
Rect at_side(Rect free, Edge edge, std::int64_t thickness) noexcept {
    const auto value = static_cast<int>(thickness);
    switch (edge) {
    case Edge::left:
        return {free.left, free.top, free.left + value, free.bottom};
    case Edge::top:
        return {free.left, free.top, free.right, free.top + value};
    case Edge::right:
        return {free.right - value, free.top, free.right, free.bottom};
    case Edge::bottom:
        return {free.left, free.bottom - value, free.right, free.bottom};
    default:
        return {};
    }
}
// The space that the strut `own` reserves in the current root window. A right or a bottom strut
// that is deeper than the root window gives an empty rectangle, which covers no monitor.
Rect own_region(const OwnStrut &own, ScreenSize root) noexcept {
    switch (own.edge) {
    case Edge::left:
        return {0, own.start, own.depth, own.end};
    case Edge::top:
        return {own.start, 0, own.end, own.depth};
    case Edge::right:
        return own.depth > root.width
                   ? Rect{}
                   : Rect{root.width - own.depth, own.start, root.width, own.end};
    case Edge::bottom:
        return own.depth > root.height
                   ? Rect{}
                   : Rect{own.start, root.height - own.depth, own.end, root.height};
    default:
        return {};
    }
}
bool valid_area(const AreaValues &area) noexcept {
    return std::ranges::all_of(area, [](long value) { return fits_int(value); });
}
// True when the side `side` of a work area is the inner side `strut` of a strut. A window manager
// can move the side to a whole logical pixel.
bool at_strut(std::int64_t side, std::int64_t strut, int scale) noexcept {
    return std::abs(side - strut) < scale;
}
// True when the work area `area` holds the strut `own`: the area is along the strut for at least
// one logical pixel, and it starts or ends at the inner side of the strut.
bool holds(const AreaValues &area, const OwnStrut &own, int scale, ScreenSize root) noexcept {
    const auto region = own_region(own, root);
    if (!valid_area(area) || !valid_rect(region)) {
        return false;
    }
    const std::int64_t left = area[0];
    const std::int64_t top = area[1];
    const std::int64_t right = left + area[2];
    const std::int64_t bottom = top + area[3];
    const auto start = std::max<std::int64_t>(horizontal(own.edge) ? left : top, own.start);
    const auto end = std::min<std::int64_t>(horizontal(own.edge) ? right : bottom, own.end);
    if (end - start < scale) {
        return false;
    }
    switch (own.edge) {
    case Edge::left:
        return at_strut(left, region.right, scale);
    case Edge::top:
        return at_strut(top, region.bottom, scale);
    case Edge::right:
        return at_strut(right, region.left, scale);
    default:
        return at_strut(bottom, region.top, scale);
    }
}
// The largest multiple of `scale` that is not larger than `value`, also for a negative value.
std::int64_t multiple_below(std::int64_t value, int scale) noexcept {
    const std::int64_t rest = value % scale;
    return value - (rest < 0 ? rest + scale : rest);
}
std::int64_t multiple_above(std::int64_t value, int scale) noexcept {
    return -multiple_below(-value, scale);
}
} // namespace

std::optional<Rect> device_rect(int x, int y, int width, int height, int scale) noexcept {
    if (scale < 1 || scale > kMaximumScale || width <= 0 || height <= 0) {
        return std::nullopt;
    }
    const std::int64_t left = static_cast<std::int64_t>(x) * scale;
    const std::int64_t top = static_cast<std::int64_t>(y) * scale;
    const std::int64_t right = (static_cast<std::int64_t>(x) + width) * scale;
    const std::int64_t bottom = (static_cast<std::int64_t>(y) + height) * scale;
    if (!fits_int(left) || !fits_int(top) || !fits_int(right) || !fits_int(bottom)) {
        return std::nullopt;
    }
    return Rect{static_cast<int>(left), static_cast<int>(top), static_cast<int>(right),
                static_cast<int>(bottom)};
}
Rect monitor_work_area(Rect monitor, std::span<const AreaValues> areas, int scale) noexcept {
    Rect result = monitor;
    for (const auto &area : areas) {
        if (!valid_area(area)) {
            continue;
        }
        const auto &[x, y, width, height] = area;
        const std::int64_t left = std::max<std::int64_t>(result.left, x);
        const std::int64_t top = std::max<std::int64_t>(result.top, y);
        const std::int64_t right =
            std::min<std::int64_t>(result.right, static_cast<std::int64_t>(x) + width);
        const std::int64_t bottom =
            std::min<std::int64_t>(result.bottom, static_cast<std::int64_t>(y) + height);
        if (right - left >= scale && bottom - top >= scale) {
            // Each side is between two sides of the earlier result.
            result = {static_cast<int>(left), static_cast<int>(top), static_cast<int>(right),
                      static_cast<int>(bottom)};
        }
    }
    return result;
}
void OwnStruts::add(const OwnStrut &strut) {
    if (!struts_.empty() && struts_.back() == strut) {
        return;
    }
    if (struts_.size() == kLimit) {
        struts_.erase(struts_.begin());
    }
    struts_.push_back(strut);
}
std::optional<OwnStrut> OwnStruts::counted(std::span<const AreaValues> areas, int scale,
                                           ScreenSize root) {
    const auto held = [&](const OwnStrut &own) {
        return std::ranges::any_of(
            areas, [&](const AreaValues &area) { return holds(area, own, scale, root); });
    };
    const auto oldest = std::ranges::find_if(struts_, held);
    if (oldest == struts_.end()) {
        return std::nullopt;
    }
    struts_.erase(struts_.begin(), oldest);
    // The first strut is there, so the search always finds one.
    return *std::ranges::find_last_if(struts_, held).begin();
}
std::optional<Rect> free_area(Rect monitor, Rect work_area, int scale, ScreenSize root,
                              const std::optional<OwnStrut> &own) {
    if (!valid_rect(monitor) || !valid_rect(work_area) || scale < 1 || scale > kMaximumScale ||
        (own && (own->inset < 0 || own->depth < 0 || own->edge == Edge::automatic))) {
        return std::nullopt;
    }
    std::int64_t left = std::max(monitor.left, work_area.left);
    std::int64_t top = std::max(monitor.top, work_area.top);
    std::int64_t right = std::min(monitor.right, work_area.right);
    std::int64_t bottom = std::min(monitor.bottom, work_area.bottom);
    // A strut on another monitor is not in the work area of this monitor. The sides of the monitors
    // are rounded, so a common part of less than one logical pixel does not count.
    if (const auto region = own ? own_region(*own, root) : Rect{};
        own && overlaps(region, monitor, scale)) {
        // An int times a scale of at most 10 fits in 64 bits.
        const auto inset = static_cast<std::int64_t>(own->inset) * scale;
        if (own->edge == Edge::left && at_strut(work_area.left, region.right, scale)) {
            left = monitor.left + inset;
        } else if (own->edge == Edge::top && at_strut(work_area.top, region.bottom, scale)) {
            top = monitor.top + inset;
        } else if (own->edge == Edge::right && at_strut(work_area.right, region.left, scale)) {
            right = monitor.right - inset;
        } else if (own->edge == Edge::bottom && at_strut(work_area.bottom, region.top, scale)) {
            bottom = monitor.bottom - inset;
        }
    }
    left = multiple_above(left, scale);
    top = multiple_above(top, scale);
    right = multiple_below(right, scale);
    bottom = multiple_below(bottom, scale);
    if (left >= right || top >= bottom) {
        return std::nullopt;
    }
    // The rounding goes inward and the area is not empty, so each value fits in an int.
    return Rect{static_cast<int>(left), static_cast<int>(top), static_cast<int>(right),
                static_cast<int>(bottom)};
}

Rect DockShell::query(Rect rectangle, Edge edge) {
    if (!valid_rect(free_)) {
        return {};
    }
    return at_side(
        free_, edge,
        std::clamp<std::int64_t>(thickness_of(rectangle, edge), 0, thickness_of(free_, edge)));
}

Rect DockShell::set(Rect rectangle, Edge edge) {
    const std::int64_t thickness = thickness_of(rectangle, edge);
    if (!valid_rect(free_) || thickness <= 0 || scale_ < 1) {
        return {};
    }
    const std::int64_t rounded = (thickness + scale_ - 1) / scale_ * scale_;
    return at_side(free_, edge, std::min(rounded, thickness_of(free_, edge)));
}

StrutValues strut_partial(Rect window, Edge edge, ScreenSize root) noexcept {
    StrutValues values{};
    switch (edge) {
    case Edge::left:
        values[0] = window.right;
        values[4] = window.top;
        values[5] = static_cast<long>(window.bottom) - 1;
        break;
    case Edge::right:
        values[1] = static_cast<long>(root.width) - window.left;
        values[6] = window.top;
        values[7] = static_cast<long>(window.bottom) - 1;
        break;
    case Edge::top:
        values[2] = window.bottom;
        values[8] = window.left;
        values[9] = static_cast<long>(window.right) - 1;
        break;
    case Edge::bottom:
        values[3] = static_cast<long>(root.height) - window.top;
        values[10] = window.left;
        values[11] = static_cast<long>(window.right) - 1;
        break;
    default:
        break;
    }
    return values;
}

Rect strut_region(Rect window, Edge edge, ScreenSize root) noexcept {
    switch (edge) {
    case Edge::left:
        return {0, window.top, window.right, window.bottom};
    case Edge::right:
        return {window.left, window.top, root.width, window.bottom};
    case Edge::top:
        return {window.left, 0, window.right, window.bottom};
    case Edge::bottom:
        return {window.left, window.top, window.right, root.height};
    default:
        return {};
    }
}

Result<DockPlacement> place_dock(const DockInput &input, Settings &settings,
                                 const std::vector<Processor> &processors, float text_scale,
                                 std::size_t disk_count) {
    if (input.monitor >= input.monitors.size() || input.scale < 1 || input.scale > kMaximumScale) {
        return std::unexpected(Error{L"Place the bar: no monitor, or a scale outside 1 to 10", 0});
    }
    const Rect bounds = input.monitors[input.monitor];
    if (!valid_rect(bounds) || bounds.left < 0 || bounds.top < 0 ||
        bounds.right > input.root.width || bounds.bottom > input.root.height) {
        return std::unexpected(
            Error{L"Place the bar: the monitor is not inside the X11 root window", 0});
    }
    const auto free = free_area(bounds, input.work_area, input.scale, input.root, input.own);
    if (!free) {
        return std::unexpected(
            Error{L"Place the bar: the work area of the monitor is empty or not valid", 0});
    }
    const auto dpi = static_cast<unsigned>(96 * input.scale);
    Settings placement = settings;
    if (placement.legacy_percent && !migrate_thickness(placement, bounds, dpi)) {
        return std::unexpected(
            Error{L"Place the bar: the percentage thickness of the settings is not valid", 0});
    }
    const Monitor monitor{.bounds = bounds, .dpi = dpi, .primary = true};
    DockShell shell(*free, input.scale);
    AppBar bar(shell);
    const auto window =
        place_readable_bar(bar, monitor, placement, processors, text_scale, disk_count);
    if (!window) {
        return std::unexpected(Error{
            L"Place the bar: the free area of the monitor has no space for a readable bar", 0});
    }
    settings = std::move(placement);
    DockPlacement result{*window, resolve_edge(settings.edge, bounds), std::nullopt, std::nullopt,
                         input.scale};
    const auto region = strut_region(result.window, result.edge, input.root);
    for (std::size_t index = 0; index < input.monitors.size(); ++index) {
        // A mirror of the monitor of the bar (the same bounds) shows the same picture.
        if (index != input.monitor && input.monitors[index] != bounds &&
            overlaps(region, input.monitors[index], 1)) {
            return result;
        }
    }
    result.strut = strut_partial(result.window, result.edge, input.root);
    // The monitor is inside the root window and the window is inside the monitor, so each depth
    // is between 0 and the size of the root window.
    switch (result.edge) {
    case Edge::left:
        result.own = OwnStrut{Edge::left, result.window.right,
                              (result.window.left - bounds.left) / input.scale, result.window.top,
                              result.window.bottom};
        break;
    case Edge::top:
        result.own = OwnStrut{Edge::top, result.window.bottom,
                              (result.window.top - bounds.top) / input.scale, result.window.left,
                              result.window.right};
        break;
    case Edge::right:
        result.own = OwnStrut{Edge::right, input.root.width - result.window.left,
                              (bounds.right - result.window.right) / input.scale, result.window.top,
                              result.window.bottom};
        break;
    default:
        result.own = OwnStrut{Edge::bottom, input.root.height - result.window.top,
                              (bounds.bottom - result.window.bottom) / input.scale,
                              result.window.left, result.window.right};
        break;
    }
    return result;
}
} // namespace loadbar::linux_os
#endif
