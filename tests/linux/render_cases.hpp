#pragma once

#include "model/snapshot.hpp"
#include "ui/linux/renderer.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Bar states with invented values for the renderer tests and the render tool. No value comes
// from this machine.
namespace loadbar::linux_test {
struct RenderCase {
    std::string name;
    Snapshot snapshot;
    // Each case has the top edge and a thickness of 60 DIPs. The caller can change them.
    Settings settings;
    // True when the pointer is on the bar: the values show over the graphics when the settings
    // show no readouts.
    bool hover{};
};
// The time of the frame. The valid values of each case are new at this time.
[[nodiscard]] Clock::time_point render_time();
// All cases, in a fixed order:
// - readme, readme-graphics: the first frame of tests/readme_frames.cpp (the README pictures),
//   with the readout and with the graphics only;
// - valid, warming-up, stale, unavailable, error, retained: one state for each value of a Linux
//   bar (no GPU family, one disk);
// - hover: the valid values with the pointer on the bar and no readout;
// - hidden-family: the network family is hidden;
// - many-cpus: 22 logical processors in two classes;
// - two-disks: two disks with temperatures.
[[nodiscard]] std::vector<RenderCase> render_cases();
// A bar on an image surface of whole device pixels, as a window of GTK 3 has: a size in whole
// logical pixels (DIPs) and a whole scale. The pixel size is the size times the scale, with no
// rounding. `bar` has the size in DIPs, the scale and a text scale of 1.
struct SurfaceSize {
    int width{}, height{};
    linux_os::BarSize bar;
};
// The products width * scale and height * scale must be in the range of int. The render tool
// gives at most 16384 * 4.
[[nodiscard]] SurfaceSize surface_size(int width, int height, int scale);
// The thickness of a case on an edge, in whole DIPs: the requested thickness, or the minimum of
// the model layout for the length, rounded up to a whole DIP, when that is larger.
[[nodiscard]] int case_thickness(const RenderCase &item, Edge edge, int length, int requested);
// The value of `text` when all of the text is a whole decimal number from `lowest` to `highest`.
// A fraction, an exponent, a plus sign, a space or no digit gives nothing.
[[nodiscard]] std::optional<int> parse_whole(std::string_view text, int lowest, int highest);
// Cairo makes no image surface with more pixels than this in one direction.
inline constexpr int kMaximumSurfacePixels = 32767;
// True when each side of the surface is at most kMaximumSurfacePixels.
[[nodiscard]] bool cairo_can_make(const SurfaceSize &size) noexcept;
} // namespace loadbar::linux_test
