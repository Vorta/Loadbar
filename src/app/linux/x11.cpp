// Linux only. The guard leaves an empty translation unit for the Windows clang-tidy target,
// which reads every .cpp file under src/ and tests/ with Windows flags.
#if defined(__linux__)
#include "app/linux/x11.hpp"

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <gdk/gdkx.h>

#include <cstddef>
#include <memory>
#include <string>

namespace loadbar::linux_os {
namespace {
struct Free {
    void operator()(unsigned char *data) const noexcept {
        XFree(data);
    }
};
// The CARDINAL values of a property of the root window. Empty when the property is not there, has
// another type or cannot be read.
std::vector<long> root_values(GdkScreen *screen, const char *name) {
    GdkDisplay *const display = gdk_screen_get_display(screen);
    const Atom property = gdk_x11_get_xatom_by_name_for_display(display, name);
    Atom type{};
    int format{};
    unsigned long count{}, rest{};
    unsigned char *data{};
    // The trap collects an X error of the call.
    gdk_x11_display_error_trap_push(display);
    // 4096 values are more than the areas of each possible number of monitors or desktops.
    const int result = XGetWindowProperty(
        GDK_DISPLAY_XDISPLAY(display), GDK_WINDOW_XID(gdk_screen_get_root_window(screen)), property,
        0, 4096, False, XA_CARDINAL, &type, &format, &count, &rest, &data);
    const std::unique_ptr<unsigned char, Free> owner(data);
    gdk_x11_display_error_trap_pop_ignored(display);
    if (result != Success || type != XA_CARDINAL || format != 32 || rest != 0) {
        return {};
    }
    // Format 32 gives an array of long.
    const auto *const values = reinterpret_cast<const long *>(data);
    return {values, values + count};
}
// Each four values as an area. Empty when the last area is not complete.
std::vector<std::array<long, 4>> areas_of(const std::vector<long> &values) {
    std::vector<std::array<long, 4>> result;
    if (values.size() % 4 == 0) {
        for (std::size_t index = 0; index < values.size(); index += 4) {
            result.push_back(
                {values[index], values[index + 1], values[index + 2], values[index + 3]});
        }
    }
    return result;
}
} // namespace

std::pair<int, int> root_size(GdkScreen *screen) noexcept {
    Screen *const x11_screen = gdk_x11_screen_get_xscreen(screen);
    return {WidthOfScreen(x11_screen), HeightOfScreen(x11_screen)};
}
std::vector<std::array<long, 4>> work_areas(GdkScreen *screen, bool primary) {
    const auto supports = [screen](const char *hint) {
        return gdk_x11_screen_supports_net_wm_hint(screen, gdk_atom_intern(hint, FALSE)) != FALSE;
    };
    // A property with no hint can be from an earlier window manager.
    const auto current = supports("_NET_CURRENT_DESKTOP")
                             ? root_values(screen, "_NET_CURRENT_DESKTOP")
                             : std::vector<long>{};
    const long desktop = current.empty() ? 0 : current.front();
    if (supports("_GTK_WORKAREAS")) {
        auto areas =
            areas_of(root_values(screen, ("_GTK_WORKAREAS_D" + std::to_string(desktop)).c_str()));
        // With no usable area, the other hint can still give the space of a panel.
        std::erase_if(areas, [](const auto &area) { return area[2] <= 0 || area[3] <= 0; });
        if (!areas.empty()) {
            return areas;
        }
    }
    if (primary && supports("_NET_WORKAREA")) {
        // One area for each desktop.
        const auto areas = areas_of(root_values(screen, "_NET_WORKAREA"));
        if (desktop >= 0 && static_cast<std::size_t>(desktop) < areas.size()) {
            return {areas[static_cast<std::size_t>(desktop)]};
        }
    }
    return {};
}
bool set_strut(GdkWindow *window, const std::array<long, 12> *values) noexcept {
    GdkDisplay *const display = gdk_window_get_display(window);
    Display *const x11_display = GDK_DISPLAY_XDISPLAY(display);
    const Window id = GDK_WINDOW_XID(window);
    const Atom partial = gdk_x11_get_xatom_by_name_for_display(display, "_NET_WM_STRUT_PARTIAL");
    const Atom strut = gdk_x11_get_xatom_by_name_for_display(display, "_NET_WM_STRUT");
    // The trap collects the X errors of the calls; the pop waits for the answer of the server.
    gdk_x11_display_error_trap_push(display);
    if (values != nullptr) {
        // Format 32 takes an array of long, as the EWMH CARDINAL values.
        const auto *data = reinterpret_cast<const unsigned char *>(values->data());
        XChangeProperty(x11_display, id, partial, XA_CARDINAL, 32, PropModeReplace, data, 12);
        XChangeProperty(x11_display, id, strut, XA_CARDINAL, 32, PropModeReplace, data, 4);
    } else {
        XDeleteProperty(x11_display, id, partial);
        XDeleteProperty(x11_display, id, strut);
    }
    return gdk_x11_display_error_trap_pop(display) == 0;
}
} // namespace loadbar::linux_os
#endif
