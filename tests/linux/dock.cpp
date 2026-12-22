// Linux only. The guard leaves an empty translation unit for the Windows clang-tidy target,
// which reads every .cpp file under src/ and tests/ with Windows flags.
#if defined(__linux__)
#include "allocation_failure.hpp"
#include "fixture.hpp"

#include "app/linux/dock.hpp"

#include <array>
#include <climits>
#include <limits>
#include <optional>
#include <vector>

namespace {
using namespace loadbar;
using namespace loadbar::linux_os;
using loadbar::linux_test::Ending;
using loadbar::linux_test::require;
using loadbar::linux_test::sweep;

// A laptop screen of 1536 x 960 logical pixels at scale 2, as the strut test of the ticket.
constexpr ScreenSize kRoot{3072, 1920};
constexpr Rect kMonitor{0, 0, 3072, 1920};
// The GNOME top bar of 37 logical pixels at scale 2.
constexpr int kPanel = 74;

std::vector<Processor> processors(unsigned count) {
    std::vector<Processor> result(count);
    for (unsigned index = 0; index < count; ++index) {
        result[index].id = {0, index};
        result[index].core = index / 2;
        result[index].mapped = true;
    }
    return result;
}
Settings on(Edge edge) {
    Settings settings;
    settings.edge = edge;
    return settings;
}
// Two good placements that are the same. Error has no operator==.
bool same(const Result<DockPlacement> &a, const Result<DockPlacement> &b) {
    return a && b && *a == *b;
}
bool multiple(Rect rectangle, int scale) {
    return rectangle.left % scale == 0 && rectangle.top % scale == 0 &&
           rectangle.right % scale == 0 && rectangle.bottom % scale == 0;
}
// The strut of a bar along the whole side of `monitor`.
OwnStrut strut_on(Edge edge, int depth, int inset, Rect monitor = kMonitor) {
    return horizontal(edge) ? OwnStrut{edge, depth, inset, monitor.left, monitor.right}
                            : OwnStrut{edge, depth, inset, monitor.top, monitor.bottom};
}
// The work area that a window manager gives while the bar has its strut: the free area less the
// space of the strut.
Rect with_strut(Rect work_area, const DockPlacement &placement) {
    const auto region = strut_region(placement.window, placement.edge, kRoot);
    switch (placement.edge) {
    case Edge::left:
        work_area.left = std::max(work_area.left, region.right);
        break;
    case Edge::top:
        work_area.top = std::max(work_area.top, region.bottom);
        break;
    case Edge::right:
        work_area.right = std::min(work_area.right, region.left);
        break;
    default:
        work_area.bottom = std::min(work_area.bottom, region.top);
        break;
    }
    return work_area;
}
Result<DockPlacement> place(std::span<const Rect> monitors, std::size_t index, Rect work_area,
                            int scale, ScreenSize root, std::optional<OwnStrut> own,
                            Settings settings) {
    return place_dock(DockInput{monitors, index, work_area, scale, root, own}, settings,
                      processors(8), 1, 1);
}

void device_rect_tests() {
    require(device_rect(10, 20, 30, 40, 1) == Rect{10, 20, 40, 60} &&
                device_rect(10, 20, 30, 40, 2) == Rect{20, 40, 80, 120},
            "device_rect multiplies each value by the scale");
    require(device_rect(-1536, 0, 1536, 960, 2) == Rect{-3072, 0, 0, 1920},
            "device_rect accepts a monitor left of the origin");
    require(!device_rect(0, 0, 10, 10, 0) && !device_rect(0, 0, 10, 10, kMaximumScale + 1),
            "device_rect refuses a scale outside 1 to 10");
    require(!device_rect(0, 0, 0, 10, 1) && !device_rect(0, 0, 10, -1, 1),
            "device_rect refuses a size that is not positive");
    require(!device_rect(INT_MAX / 2, 0, 10, 10, 2) && !device_rect(1, 0, INT_MAX, 1, 1),
            "device_rect refuses a value that does not fit in an int");
}

void monitor_work_area_tests() {
    constexpr Rect right{1920, 0, 4480, 1440};
    require(monitor_work_area(right, {}, 1) == right,
            "With no work area, the work area is the monitor");
    // Mutter gives one area for each monitor.
    const std::array<AreaValues, 2> areas{AreaValues{0, 25, 1920, 1055},
                                          AreaValues{1920, 31, 2560, 1409}};
    require(monitor_work_area(right, areas, 2) == Rect{1920, 31, 4480, 1440} &&
                monitor_work_area(Rect{0, 0, 1920, 1080}, areas, 2) == Rect{0, 25, 1920, 1080},
            "Each monitor gets its area, with no rounding");
    require(monitor_work_area(right, std::array<AreaValues, 1>{AreaValues{0, 40, 4480, 1000}}, 1) ==
                Rect{1920, 40, 4480, 1040},
            "One area of all monitors is cut to the monitor");
    // Two monitors of 2560 pixels at scale 3: GDK gives the right one from 2559, so the area of
    // the left one reaches into it by one pixel.
    require(monitor_work_area(
                Rect{2559, 0, 5118, 1440},
                std::array{AreaValues{0, 0, 2560, 1000}, AreaValues{2560, 30, 2560, 1410}},
                3) == Rect{2560, 30, 5118, 1440},
            "The area of the monitor next to it does not cut the monitor");
    require(
        monitor_work_area(right,
                          std::array{AreaValues{1920, 0, 0, 1440}, AreaValues{1920, 0, 2560, -1},
                                     AreaValues{LONG_MAX, 0, LONG_MAX, 1440},
                                     AreaValues{LONG_MIN, 0, 2560, 1440}},
                          1) == right,
        "Areas with values that are not valid change nothing");
}

void free_area_tests() {
    require(free_area(kMonitor, kMonitor, 2, kRoot, std::nullopt) == kMonitor,
            "With no panel, the free area is the monitor");
    require(free_area(kMonitor, Rect{0, kPanel, 3072, 1920}, 2, kRoot, std::nullopt) ==
                Rect{0, kPanel, 3072, 1920},
            "A top panel makes the free area smaller");
    require(free_area(Rect{3072, 0, 6912, 2160}, Rect{0, 0, 6912, 2160}, 1, ScreenSize{6912, 2160},
                      std::nullopt) == Rect{3072, 0, 6912, 2160},
            "A work area of all monitors is cut to the monitor");
    // The bar has a strut on each edge in turn: the work area has its inner side there.
    const std::array<std::pair<OwnStrut, Rect>, 4> owns{{
        {strut_on(Edge::left, 96, 0), Rect{96, 0, 3072, 1920}},
        {strut_on(Edge::top, kPanel + 96, 37), Rect{0, kPanel + 96, 3072, 1920}},
        {strut_on(Edge::right, 96, 0), Rect{0, 0, 2976, 1920}},
        {strut_on(Edge::bottom, 96, 0), Rect{0, 0, 3072, 1824}},
    }};
    const std::array<Rect, 4> expected{Rect{0, 0, 3072, 1920}, Rect{0, kPanel, 3072, 1920},
                                       Rect{0, 0, 3072, 1920}, Rect{0, 0, 3072, 1920}};
    for (std::size_t index = 0; index < owns.size(); ++index) {
        const auto &[own, work] = owns[index];
        require(free_area(kMonitor, work, 2, kRoot, own) == expected[index],
                "The free area takes the inset of the own strut on its edge");
        auto other = work;
        switch (own.edge) {
        case Edge::left:
            other.left += 2;
            break;
        case Edge::top:
            other.top += 2;
            break;
        case Edge::right:
            other.right -= 2;
            break;
        default:
            other.bottom -= 2;
            break;
        }
        require(free_area(kMonitor, other, 2, kRoot, own) == other,
                "A side that is not the inner side of the own strut comes from another panel");
    }
    require(free_area(Rect{1000, 500, 2000, 1500}, Rect{1000, 560, 2000, 1500}, 1,
                      ScreenSize{2000, 1500},
                      strut_on(Edge::top, 560, 20, Rect{1000, 500, 2000, 1500})) ==
                Rect{1000, 520, 2000, 1500},
            "The inset counts from the side of a monitor that is not at the origin");
    // The root window changes from 1920 x 1080 to 1600 x 900, and the window manager still
    // counts the old strut of 40 pixels from the new right and bottom edges.
    constexpr ScreenSize smaller{1600, 900};
    constexpr Rect small_monitor{0, 0, 1600, 900};
    require(free_area(small_monitor, Rect{0, 0, 1560, 900}, 1, smaller,
                      strut_on(Edge::right, 40, 0, Rect{0, 0, 1920, 1080})) == small_monitor &&
                free_area(small_monitor, Rect{0, 0, 1600, 860}, 1, smaller,
                          strut_on(Edge::bottom, 40, 0, Rect{0, 0, 1920, 1080})) == small_monitor,
            "The strut of the right and the bottom edge counts from the new size of the root");
    // A bar of 41 pixels at scale 1 has a strut of 41. At scale 2, the window manager gives its
    // side as it is or moves it to a whole logical pixel.
    for (const int depth : {41, 42}) {
        require(free_area(kMonitor, Rect{0, depth, 3072, 1920}, 2, kRoot,
                          strut_on(Edge::top, 41, 0)) == kMonitor &&
                    free_area(kMonitor, Rect{depth, 0, 3072, 1920}, 2, kRoot,
                              strut_on(Edge::left, 41, 0)) == kMonitor &&
                    free_area(kMonitor, Rect{0, 0, 3072 - depth, 1920}, 2, kRoot,
                              strut_on(Edge::right, 41, 0)) == kMonitor &&
                    free_area(kMonitor, Rect{0, 0, 3072, 1920 - depth}, 2, kRoot,
                              strut_on(Edge::bottom, 41, 0)) == kMonitor,
                "The own strut is found when its side is less than one logical pixel away");
    }
    require(free_area(kMonitor, Rect{0, 43, 3072, 1920}, 2, kRoot, strut_on(Edge::top, 41, 0)) ==
                Rect{0, 44, 3072, 1920},
            "A panel one logical pixel deeper than the strut is another panel");
    // Each side moves inward to a multiple of the scale, also left of the origin.
    require(free_area(kMonitor, Rect{25, 25, 3047, 1895}, 2, kRoot, std::nullopt) ==
                    Rect{26, 26, 3046, 1894} &&
                free_area(Rect{-3072, 0, 0, 1920}, Rect{-3047, 25, -25, 1895}, 3, kRoot,
                          std::nullopt) == Rect{-3045, 27, -27, 1893},
            "The free area covers no pixel of a panel of 25 pixels");
    require(!free_area(kMonitor, Rect{25, 0, 26, 1920}, 2, kRoot, std::nullopt),
            "A work area with no whole logical pixel gives no free area");
    // The strut covers the left of two monitors, and the right one has a panel of the same depth.
    constexpr Rect right_monitor{1920, 0, 3840, 1080};
    require(free_area(right_monitor, Rect{1920, 40, 3840, 1080}, 1, ScreenSize{3840, 1080},
                      strut_on(Edge::top, 40, 0, Rect{0, 0, 1920, 1080})) ==
                Rect{1920, 40, 3840, 1080},
            "The strut on another monitor is not the panel of this monitor");
    // The strut of the scale 1 ends at 2560. At scale 3, GDK gives the right monitor from 2559.
    require(free_area(Rect{2559, 0, 5118, 1440}, Rect{2560, 42, 5118, 1440}, 3,
                      ScreenSize{5120, 1440}, strut_on(Edge::top, 42, 0, Rect{0, 0, 2560, 1440})) ==
                Rect{2562, 42, 5118, 1440},
            "A strut that covers less than one logical pixel of the monitor is on another monitor");
    // A strut deeper than the root window has a negative side, here less than one logical pixel
    // from the right side of a monitor left of the origin.
    require(free_area(Rect{-3072, 0, 0, 1920}, Rect{-3072, 0, 0, 1920}, 2, kRoot,
                      strut_on(Edge::right, 3073, 10)) == Rect{-3072, 0, 0, 1920},
            "A strut deeper than the root is not the own strut");
    require(!free_area(kMonitor, kMonitor, 0, kRoot, std::nullopt) &&
                !free_area(kMonitor, kMonitor, kMaximumScale + 1, kRoot, std::nullopt),
            "free_area refuses a scale outside 1 to 10");
    require(!free_area(Rect{}, kMonitor, 1, kRoot, std::nullopt) &&
                !free_area(kMonitor, Rect{10, 10, 10, 20}, 1, kRoot, std::nullopt),
            "free_area refuses a rectangle that is not valid");
    require(!free_area(kMonitor, Rect{3072, 0, 4000, 1920}, 1, kRoot, std::nullopt),
            "A work area outside the monitor gives no free area");
    require(!free_area(kMonitor, kMonitor, 1, kRoot, strut_on(Edge::top, 0, -1)) &&
                !free_area(kMonitor, kMonitor, 1, kRoot, strut_on(Edge::top, -1, 0)) &&
                !free_area(kMonitor, kMonitor, 1, kRoot, strut_on(Edge::automatic, 0, 0)),
            "free_area refuses an own strut that is not valid");
    require(
        !free_area(kMonitor, Rect{0, 100, 3072, 1920}, 1, kRoot, strut_on(Edge::top, 100, 5000)),
        "An inset deeper than the monitor gives no free area");
}

void shell_tests() {
    DockShell shell(Rect{100, 40, 1100, 540}, 2);
    require(shell.add(), "DockShell::add always succeeds");
    require(shell.query(Rect{0, 0, 3072, 64}, Edge::top) == Rect{100, 40, 1100, 104} &&
                shell.query(Rect{0, 0, 64, 1920}, Edge::left) == Rect{100, 40, 164, 540} &&
                shell.query(Rect{3008, 0, 3072, 1920}, Edge::right) == Rect{1036, 40, 1100, 540} &&
                shell.query(Rect{0, 1856, 3072, 1920}, Edge::bottom) == Rect{100, 476, 1100, 540},
            "QUERYPOS moves the bar into the free area and keeps its thickness");
    require(shell.query(Rect{0, 0, 3072, 900}, Edge::top) == Rect{100, 40, 1100, 540},
            "QUERYPOS cuts a thickness larger than the free area");
    require(shell.set(Rect{100, 40, 1100, 81}, Edge::top) == Rect{100, 40, 1100, 82} &&
                shell.set(Rect{100, 40, 141, 540}, Edge::left) == Rect{100, 40, 142, 540} &&
                shell.set(Rect{1059, 40, 1100, 540}, Edge::right) == Rect{1058, 40, 1100, 540} &&
                shell.set(Rect{100, 499, 1100, 540}, Edge::bottom) == Rect{100, 498, 1100, 540},
            "SETPOS rounds the thickness up to a multiple of the scale");
    require(shell.set(Rect{100, 40, 1100, 82}, Edge::top) == Rect{100, 40, 1100, 82},
            "SETPOS keeps a thickness that is a multiple of the scale");
    require(shell.set(Rect{100, 40, 1100, 40}, Edge::top) == Rect{} &&
                shell.set(Rect{100, 40, 1100, 82}, Edge::automatic) == Rect{},
            "SETPOS refuses no thickness and no edge");
    require(shell.set(Rect{100, 40, 1100, 541}, Edge::top) == Rect{100, 40, 1100, 540} &&
                shell.set(Rect{INT_MIN, 0, INT_MAX, 10}, Edge::right) == Rect{100, 40, 1100, 540},
            "SETPOS cuts a thickness larger than the free area");
    DockShell empty(Rect{}, 1);
    require(empty.query(Rect{0, 0, 10, 10}, Edge::top) == Rect{},
            "QUERYPOS of an empty free area gives no rectangle");
}

void strut_tests() {
    require(strut_partial(Rect{0, 0, 96, 1920}, Edge::left, kRoot) ==
                StrutValues{96, 0, 0, 0, 0, 1919, 0, 0, 0, 0, 0, 0},
            "A left bar reserves its width");
    require(strut_partial(Rect{2976, 0, 3072, 1920}, Edge::right, kRoot) ==
                StrutValues{0, 96, 0, 0, 0, 0, 0, 1919, 0, 0, 0, 0},
            "A right bar reserves its width from the right side of the root");
    require(strut_partial(Rect{0, kPanel, 3072, kPanel + 96}, Edge::top, kRoot) ==
                StrutValues{0, 0, kPanel + 96, 0, 0, 0, 0, 0, 0, 3071, 0, 0},
            "A top bar under a panel reserves the panel and the bar");
    require(strut_partial(Rect{0, 1824, 3072, 1920}, Edge::bottom, kRoot) ==
                StrutValues{0, 0, 0, 96, 0, 0, 0, 0, 0, 0, 0, 3071},
            "A bottom bar reserves its height");
    require(strut_partial(Rect{900, 100, 1000, 500}, Edge::right, ScreenSize{3000, 2000})[1] ==
                    2100 &&
                strut_partial(Rect{100, 400, 900, 500}, Edge::bottom, ScreenSize{3000, 2000})[3] ==
                    1600,
            "A strut counts from the edge of the root, also when the bar is not at that edge");
    // A monitor that is not at the origin: 2560 x 1440 to the right of a 1920 x 1080 monitor.
    constexpr ScreenSize root{4480, 1440};
    require(strut_partial(Rect{1920, 1360, 4480, 1440}, Edge::bottom, root) ==
                StrutValues{0, 0, 0, 80, 0, 0, 0, 0, 0, 0, 1920, 4479},
            "The start and the end of a strut are root coordinates");
    require(
        strut_region(Rect{1920, 1360, 4480, 1440}, Edge::bottom, root) ==
                Rect{1920, 1360, 4480, 1440} &&
            strut_region(Rect{1920, 0, 2000, 1440}, Edge::left, root) == Rect{0, 0, 2000, 1440} &&
            strut_region(Rect{1920, 0, 4480, 80}, Edge::top, root) == Rect{1920, 0, 4480, 80} &&
            strut_region(Rect{4400, 0, 4480, 1440}, Edge::right, root) == Rect{4400, 0, 4480, 1440},
        "strut_region gives the space between the edge of the root and the bar");
    require(strut_partial(Rect{0, 0, 1, 1}, Edge::automatic, root) == StrutValues{} &&
                strut_region(Rect{0, 0, 1, 1}, Edge::automatic, root) == Rect{},
            "No edge gives no strut");
}

void placement_tests() {
    const std::array<Rect, 1> laptop{kMonitor};
    for (const int scale : {1, 2}) {
        const Rect monitor{0, 0, 1536 * scale, 960 * scale};
        const std::array<Rect, 1> monitors{monitor};
        const ScreenSize root{monitor.right, monitor.bottom};
        for (const auto edge : {Edge::left, Edge::top, Edge::right, Edge::bottom}) {
            const auto first = place(monitors, 0, monitor, scale, root, std::nullopt, on(edge));
            require(first.has_value() && first->edge == edge && first->strut && first->own,
                    "The bar gets each edge of a free monitor, with a strut");
            require(multiple(first->window, scale),
                    "Each side of the window is a whole logical pixel");
            const auto thickness = horizontal(edge) ? first->window.bottom - first->window.top
                                                    : first->window.right - first->window.left;
            require(thickness >= 40 * scale, "The bar has at least the minimum thickness");
            require(first->strut == strut_partial(first->window, edge, root) &&
                        first->own->edge == edge && first->own->inset == 0,
                    "The strut and its record fit the window");
            // The window manager counts the strut: the next placement must not move the bar.
            const auto again =
                place(monitors, 0, with_strut(monitor, *first), scale, root, first->own, on(edge));
            require(same(again, first), "A second placement with the own strut gives the same bar");
        }
    }
    // The GNOME top bar: the bar goes under it, and the strut holds both.
    const Rect panel_area{0, kPanel, 3072, 1920};
    const auto top = place(laptop, 0, panel_area, 2, kRoot, std::nullopt, on(Edge::top));
    require(top && top->window.top == kPanel && top->strut &&
                (*top->strut)[2] == top->window.bottom &&
                top->own == OwnStrut{Edge::top, top->window.bottom, kPanel / 2, 0, 3072},
            "A top bar goes under the top panel, and its strut holds the panel and the bar");
    const auto top_again =
        place(laptop, 0, with_strut(panel_area, *top), 2, kRoot, top->own, on(Edge::top));
    require(same(top_again, top), "The own strut under a panel does not move the bar");
    const auto right = place(laptop, 0, panel_area, 2, kRoot, std::nullopt, on(Edge::right));
    require(right && right->window.top == kPanel && right->window.bottom == 1920 &&
                right->window.right == 3072,
            "A side bar starts under the top panel");
    // The edge moves from top to right: the old strut of the top edge is no panel.
    const auto moved =
        place(laptop, 0, with_strut(panel_area, *top), 2, kRoot, top->own, on(Edge::right));
    require(same(moved, right), "The old strut of another edge does not shorten the bar");
    const auto automatic = place(laptop, 0, kMonitor, 2, kRoot, std::nullopt, Settings{});
    require(automatic && automatic->edge == Edge::right,
            "The automatic edge of a landscape monitor is the right edge");

    // Two monitors: 1920 x 1080 at the origin and 2560 x 1440 on its right.
    const std::array<Rect, 2> pair{Rect{0, 0, 1920, 1080}, Rect{1920, 0, 4480, 1440}};
    constexpr ScreenSize pair_root{4480, 1440};
    const auto outer = place(pair, 1, pair[1], 1, pair_root, std::nullopt, on(Edge::right));
    require(outer && outer->window.right == 4480 && outer->strut &&
                (*outer->strut)[1] == 4480 - outer->window.left,
            "A bar on an outer edge of a second monitor gets a strut");
    const auto inner = place(pair, 1, pair[1], 1, pair_root, std::nullopt, on(Edge::left));
    require(inner && inner->window.left == 1920 && !inner->strut && !inner->own,
            "A bar on an edge between two monitors gets no strut");
    const std::array<Rect, 2> mirror{kMonitor, kMonitor};
    const auto mirrored = place(mirror, 1, kMonitor, 2, kRoot, std::nullopt, on(Edge::left));
    require(mirrored && mirrored->strut, "A mirror of the monitor does not remove the strut");
    // Two monitors, one over the other: a strut of the bottom edge of the upper monitor reaches
    // the bottom of the root, so it also covers the lower monitor.
    const std::array<Rect, 2> stack{Rect{0, 0, 1920, 1080}, Rect{0, 1080, 1920, 2160}};
    const auto lower =
        place(stack, 0, stack[0], 1, ScreenSize{1920, 2160}, std::nullopt, on(Edge::bottom));
    require(lower && lower->window.bottom == 1080 && !lower->strut,
            "A strut that also covers another monitor is not set");

    Settings percent = on(Edge::top);
    percent.legacy_percent = 5;
    const auto saved = percent;
    const auto place_percent = [&](Rect work_area) {
        return place_dock(DockInput{laptop, 0, work_area, 2, kRoot, std::nullopt}, percent,
                          processors(8), 1, 1);
    };
    require(!place_percent(Rect{0, 0, 3072, 30}) && percent == saved,
            "A failed placement keeps the legacy percentage");
    auto dips = saved;
    dips.legacy_percent.reset();
    dips.thickness = 48;
    const auto converted = place_percent(kMonitor);
    require(converted && converted->window.bottom == 96 && percent == dips,
            "A good placement converts the legacy percentage to DIPs (5 % of 960 is 48)");
    require(same(place_percent(kMonitor), converted) && percent == dips,
            "The converted settings give the same placement");

    // Scale 1 with text scale 2 and scale 2 with text scale 1 give the same window, but GTK gets
    // other logical values.
    auto top_edge = on(Edge::top);
    const auto text_scaled = place_dock(DockInput{laptop, 0, kMonitor, 1, kRoot, std::nullopt},
                                        top_edge, processors(8), 2, 1);
    const auto window_scaled = place(laptop, 0, kMonitor, 2, kRoot, std::nullopt, top_edge);
    require(text_scaled && window_scaled && text_scaled->window == window_scaled->window &&
                text_scaled->strut == window_scaled->strut && text_scaled->scale == 1 &&
                window_scaled->scale == 2 && !same(text_scaled, window_scaled),
            "A placement holds its scale, so a change of the scale alone is a new placement");
}

// The primary monitor changes between two monitors of the same size. The strut of the bar covers
// only the old monitor, and the new monitor has a panel as deep as that strut.
void monitor_change_tests() {
    for (const auto edge : {Edge::left, Edge::top, Edge::right, Edge::bottom}) {
        // Side by side for a top or a bottom bar, else one above the other: each monitor then has
        // the edge of the bar at the edge of the root window.
        const Rect old_monitor{0, 0, 1920, 1080};
        const Rect new_monitor =
            horizontal(edge) ? Rect{1920, 0, 3840, 1080} : Rect{0, 1080, 1920, 2160};
        const std::array<Rect, 2> monitors{old_monitor, new_monitor};
        const ScreenSize root{new_monitor.right, new_monitor.bottom};
        const auto old = place(monitors, 0, old_monitor, 1, root, std::nullopt, on(edge));
        require(old && old->own, "The bar on the old monitor has a strut");
        if (!old || !old->own) {
            continue;
        }
        Rect work_area = new_monitor;
        switch (edge) {
        case Edge::left:
            work_area.left += old->own->depth;
            break;
        case Edge::top:
            work_area.top += old->own->depth;
            break;
        case Edge::right:
            work_area.right -= old->own->depth;
            break;
        default:
            work_area.bottom -= old->own->depth;
            break;
        }
        const auto first = place(monitors, 1, work_area, 1, root, std::nullopt, on(edge));
        const auto moved = place(monitors, 1, work_area, 1, root, old->own, on(edge));
        require(moved && moved->window.left >= work_area.left &&
                    moved->window.top >= work_area.top && moved->window.right <= work_area.right &&
                    moved->window.bottom <= work_area.bottom,
                "On the new monitor, the bar does not cover the panel");
        require(same(moved, first), "The strut on the old monitor does not change the placement");
    }
}

// GDK gives each value of a monitor in logical pixels: the value divided by the scale and rounded
// down. The application multiplies each value by the scale (device_rect).
Rect gdk_rounded(Rect device, int scale) {
    const auto result =
        device_rect(device.left / scale, device.top / scale, (device.right - device.left) / scale,
                    (device.bottom - device.top) / scale, scale);
    require(result.has_value(), "The rectangle of the test is valid");
    return result.value_or(Rect{});
}
// The work area of `monitor` as the window manager gives it: it removes a panel of `panel` device
// pixels on `edge` and the strut, which counts from the edge of the root window. Each side takes
// the deeper of the two.
Rect wm_work_area(Rect monitor, Edge edge, int panel, const std::optional<StrutValues> &strut,
                  ScreenSize root) {
    Rect area = monitor;
    switch (edge) {
    case Edge::left:
        area.left += panel;
        break;
    case Edge::top:
        area.top += panel;
        break;
    case Edge::right:
        area.right -= panel;
        break;
    default:
        area.bottom -= panel;
        break;
    }
    if (strut) {
        area.left = static_cast<int>(std::max<long>(area.left, (*strut)[0]));
        area.right = static_cast<int>(std::min<long>(area.right, root.width - (*strut)[1]));
        area.top = static_cast<int>(std::max<long>(area.top, (*strut)[2]));
        area.bottom = static_cast<int>(std::min<long>(area.bottom, root.height - (*strut)[3]));
    }
    return area;
}
struct Layout {
    std::vector<Rect> monitors;
    std::size_t index{};
    ScreenSize root;
};
// The monitor of the bar has the size `width` x `height`:
//   0: one monitor at the origin.
//   1: below and to the right of a small monitor at the origin (not at the origin).
//   2: at the origin, with a small monitor below and to the right of it (the right and the bottom
//      side of the root are not sides of the monitor of the bar).
// No strut of the bar covers the small monitor. All values are multiples of 6, so GDK rounds no
// side of a monitor at scale 1, 2 or 3.
Layout layout(int kind, int width, int height) {
    if (kind == 0) {
        return {{Rect{0, 0, width, height}}, 0, ScreenSize{width, height}};
    }
    if (kind == 1) {
        return {{Rect{0, 0, 960, 600}, Rect{960, 600, 960 + width, 600 + height}},
                1,
                ScreenSize{960 + width, 600 + height}};
    }
    return {{Rect{0, 0, width, height}, Rect{width, height, width + 960, height + 600}},
            0,
            ScreenSize{width + 960, height + 600}};
}
Result<DockPlacement> place_in(const Layout &screen, int scale, Rect work_area,
                               std::optional<OwnStrut> own, Settings settings) {
    std::vector<Rect> monitors;
    for (const auto &monitor : screen.monitors) {
        monitors.push_back(gdk_rounded(monitor, scale));
    }
    const std::array<AreaValues, 1> areas{AreaValues{work_area.left, work_area.top,
                                                     work_area.right - work_area.left,
                                                     work_area.bottom - work_area.top}};
    return place_dock(DockInput{monitors, screen.index,
                                monitor_work_area(monitors[screen.index], areas, scale), scale,
                                screen.root, own},
                      settings, processors(8), 1, 1);
}

// A panel of 25 device pixels, which is not a whole number of logical pixels at scale 2 and 3.
void device_panel_tests() {
    for (const auto edge : {Edge::left, Edge::top, Edge::right, Edge::bottom}) {
        for (const auto panel_edge : {Edge::left, Edge::top, Edge::right, Edge::bottom}) {
            for (const int scale : {2, 3}) {
                for (const int kind : {0, 1, 2}) {
                    const auto screen = layout(kind, 3840, 2160);
                    const auto &monitor = screen.monitors[screen.index];
                    const Rect free =
                        wm_work_area(monitor, panel_edge, 25, std::nullopt, screen.root);
                    const auto first = place_in(screen, scale, free, std::nullopt, on(edge));
                    require(first && first->strut && multiple(first->window, scale) &&
                                first->window.left >= free.left && first->window.top >= free.top &&
                                first->window.right <= free.right &&
                                first->window.bottom <= free.bottom,
                            "The bar covers no pixel of the panel and has whole logical pixels");
                    if (!first || !first->strut) {
                        continue;
                    }
                    const auto second =
                        place_in(screen, scale,
                                 wm_work_area(monitor, panel_edge, 25, first->strut, screen.root),
                                 first->own, on(edge));
                    require(same(second, first), "The own strut next to the panel does not move "
                                                 "the bar");
                }
            }
        }
    }
}

// The bar has a strut, then the scale or the size of the root window changes. The window
// manager still counts the old strut in the work area until the bar sets its new strut. The
// placement then must give the same window and strut as a first placement in the new state.
void replacement_tests() {
    struct Panel {
        bool on_edge{};
        int logical{};
    };
    // No panel, a panel of 37 logical pixels on the edge of the bar, and the GNOME top bar.
    const std::array<Panel, 3> panels{{{false, 0}, {true, 37}, {false, 37}}};
    const std::array<std::pair<int, int>, 4> scales{{{1, 2}, {2, 1}, {1, 3}, {2, 3}}};
    const std::array<std::pair<int, int>, 3> sizes{{{1920, 1080}, {1536, 864}, {2304, 1296}}};
    std::size_t cases = 0;
    std::size_t found = 0;
    for (const auto edge : {Edge::left, Edge::top, Edge::right, Edge::bottom}) {
        for (const auto &[before, after] : scales) {
            for (const int kind : {0, 1, 2}) {
                for (const auto &[width, height] : sizes) {
                    // 40 and 41 DIPs: 41 is an odd number of device pixels at scale 1.
                    for (const double thickness : {40.0, 41.0}) {
                        for (const auto &panel : panels) {
                            const Edge panel_edge = panel.on_edge ? edge : Edge::top;
                            Settings settings = on(edge);
                            settings.thickness = thickness;
                            const auto old_screen = layout(kind, 1920, 1080);
                            const auto new_screen = layout(kind, width, height);
                            const auto &old_monitor = old_screen.monitors[old_screen.index];
                            const auto &new_monitor = new_screen.monitors[new_screen.index];
                            const auto old = place_in(old_screen, before,
                                                      wm_work_area(old_monitor, panel_edge,
                                                                   panel.logical * before,
                                                                   std::nullopt, old_screen.root),
                                                      std::nullopt, settings);
                            require(old && old->strut && old->own,
                                    "The bar of the earlier state has a strut");
                            if (!old || !old->strut) {
                                continue;
                            }
                            const auto first = place_in(new_screen, after,
                                                        wm_work_area(new_monitor, panel_edge,
                                                                     panel.logical * after,
                                                                     std::nullopt, new_screen.root),
                                                        std::nullopt, settings);
                            const auto old_work =
                                wm_work_area(new_monitor, panel_edge, panel.logical * after,
                                             old->strut, new_screen.root);
                            const auto second =
                                place_in(new_screen, after, old_work, old->own, settings);
                            ++cases;
                            // A monitor of 1536 x 864 at scale 3 has no space for a readable
                            // side bar under the top bar: then both placements fail.
                            require(first.has_value() == second.has_value() &&
                                        (!first || (first->window == second->window &&
                                                    first->strut == second->strut &&
                                                    first->own == second->own)),
                                    "With the old strut in the work area, the bar goes where a "
                                    "first placement in the new state puts it");
                            if (!second || !second->strut) {
                                continue;
                            }
                            // The window manager then counts the new strut.
                            const auto third = place_in(
                                new_screen, after,
                                wm_work_area(new_monitor, panel_edge, panel.logical * after,
                                             second->strut, new_screen.root),
                                second->own, settings);
                            require(same(third, second),
                                    "A placement with the new strut does not move the bar");
                            // The old strut is deeper than the side that the panel gives.
                            const auto panel_only =
                                wm_work_area(new_monitor, panel_edge, panel.logical * after,
                                             std::nullopt, new_screen.root);
                            if (old_work != panel_only) {
                                ++found;
                            }
                        }
                    }
                }
            }
        }
    }
    require(cases == 4 * 4 * 3 * 3 * 2 * 3, "Each case of the replacement test ran");
    require(found > cases / 2, "In most cases the old strut is in the work area");
}

// The menu gives the bar another edge. The window manager still counts the strut of the old edge
// in the work area until the bar sets its new strut. The placement on the new edge then must
// give the window and the strut of a first placement on that edge.
void edge_change_tests() {
    constexpr std::array<Edge, 5> edges{Edge::automatic, Edge::left, Edge::top, Edge::right,
                                        Edge::bottom};
    std::size_t cases = 0;
    for (const auto old_edge : edges) {
        for (const auto new_edge : edges) {
            if (new_edge == old_edge) {
                continue;
            }
            for (const int scale : {1, 2, 3}) {
                for (const int kind : {0, 1, 2}) {
                    // 40 and 41 DIPs: 41 is an odd number of device pixels at scale 1.
                    for (const double thickness : {40.0, 41.0}) {
                        // No panel, a panel of 37 logical pixels on the old or the new edge, and
                        // the GNOME top bar. The automatic edge of a landscape monitor is right.
                        const auto actual = [](Edge edge) {
                            return edge == Edge::automatic ? Edge::right : edge;
                        };
                        const std::array<std::pair<Edge, int>, 4> panels{{{Edge::top, 0},
                                                                          {actual(old_edge), 37},
                                                                          {actual(new_edge), 37},
                                                                          {Edge::top, 37}}};
                        for (const auto &[panel_edge, panel] : panels) {
                            Settings before = on(old_edge);
                            before.thickness = thickness;
                            Settings after = before;
                            after.edge = new_edge;
                            const auto screen = layout(kind, 1920, 1080);
                            const auto &monitor = screen.monitors[screen.index];
                            const auto free = wm_work_area(monitor, panel_edge, panel * scale,
                                                           std::nullopt, screen.root);
                            const auto old = place_in(screen, scale, free, std::nullopt, before);
                            require(old && old->strut && old->own,
                                    "The bar on the old edge has a strut");
                            if (!old || !old->strut) {
                                continue;
                            }
                            const auto first = place_in(screen, scale, free, std::nullopt, after);
                            const auto second =
                                place_in(screen, scale,
                                         wm_work_area(monitor, panel_edge, panel * scale,
                                                      old->strut, screen.root),
                                         old->own, after);
                            ++cases;
                            require(first && second && first->window == second->window &&
                                        first->strut == second->strut &&
                                        first->own == second->own &&
                                        second->edge == actual(new_edge),
                                    "With the strut of the old edge in the work area, the bar "
                                    "goes where a first placement on the new edge puts it");
                            if (!second || !second->strut) {
                                continue;
                            }
                            const auto third =
                                place_in(screen, scale,
                                         wm_work_area(monitor, panel_edge, panel * scale,
                                                      second->strut, screen.root),
                                         second->own, after);
                            require(same(third, second),
                                    "A placement with the strut of the new edge does not move "
                                    "the bar");
                        }
                    }
                }
            }
        }
    }
    require(cases == 5 * 4 * 3 * 3 * 2 * 4, "Each case of the edge change test ran");
}

// The work area of `monitor` as Mutter gives it: a panel of `panel` pixels at the top, and the
// strut of the placement `shown` when it covers the monitor.
AreaValues mutter_area(Rect monitor, int panel, const DockPlacement *shown, ScreenSize root) {
    Rect area = monitor;
    area.top += panel;
    if (shown != nullptr && shown->strut) {
        const auto strut = strut_region(shown->window, shown->edge, root);
        if (strut.left < monitor.right && strut.right > monitor.left &&
            strut.top < monitor.bottom && strut.bottom > monitor.top) {
            switch (shown->edge) {
            case Edge::left:
                area.left = std::max(area.left, strut.right);
                break;
            case Edge::top:
                area.top = std::max(area.top, strut.bottom);
                break;
            case Edge::right:
                area.right = std::min(area.right, strut.left);
                break;
            default:
                area.bottom = std::min(area.bottom, strut.top);
                break;
            }
        }
    }
    return {area.left, area.top, area.right - area.left, area.bottom - area.top};
}

// A work area of one monitor.
using OneArea = std::array<AreaValues, 1>;
void own_struts_tests() {
    constexpr ScreenSize root{1920, 1080};
    constexpr Rect monitor{0, 0, 1920, 1080};
    const auto top = strut_on(Edge::top, 40, 0, monitor);
    const auto bottom = strut_on(Edge::bottom, 40, 0, monitor);
    constexpr OneArea free{AreaValues{0, 0, 1920, 1080}};
    constexpr OneArea top_area{AreaValues{0, 40, 1920, 1040}};
    constexpr OneArea bottom_area{AreaValues{0, 0, 1920, 1040}};
    OwnStruts late;
    require(!late.counted(top_area, 1, root), "With no strut, the work area holds no strut");
    late.add(top);
    late.add(bottom);
    late.add(top);
    require(late.counted(top_area, 1, root) == top && late.counted(bottom_area, 1, root) == bottom,
            "The work area can hold the first strut, then the second one");
    require(late.counted(top_area, 1, root) == top && !late.counted(bottom_area, 1, root),
            "After the work area holds the last strut, an earlier strut is no longer the own one");
    require(!late.counted(free, 1, root) && !late.counted({}, 1, root) &&
                late.counted(top_area, 1, root) == top,
            "A work area with no strut, or no work area, keeps the record");

    // The work area can fit two struts: a new panel is as deep as the strut before the last one, or
    // two struts have the same side (first below a panel, then thicker with no panel).
    const auto side = strut_on(Edge::left, 40, 0, monitor);
    const auto below_panel = strut_on(Edge::top, 80, 40, monitor);
    const auto thicker = strut_on(Edge::top, 80, 0, monitor);
    OwnStruts panel;
    panel.add(side);
    panel.add(top);
    OwnStruts same_side;
    same_side.add(below_panel);
    same_side.add(thicker);
    require(panel.counted(OneArea{AreaValues{40, 40, 1880, 1040}}, 1, root) == top &&
                same_side.counted(OneArea{AreaValues{0, 80, 1920, 1000}}, 1, root) == thicker,
            "When the work area fits two struts, the newer one counts");

    // Each edge, with a side that the window manager moves to a whole logical pixel.
    for (const auto edge : {Edge::left, Edge::top, Edge::right, Edge::bottom}) {
        for (const int moved : {0, 1, 2}) {
            const int side = 41 + moved;
            const AreaValues area = edge == Edge::left    ? AreaValues{side, 0, 1920 - side, 1080}
                                    : edge == Edge::top   ? AreaValues{0, side, 1920, 1080 - side}
                                    : edge == Edge::right ? AreaValues{0, 0, 1920 - side, 1080}
                                                          : AreaValues{0, 0, 1920, 1080 - side};
            const auto strut = strut_on(edge, 41, 0, monitor);
            OwnStruts struts;
            struts.add(strut);
            require(struts.counted(OneArea{area}, 2, root) ==
                        (moved < 2 ? std::optional(strut) : std::nullopt),
                    "The strut is found when its side is less than one logical pixel away");
        }
    }
    // Two monitors side by side: the strut covers only the left one.
    constexpr ScreenSize pair{3840, 1080};
    OwnStruts left;
    left.add(top);
    require(
        !left.counted(std::array{AreaValues{0, 0, 1920, 1080}, AreaValues{1920, 40, 1920, 1040}}, 1,
                      pair) &&
            !left.counted(OneArea{AreaValues{1919, 40, 1921, 1040}}, 2, pair) &&
            left.counted(OneArea{AreaValues{1919, 40, 1921, 1040}}, 1, pair) == top,
        "The area must be along the strut for at least one logical pixel");
    require(!left.counted(OneArea{AreaValues{0, 40, LONG_MAX, 1040}}, 1, pair) &&
                !left.counted(OneArea{AreaValues{LONG_MIN, 40, 1920, 1040}}, 1, pair),
            "An area with values that are not valid holds no strut");
    OwnStruts deep;
    deep.add(strut_on(Edge::right, 1921, 0, monitor));
    require(!deep.counted(OneArea{AreaValues{-1920, 0, 1920, 1080}}, 1, root),
            "A strut deeper than the root is in no work area");
    // A window manager that never counts a strut: the record keeps the last eight.
    for (const int count : {7, 8}) {
        OwnStruts many;
        many.add(top);
        for (int index = 1; index <= count; ++index) {
            many.add(strut_on(Edge::top, 40 + 10 * index, 0, monitor));
        }
        require(many.counted(top_area, 1, root).has_value() == (count == 7),
                "The record has a limit of eight struts");
    }
}

// The window manager gives its work areas late: at each placement, they can hold any of the earlier
// struts, but never an older one than at the placement before. Each placement then must be that of
// a bar with no earlier strut.
struct LateWorkAreas {
    struct Step {
        std::size_t monitor{};
        Edge edge{};
        double thickness{};
    };
    std::vector<Rect> monitors;
    ScreenSize root;
    int scale{};
    int panel{};
    std::size_t cases{}, late{};

