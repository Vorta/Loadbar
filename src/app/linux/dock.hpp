#pragma once

#include "model/geometry.hpp"
#include "model/snapshot.hpp"
#include "platform/linux/system.hpp"

#include <array>
#include <cstddef>
#include <optional>
#include <span>
#include <vector>

// The geometry of the dock window of the Linux build. It has no GTK and no X11 call, so the tests
// need no display. All rectangles and strut values are device pixels of the X11 root window. GTK
// gives logical pixels: a device pixel value is the logical value times the scale.
namespace loadbar::linux_os {
// The scale range that the placement accepts: the dpi range of the model (48 to 960) holds 96
// times 1 to 10.
inline constexpr int kMaximumScale = 10;
// The size of the X11 root window.
struct ScreenSize {
    int width{}, height{};
    bool operator==(const ScreenSize &) const = default;
};
// A GDK rectangle in logical pixels as device pixels: each value times `scale`. Empty when the
// scale is outside 1 to kMaximumScale, when a size is not positive, or when a value does not fit
// in an int.
[[nodiscard]] std::optional<Rect> device_rect(int x, int y, int width, int height,
                                              int scale) noexcept;
// A work area of the window manager as an X11 property gives it: x, y, width and height.
using AreaValues = std::array<long, 4>;
// The work area of `monitor` from the work areas of the window manager, with no rounding: the
// monitor cut to each area. GDK rounds a side of a monitor down to a multiple of the scale, so the
// area of the monitor next to it can reach into it by less than one logical pixel. The function
// ignores such an area, and an area with values that are not valid. With no other area, the
// result is the monitor. Limit: only the area of the monitor itself corrects this rounding. A
// window manager with one area for all monitors (_NET_WORKAREA) does not give it. When the left or
// the top side of the monitor is not a multiple of the scale there, the bar and its strut can
// cover less than one logical pixel of the monitor next to it.
[[nodiscard]] Rect monitor_work_area(Rect monitor, std::span<const AreaValues> areas,
                                     int scale) noexcept;
// A strut that the bar set. `depth` is its value on its edge (strut_partial): the distance
// from that edge of the root window to the side of the bar toward the middle of the monitor, in
// device pixels. `inset` is the space between the side of the monitor and the bar, in logical
// pixels. The strut covers the root window along its edge from `start` to the pixel before `end`.
struct OwnStrut {
    Edge edge{Edge::top};
    int depth{};
    int inset{};
    int start{}, end{};
    bool operator==(const OwnStrut &) const = default;
};
// The struts that the window manager can count in its work areas, the oldest first. The bar has one
// strut at a time, but the window manager gives its work areas some time after the bar set a strut.
// When the bar sets two struts in that time, the work areas can still hold the strut before them.
// Limit: when the work areas hold no strut of the bar (for example after a placement with no
// strut), a panel with its side at the inner side of an earlier strut is taken for that strut.
class OwnStruts {
  public:
    // The bar sets `strut` on its window.
    void add(const OwnStrut &strut);
    // The strut that the work areas `areas` (work_areas in x11.hpp) hold, in the current root
    // window: the newest one for which an area along the strut has its side less than one logical
    // pixel from the inner side of the strut. Empty when there is none. The window manager reads
    // the struts in their order, so the function forgets the struts before the oldest one that
    // the areas can hold.
    [[nodiscard]] std::optional<OwnStrut> counted(std::span<const AreaValues> areas, int scale,
                                                  ScreenSize root);

