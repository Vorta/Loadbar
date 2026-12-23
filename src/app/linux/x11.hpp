#pragma once

#include <array>
#include <utility>
#include <vector>

// The X11 calls of the dock window. They are in their own file, because X11/Xlib.h defines macros
// (for example Status, None and Bool) that break the names of the model.
typedef struct _GdkScreen GdkScreen;
typedef struct _GdkWindow GdkWindow;

namespace loadbar::linux_os {
// The width and the height of the X11 root window of the screen, in device pixels. GDK updates
// the values of Xlib after a change of the screen size (XRRUpdateConfiguration).
[[nodiscard]] std::pair<int, int> root_size(GdkScreen *screen) noexcept;
// The work areas (x, y, width and height) of the current desktop as the window manager gives them,
// in device pixels: _GTK_WORKAREAS_D<n> with one area for each monitor (Mutter), without the areas
// that have no width or no height. When the window manager gives no such area, and only for the
// primary monitor (`primary`), the one area of _NET_WORKAREA for all monitors. These are the
// sources of gdk_monitor_get_workarea, but GDK divides each value by the window scale and rounds it
// down. Empty when there is no such hint or its value is not valid.
[[nodiscard]] std::vector<std::array<long, 4>> work_areas(GdkScreen *screen, bool primary);
// Sets _NET_WM_STRUT_PARTIAL (the twelve values) and _NET_WM_STRUT (the first four values) of the
// window, or removes both when `values` is null. The window must be realized. Returns false when
// the X server reports an error.
[[nodiscard]] bool set_strut(GdkWindow *window, const std::array<long, 12> *values) noexcept;
} // namespace loadbar::linux_os