    static constexpr std::array<Step, 10> kSteps{{{0, Edge::left, 40},
                                                  {0, Edge::top, 40},
                                                  {0, Edge::right, 40},
                                                  {0, Edge::bottom, 40},
                                                  {0, Edge::top, 56},
                                                  {0, Edge::bottom, 56},
                                                  {1, Edge::left, 40},
                                                  {1, Edge::top, 40},
                                                  {1, Edge::right, 40},
                                                  {1, Edge::bottom, 40}}};

    // The placement of `step` while the work areas hold the strut of `shown`.
    Result<DockPlacement> put(const Step &step, const DockPlacement *shown, OwnStruts &own) const {
        std::vector<AreaValues> areas;
        for (const auto &monitor : monitors) {
            areas.push_back(mutter_area(monitor, panel, shown, root));
        }
        auto settings = on(step.edge);
        settings.thickness = step.thickness;
        return place_dock(DockInput{monitors, step.monitor,
                                    monitor_work_area(monitors[step.monitor], areas, scale), scale,
                                    root, own.counted(areas, scale, root)},
                          settings, processors(8), 1, 1);
    }
    // `placed` has the placements before, and `seen` counts those that the window manager knew at
    // the last placement. `last` is the index of the last step.
    void next(const std::vector<DockPlacement> &placed, std::size_t seen, const OwnStruts &own,
              std::size_t last) {
        if (placed.size() == 3) {
            return;
        }
        for (std::size_t index = 0; index < kSteps.size(); ++index) {
            if (!placed.empty() && index == last) {
                continue;
            }
            OwnStruts none;
            const auto expected = put(kSteps[index], nullptr, none);
            for (std::size_t shown = seen; shown <= placed.size(); ++shown) {
                auto record = own;
                const auto result =
                    put(kSteps[index], shown == 0 ? nullptr : &placed[shown - 1], record);
                ++cases;
                late += shown < placed.size();
                require(expected.has_value() && same(result, expected),
                        "With a late work area, the bar goes where a first placement puts it");
                if (!result) {
                    continue;
                }
                if (result->own) {
                    record.add(*result->own);
                }
                auto all = placed;
                all.push_back(*result);
                next(all, shown, record, index);
            }
        }
    }
};
void late_work_area_tests() {
    // The bar goes from the top to the bottom and back before the work area of the bottom comes.
    const std::array<Rect, 1> one{Rect{0, 0, 1920, 1080}};
    constexpr ScreenSize one_root{1920, 1080};
    const auto first = place(one, 0, one[0], 1, one_root, std::nullopt, on(Edge::top));
    require(first && first->own, "The bar at the top has a strut");
    if (first && first->own) {
        OwnStruts own;
        own.add(*first->own);
        const OneArea areas{mutter_area(one[0], 0, &*first, one_root)};
        const auto work_area = monitor_work_area(one[0], areas, 1);
        const auto second = place(one, 0, work_area, 1, one_root, own.counted(areas, 1, one_root),
                                  on(Edge::bottom));
        require(second && second->own, "The bar at the bottom has a strut");
        own.add(second && second->own ? *second->own : OwnStrut{});
        const auto third =
            place(one, 0, work_area, 1, one_root, own.counted(areas, 1, one_root), on(Edge::top));
        require(same(third, first) && third->window.top == 0 && (*third->strut)[2] == 40,
                "The bar at the top again is at y 0 with a strut of 40, not under its old strut");
    }

    for (const bool stacked : {false, true}) {
        // A panel of 37 logical pixels at scale 2, and a panel as deep as the bar at scale 1.
        for (const auto &[scale, panel] : {std::pair{2, 74}, std::pair{1, 40}}) {
            const int width = 1920 * scale;
            const int height = 1080 * scale;
            LateWorkAreas test{.monitors = {Rect{0, 0, width, height},
                                            stacked ? Rect{0, height, width, 2 * height}
                                                    : Rect{width, 0, 2 * width, height}},
                               .root = stacked ? ScreenSize{width, 2 * height}
                                               : ScreenSize{2 * width, height},
                               .scale = scale,
                               .panel = panel};
            test.next({}, 0, {}, 0);
            // 10 first placements, 10 x 9 second ones with 2 states of the work areas, and
            // 10 x 9 x 9 third ones with 5 pairs of states.
            require(test.cases == 10 + 90 * 2 + 810 * 5 && test.late == 90 + 810 * 3,
                    "Each case of the late work areas ran");
        }
    }
}

// GDK rounds the sides of the monitors to logical pixels. With one work area for each monitor
// (Mutter), the bar and its strut still cover no device pixel of the other monitor.
void rounded_monitor_tests() {
    std::size_t struts = 0;
    for (const int scale : {2, 3}) {
        for (const bool stacked : {false, true}) {
            // No side between the monitors is a multiple of the scale.
            const int width = stacked ? 2560 : 2561;
            const int height = stacked ? 1441 : 1440;
            const std::array<Rect, 2> monitors{Rect{0, 0, width, height},
                                               stacked ? Rect{0, height, width, 2 * height}
                                                       : Rect{width, 0, 2 * width, height}};
            const ScreenSize root{monitors[1].right, monitors[1].bottom};
            const std::array<Rect, 2> rounded{gdk_rounded(monitors[0], scale),
                                              gdk_rounded(monitors[1], scale)};
            require(rounded[1] != monitors[1], "GDK rounds the second monitor");
            const std::array<AreaValues, 2> areas{mutter_area(monitors[0], 0, nullptr, root),
                                                  mutter_area(monitors[1], 0, nullptr, root)};
            for (const std::size_t index : {0U, 1U}) {
                for (const auto edge : {Edge::left, Edge::top, Edge::right, Edge::bottom}) {
                    const auto placed =
                        place(rounded, index, monitor_work_area(rounded[index], areas, scale),
                              scale, root, std::nullopt, on(edge));
                    require(placed.has_value(), "The bar goes on each edge of both monitors");
                    if (!placed) {
                        continue;
                    }
                    const auto covers = [&](Rect area) {
                        const auto &other = monitors[1 - index];
                        return area.left < other.right && area.right > other.left &&
                               area.top < other.bottom && area.bottom > other.top;
                    };
                    require(!covers(placed->window),
                            "The bar covers no pixel of the other monitor");
                    if (placed->strut) {
                        ++struts;
                        require(!covers(strut_region(placed->window, edge, root)),
                                "The strut covers no pixel of the other monitor");
                    }
                }
            }
        }
    }
    // Only the edge between the monitors has no strut.
    require(struts == 2 * 2 * 2 * 3, "The bar has a strut on each outer edge");
}

void placement_error_tests() {
    const std::array<Rect, 1> laptop{kMonitor};
    const auto failed = [](const Result<DockPlacement> &result, const wchar_t *operation) {
        return !result && result.error().operation.find(operation) != std::wstring::npos;
    };
    require(
        failed(place({}, 0, kMonitor, 1, kRoot, std::nullopt, Settings{}), L"no monitor") &&
            failed(place(laptop, 1, kMonitor, 1, kRoot, std::nullopt, Settings{}), L"no monitor"),
        "A monitor index outside the list is an error");
    require(
        failed(place(laptop, 0, kMonitor, 0, kRoot, std::nullopt, Settings{}), L"scale") &&
            failed(place(laptop, 0, kMonitor, kMaximumScale + 1, kRoot, std::nullopt, Settings{}),
                   L"scale"),
        "A scale outside 1 to 10 is an error");
    require(failed(place(laptop, 0, kMonitor, 1, ScreenSize{3000, 1920}, std::nullopt, Settings{}),
                   L"root") &&
                failed(place(std::array<Rect, 1>{Rect{-10, 0, 100, 100}}, 0, kMonitor, 1, kRoot,
                             std::nullopt, Settings{}),
                       L"root"),
            "A monitor outside the X11 root window is an error");
    require(failed(place(laptop, 0, Rect{4000, 0, 5000, 100}, 1, kRoot, std::nullopt, Settings{}),
                   L"work area"),
            "A work area outside the monitor is an error");
    Settings percent;
    percent.legacy_percent = 50;
    require(failed(place(laptop, 0, kMonitor, 1, kRoot, std::nullopt, percent), L"percentage"),
            "A legacy percentage that is not valid is an error");
    require(failed(place(laptop, 0, Rect{0, 0, 3072, 30}, 1, kRoot, std::nullopt, on(Edge::top)),
                   L"no space"),
            "A free area with no space for a readable bar is an error");
}

void allocation_tests() {
    const std::array<Rect, 1> laptop{kMonitor};
    const Rect panel_area{0, kPanel, 3072, 1920};
    const auto expected = place(laptop, 0, panel_area, 2, kRoot, std::nullopt, on(Edge::top));
    require(expected.has_value(), "The reference placement succeeds");
    std::optional<Result<DockPlacement>> result;
    sweep(
        "place_dock",
        [&] {
            auto settings = on(Edge::top);
            result.emplace(place_dock(DockInput{laptop, 0, panel_area, 2, kRoot, std::nullopt},
                                      settings, processors(8), 1, 1));
            return result->has_value();
        },
        [&](bool, Ending ending) {
            require(ending != Ending::success || same(*result, expected),
                    "A good place_dock gives the reference placement");
            result.reset();
        });
}
} // namespace

void run_linux_dock_tests() {
    device_rect_tests();
    monitor_work_area_tests();
    free_area_tests();
    shell_tests();
    strut_tests();
    placement_tests();
    monitor_change_tests();
    device_panel_tests();
    replacement_tests();
    edge_change_tests();
    own_struts_tests();
    late_work_area_tests();
    rounded_monitor_tests();
    placement_error_tests();
    allocation_tests();
}
#endif
