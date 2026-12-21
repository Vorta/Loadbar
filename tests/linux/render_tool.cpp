// Linux only. The guard leaves an empty translation unit for the Windows clang-tidy target,
// which reads every .cpp file under src/ and tests/ with Windows flags.
#if defined(__linux__)
#include "render_cases.hpp"

#include "model/geometry.hpp"
#include "model/layout.hpp"
#include "ui/linux/renderer.hpp"

#include <cairo.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <exception>
#include <format>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Writes a PNG file of one invented bar state. The tool needs no display, and no value of the
// bar comes from this machine. CMake does not build it with the default target and does not
// install it.
namespace {
using namespace loadbar;
constexpr const char *kUsage =
    "Usage: loadbar_linux_render <case> <top|bottom|left|right> <length> <thickness> <scale> "
    "<file.png>\n"
    "       loadbar_linux_render --list\n"
    "The length (1 to 16384) and the thickness (0 to 16384) are whole logical pixels (DIPs). A\n"
    "thickness under the minimum of the model layout is raised to that minimum, rounded up to\n"
    "a whole DIP. The scale is the whole number of device pixels for each logical pixel (1, 2,\n"
    "3 or 4). The PNG file has the length and the thickness times the scale in pixels.\n";
std::optional<Edge> parse_edge(std::string_view text) {
    constexpr std::array<std::pair<std::string_view, Edge>, 4> edges{{{"top", Edge::top},
                                                                      {"bottom", Edge::bottom},
                                                                      {"left", Edge::left},
                                                                      {"right", Edge::right}}};
    for (const auto &[name, edge] : edges) {
        if (text == name) {
            return edge;
        }
    }
    return std::nullopt;
}
struct SurfaceDeleter {
    void operator()(cairo_surface_t *surface) const noexcept {
        cairo_surface_destroy(surface);
    }
};
struct ContextDeleter {
    void operator()(cairo_t *cairo) const noexcept {
        cairo_destroy(cairo);
    }
};
int run(const std::vector<std::string_view> &arguments) {
    auto cases = linux_test::render_cases();
    if (arguments.size() == 1 && arguments[0] == "--list") {
        for (const auto &item : cases) {
            std::cout << item.name << '\n';
        }
        return 0;
    }
    if (arguments.size() != 6) {
        std::cerr << kUsage;
        return 2;
    }
    const auto found = std::ranges::find(cases, arguments[0], &linux_test::RenderCase::name);
    const auto edge = parse_edge(arguments[1]);
    const auto length = linux_test::parse_whole(arguments[2], 1, 16384);
    const auto requested = linux_test::parse_whole(arguments[3], 0, 16384);
    const auto scale = linux_test::parse_whole(arguments[4], 1, 4);
    if (found == cases.end() || !edge || !length || !requested || !scale) {
        std::cerr << kUsage;
        return 2;
    }
    auto &item = *found;
    item.settings.edge = *edge;
    const auto thickness = linux_test::case_thickness(item, *edge, *length, *requested);
    const bool along = horizontal(*edge);
    // The pixel size is the size in DIPs times the scale.
    const auto fitted =
        linux_test::surface_size(along ? *length : thickness, along ? thickness : *length, *scale);
    if (!linux_test::cairo_can_make(fitted)) {
        std::cerr << std::format(
            "The PNG file would have {}x{} pixels, but Cairo allows at most {} "
            "pixels in each direction. Use a smaller length or scale.\n",
            fitted.width, fitted.height, linux_test::kMaximumSurfacePixels);
        return 2;
    }
    const auto &size = fitted.bar;
    const int pixel_width = fitted.width;
    const int pixel_height = fitted.height;
    const std::unique_ptr<cairo_surface_t, SurfaceDeleter> surface(
        cairo_image_surface_create(CAIRO_FORMAT_ARGB32, pixel_width, pixel_height));
    cairo_surface_set_device_scale(surface.get(), size.device_scale, size.device_scale);
    const std::unique_ptr<cairo_t, ContextDeleter> cairo(cairo_create(surface.get()));
    const auto font = linux_os::default_font_file();
    if (!font) {
        std::cerr << linux_os::utf8(linux_os::error_text(font.error())) << '\n';
        return 1;
    }
    linux_os::Renderer renderer(*font);
    if (!renderer.draw(cairo.get(), size, item.snapshot, item.settings, *edge, false, item.hover,
                       linux_test::render_time())) {
        std::cerr << "The renderer failed\n";
        return 1;
    }
    cairo_surface_flush(surface.get());
    const std::string output(arguments[5]);
    if (cairo_surface_write_to_png(surface.get(), output.c_str()) != CAIRO_STATUS_SUCCESS) {
        std::cerr << "Cannot write " << output << '\n';
        return 1;
    }
    const auto &status = renderer.font_status();
    std::cout << std::format("{} {} {}x{} DIPs, {}x{} pixels, content scale {}, fits {}, font {}",
                             item.name, arguments[1], size.width, size.height, pixel_width,
                             pixel_height, renderer.layout().content_scale, renderer.layout().fits,
                             status.family);
    if (status.application) {
        std::cout << " (application font)\n";
    } else {
        std::cout << " (fallback: " << linux_os::utf8(status.reason) << ")\n";
    }
    return 0;
}
} // namespace

int main(int argc, char **argv) {
    try {
        return run(std::vector<std::string_view>(argv + 1, argv + argc));
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    } catch (...) {
        std::cerr << "Unknown failure\n";
        return 1;
    }
}
#endif
