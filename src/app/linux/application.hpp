#pragma once

#include "model/settings.hpp"
#include "platform/linux/system.hpp"
#include "ui/linux/renderer.hpp"

#include <optional>

namespace loadbar::linux_os {
// Shows the bar in a GTK 3 dock window on the primary monitor and runs the GTK main loop until an
// exit: Exit in the menu, Exit Loadbar in the Settings window, SIGINT, SIGTERM, a close request or
// a destroy of the window. GTK must be initialized with its X11 backend. `file` is the settings
// file that an edge of the menu (choose_edge) and Apply (commit_settings) write; with no path, the
// program writes no file. Returns the exit code: 0, or 1 when the first placement failed or an
// exception stopped the main loop. An exception of the start (the window or the first worker) goes
// to the caller.
[[nodiscard]] int run_bar(Settings settings, std::optional<Path> file, Renderer &renderer);
} // namespace loadbar::linux_os
