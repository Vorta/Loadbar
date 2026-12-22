#pragma once

#include "model/settings.hpp"
#include "platform/linux/system.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>

// A selection of an edge in the menu of the bar: the placement and the settings file, without a
// display.
namespace loadbar::linux_os {
// The placement after a selection of an edge in the menu.
enum class EdgePlacement : std::uint8_t {
    // The selection is the edge of the settings, so the bar is not placed again.
    same,
    // The bar is on the new edge.
    placed,
    // The bar could not go on the new edge, so it is on the old edge again.
    restored,
    // The bar could go on neither edge. It is hidden until a later placement succeeds.
    hidden,
};
// The result of a selection of an edge in the menu.
struct EdgeChoice {
    EdgePlacement placement{};
    // The message to print (UTF-8), or an empty text.
    std::string message;
    // After `hidden`: the error of the placement on the old edge. Else empty.
    std::string error;
    // After `same` or `placed`: true when the settings file is not written (no path, or a failed
    // write), as a failed save on Windows.
    bool unsaved{};
};
// Places the bar with the settings of the run. Gives an empty text, or the error.
using PlaceBar = std::function<std::string()>;
// Selects `edge` in the settings of the run (`settings`), as commit_settings on Windows. A new
// edge goes into `settings`, and `place` places the bar on it. If that placement fails, `settings`
// gets the old edge again, `place` places the bar on the old edge, and the settings file is not
// written. Else the settings of the run go into the file, also for the edge of the settings, as
// Windows saves them after each selection. `file` is the path of the settings file when the
// settings of the run came from that file: a good read, or the first file that the start wrote.
// With no path, the program never writes the file.
[[nodiscard]] EdgeChoice choose_edge(Settings &settings, Edge edge, const std::optional<Path> &file,
                                     const PlaceBar &place);
} // namespace loadbar::linux_os