  private:
    // A window manager that counts no strut gives no end of the record, so it has a limit.
    static constexpr std::size_t kLimit = 8;
    std::vector<OwnStrut> struts_;
};
// The area of the monitor that other panels leave free: the work area of the monitor
// (monitor_work_area), with each side moved inward to a multiple of the scale, so a bar in it
// covers no pixel of a panel. While the bar has a strut, the window manager also removes the bar
// from the work area of each monitor that the strut covers, and a smaller panel on that side is
// hidden behind the bar. The window manager measures the strut from the edge of the current root
// window `root`, and it can move its side to a whole logical pixel. `own` is the strut that the
// work areas hold (OwnStruts::counted). When it covers a part of the monitor, and the side of the
// work area at its edge is less than one logical pixel from the side of the strut, the function
// uses the inset of the placement of that strut (`own->inset` times `scale`). Any other value of
// that side comes from another panel or from a window manager that does not count the strut, and
// the function uses it. Limits:
//   - The function does not see a panel on the edge of the bar that changes while the bar has its
//     strut, if the side of the panel is less than one logical pixel from the side of the strut,
//     or nearer to the edge.
//   - The inset is in logical pixels, so after a change of the scale it fits a panel that has a
//     logical size (as the GNOME top bar), not a panel with a size in device pixels.
//   - A window manager that gives one work area for all monitors (_NET_WORKAREA) can count the
//     strut of the bar on a monitor that the strut does not cover. After the bar goes to that
//     monitor, the function takes the strut for a panel, and the bar keeps a space there.
// Empty when an input is not valid or the free area is empty.
[[nodiscard]] std::optional<Rect> free_area(Rect monitor, Rect work_area, int scale,
                                            ScreenSize root, const std::optional<OwnStrut> &own);
// The X11 counterpart of the Shell of an AppBar. QUERYPOS moves a proposed bar into the free area:
// the outer side goes to the side of the free area at the edge, the length becomes the length of
// the free area along the edge, and the thickness stays. SETPOS does the same with the thickness
// rounded up to whole logical pixels (a multiple of the scale), as a GTK window has a whole
// logical size. Both cut a thickness larger than the free area to the free area; the model then
// checks that the layout fits. Nothing is registered, so add() always succeeds and remove() does
// nothing: the application sets and removes the X11 strut of the window.
class DockShell final : public ShellPort {
  public:
    DockShell(Rect free, int scale) noexcept : free_(free), scale_(scale) {}
    bool add() override {
        return true;
    }
    void remove() noexcept override {}
    Rect query(Rect rectangle, Edge edge) override;
    Rect set(Rect rectangle, Edge edge) override;

  private:
    Rect free_;
    int scale_;
};
// The twelve values of _NET_WM_STRUT_PARTIAL (left, right, top, bottom, then the start and the end
// of each side) for a bar at `window` on `edge`. A strut is measured from the edge of the root
// window, so it reserves the whole space between that edge and the inner side of the bar.
using StrutValues = std::array<long, 12>;
[[nodiscard]] StrutValues strut_partial(Rect window, Edge edge, ScreenSize root) noexcept;
// The space that strut_partial reserves, as a rectangle of the root window.
[[nodiscard]] Rect strut_region(Rect window, Edge edge, ScreenSize root) noexcept;
struct DockInput {
    // All monitors, and the index of the monitor of the bar.
    std::span<const Rect> monitors;
    std::size_t monitor{};
    // The work area of the monitor of the bar (monitor_work_area).
    Rect work_area;
    int scale{1};
    ScreenSize root;
    // The strut of the bar that the work areas hold (OwnStruts::counted), if any.
    std::optional<OwnStrut> own;
};
struct DockPlacement {
    Rect window;
    Edge edge{Edge::top};
    // Empty when a strut would also reserve space on another monitor (a bar on an edge between two
    // monitors). A mirror with the same bounds is not another monitor. The window manager then
    // keeps no space for the bar.
    std::optional<StrutValues> strut;
    // The record of the strut for OwnStruts. Empty when the placement has no strut.
    std::optional<OwnStrut> own;
    // The scale of the placement. GTK gets the position and the size of the window in logical
    // pixels (the values above divided by the scale), so a change of the scale alone is also a
    // new placement.
    int scale{1};
    bool operator==(const DockPlacement &) const = default;
};
// Places the bar on the monitor with AppBar, DockShell and place_readable_bar of the model, so the
// readable minimum thickness of Windows holds. The edge comes from resolve_edge. A good placement
// converts a legacy percentage thickness in `settings` to DIPs for this monitor, as on Windows.
// After an error, `settings` does not change, and the error tells which step failed.
[[nodiscard]] Result<DockPlacement> place_dock(const DockInput &input, Settings &settings,
                                               const std::vector<Processor> &processors,
                                               float text_scale, std::size_t disk_count);
} // namespace loadbar::linux_os
