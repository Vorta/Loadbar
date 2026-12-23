// Linux only. The guard leaves an empty translation unit for the Windows clang-tidy target,
// which reads every .cpp file under src/ and tests/ with Windows flags.
#if defined(__linux__)
#include "allocation_failure.hpp"
#include "fixture.hpp"
#include "render_cases.hpp"

#include "model/geometry.hpp"
#include "model/layout.hpp"
#include "model/presentation.hpp"
#include "ui/linux/renderer.hpp"

#include <cairo.h>
#include <dlfcn.h>
#include <fontconfig/fontconfig.h>
#include <pango/pangocairo.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <format>
#include <functional>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {
// The functions below take the place of three Cairo functions in this test program only, so a
// test can make Cairo fail at a known call, and of three fontconfig functions, so a test can count
// the fontconfig configurations. The program exports them, so a call from a library also comes
// here: with Pango 1.57.0, libpangocairo calls cairo_font_options_create and
// cairo_scaled_font_create, and no Pango library calls cairo_image_surface_create.
// The calls of one replaced function. arm() sets the count to 0 and selects one call: that call
// fails, and the calls before and after it succeed. failure_tests() counts the calls of a good
// frame and then makes each one fail, so a later Pango that makes more or fewer calls changes
// the count, not the test.
class FailurePoint {
  public:
    // The call `call` after now fails (0 for the first). A value under 0 makes no call fail.
    void arm(int call) noexcept {
        calls_ = 0;
        failing_ = call;
    }
    void disarm() noexcept {
        failing_ = -1;
    }
    [[nodiscard]] int calls() const noexcept {
        return calls_.load();
    }
    // Counts the call. True when this call fails.
    bool fails() noexcept {
        return calls_.fetch_add(1) == failing_.load();
    }

  private:
    std::atomic<int> calls_{0};
    std::atomic<int> failing_{-1};
};
// cairo_image_surface_create for an A8 surface (a glow mask). The surfaces of the tests are
// ARGB32.
FailurePoint mask_failures;
FailurePoint option_failures;
FailurePoint font_failures;
// The fontconfig configurations that this program and its libraries hold: each FcConfigCreate
// and each FcConfigReference that gives a configuration adds one, and each FcConfigDestroy of a
// configuration removes one. The calls that fontconfig makes inside its own library do not come
// here.
std::atomic<long> configurations{0};
// The function of the library: the next definition after this program.
template <class Function> Function next_function(const char *name) {
    void *address = dlsym(RTLD_NEXT, name);
    if (!address) {
        std::abort();
    }
    Function function{};
    std::memcpy(&function, &address, sizeof function);
    return function;
}
} // namespace

extern "C" cairo_surface_t *cairo_image_surface_create(cairo_format_t format, int width,
                                                       int height) {
    using Create = cairo_surface_t *(*)(cairo_format_t, int, int);
    static const auto real = next_function<Create>("cairo_image_surface_create");
    if (format == CAIRO_FORMAT_A8 && mask_failures.fails()) {
        // Cairo gives an error surface for a size that is not valid, as for no memory.
        return real(format, -1, -1);
    }
    return real(format, width, height);
}
extern "C" cairo_font_options_t *cairo_font_options_create() {
    using Create = cairo_font_options_t *(*)();
    static const auto real = next_function<Create>("cairo_font_options_create");
    if (option_failures.fails()) {
        // The copy of no options is the error object of Cairo, as for no memory.
        return cairo_font_options_copy(nullptr);
    }
    return real();
}
extern "C" cairo_scaled_font_t *cairo_scaled_font_create(cairo_font_face_t *face,
                                                         const cairo_matrix_t *font_matrix,
                                                         const cairo_matrix_t *ctm,
                                                         const cairo_font_options_t *options) {
    using Create = cairo_scaled_font_t *(*)(cairo_font_face_t *, const cairo_matrix_t *,
                                            const cairo_matrix_t *, const cairo_font_options_t *);
    static const auto real = next_function<Create>("cairo_scaled_font_create");
    if (font_failures.fails()) {
        // Options in an error state give a scaled font in an error state, as for no memory.
        return real(face, font_matrix, ctm, cairo_font_options_copy(nullptr));
    }
    return real(face, font_matrix, ctm, options);
}
extern "C" FcConfig *FcConfigCreate() {
    using Create = FcConfig *(*)();
    static const auto real = next_function<Create>("FcConfigCreate");
    FcConfig *config = real();
    if (config) {
        ++configurations;
    }
    return config;
}
extern "C" FcConfig *FcConfigReference(FcConfig *config) {
    using Reference = FcConfig *(*)(FcConfig *);
    static const auto real = next_function<Reference>("FcConfigReference");
    FcConfig *referenced = real(config);
    if (referenced) {
        ++configurations;
    }
    return referenced;
}
extern "C" void FcConfigDestroy(FcConfig *config) {
    using Destroy = void (*)(FcConfig *);
    static const auto real = next_function<Destroy>("FcConfigDestroy");
    if (config) {
        --configurations;
    }
    real(config);
}

// The renderer tests check colors at points of the model layout, the shape of the text boxes
// and whole frames against other frames of the same renderer. No check needs the exact pixels
// of a font.
namespace {
using namespace loadbar;
using namespace loadbar::linux_os;
using linux_test::render_cases;
using linux_test::render_time;
using linux_test::RenderCase;
using linux_test::require;

struct Pixel {
    int r{}, g{}, b{};
    bool operator==(const Pixel &) const = default;
};
Pixel pixel(Color color) {
    return {static_cast<int>(std::lround(color.r * 255)),
            static_cast<int>(std::lround(color.g * 255)),
            static_cast<int>(std::lround(color.b * 255))};
}
int distance(Pixel a, Pixel b) {
    return std::abs(a.r - b.r) + std::abs(a.g - b.g) + std::abs(a.b - b.b);
}
// Antialiasing and the rounding of Cairo can change a channel by one step.
bool near(Pixel a, Pixel b) {
    return distance(a, b) <= 4;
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
// One frame on an ARGB32 image surface. The background is opaque, so each pixel has alpha 255
// and its premultiplied channels are its colors.
class Image {
  public:
    Image(int width, int height, float scale)
        : surface_(cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height)), scale_(scale) {
        require(cairo_surface_status(surface_.get()) == CAIRO_STATUS_SUCCESS, "Make a surface");
        cairo_surface_set_device_scale(surface_.get(), scale, scale);
    }
    [[nodiscard]] cairo_surface_t *surface() const noexcept {
        return surface_.get();
    }
    [[nodiscard]] int width() const noexcept {
        return cairo_image_surface_get_width(surface_.get());
    }
    [[nodiscard]] int height() const noexcept {
        return cairo_image_surface_get_height(surface_.get());
    }
    // The device pixel (x, y).
    [[nodiscard]] Pixel at(int x, int y) const {
        require(x >= 0 && y >= 0 && x < width() && y < height(), "A test pixel is in the frame");
        const auto *row =
            cairo_image_surface_get_data(surface_.get()) +
            static_cast<std::ptrdiff_t>(y) * cairo_image_surface_get_stride(surface_.get());
        std::uint32_t value{};
        std::memcpy(&value, row + static_cast<std::ptrdiff_t>(x) * 4, sizeof value);
        return {static_cast<int>((value >> 16U) & 255U), static_cast<int>((value >> 8U) & 255U),
                static_cast<int>(value & 255U)};
    }
    // The device pixel that holds the logical point (x, y).
    [[nodiscard]] Pixel point(double x, double y) const {
        return at(static_cast<int>(std::floor(x * scale_)),
                  static_cast<int>(std::floor(y * scale_)));
    }
    // True when no pixel has a color or an alpha value: nothing was drawn.
    [[nodiscard]] bool blank() const {
        cairo_surface_flush(surface_.get());
        const auto *data = cairo_image_surface_get_data(surface_.get());
        const auto stride = cairo_image_surface_get_stride(surface_.get());
        for (int y = 0; y < height(); ++y) {
            const auto *row = data + static_cast<std::ptrdiff_t>(y) * stride;
            if (std::any_of(row, row + static_cast<std::ptrdiff_t>(width()) * 4,
                            [](unsigned char value) { return value != 0; })) {
                return false;
            }
        }
        return true;
    }
    [[nodiscard]] bool same(const Image &other) const {
        cairo_surface_flush(surface_.get());
        cairo_surface_flush(other.surface_.get());
        if (width() != other.width() || height() != other.height()) {
            return false;
        }
        for (int y = 0; y < height(); ++y) {
            for (int x = 0; x < width(); ++x) {
                if (at(x, y) != other.at(x, y)) {
                    return false;
                }
            }
        }
        return true;
    }
    // The device pixels of a logical box that differ from the background.
    struct Ink {
        int left{}, top{}, right{-1}, bottom{-1};
        long count{};
        [[nodiscard]] int width() const noexcept {
            return right - left + 1;
        }
        [[nodiscard]] int height() const noexcept {
            return bottom - top + 1;
        }
    };
    [[nodiscard]] Ink ink(Box box) const {
        const int x0 = static_cast<int>(std::lround(box.x * scale_));
        const int y0 = static_cast<int>(std::lround(box.y * scale_));
        const int x1 = static_cast<int>(std::lround((box.x + box.width) * scale_));
        const int y1 = static_cast<int>(std::lround((box.y + box.height) * scale_));
        Ink result{x1 - x0, y1 - y0, -1, -1, 0};
        for (int y = y0; y < y1; ++y) {
            for (int x = x0; x < x1; ++x) {
                if (distance(at(x, y), pixel(kBackground)) > 30) {
                    result.left = std::min(result.left, x - x0);
                    result.top = std::min(result.top, y - y0);
                    result.right = std::max(result.right, x - x0);
                    result.bottom = std::max(result.bottom, y - y0);
                    ++result.count;
                }
            }
        }
        return result;
    }

  private:
    std::unique_ptr<cairo_surface_t, SurfaceDeleter> surface_;
    float scale_;
};
RenderCase find_case(std::string_view name) {
    for (auto &item : render_cases()) {
        if (item.name == name) {
            return item;
        }
    }
    throw std::runtime_error("Unknown render case");
}
using linux_test::SurfaceSize;
// The surface of a case: the length along the edge and the thickness of case_thickness() for
// the thickness of the case, in whole DIPs, times a whole scale.
SurfaceSize bar_size(const RenderCase &item, Edge edge, int length, int scale) {
    const auto thickness = linux_test::case_thickness(
        item, edge, length, static_cast<int>(std::lround(item.settings.thickness)));
    return horizontal(edge) ? linux_test::surface_size(length, thickness, scale)
                            : linux_test::surface_size(thickness, length, scale);
}
// An image with the pixels of the surface, and the bar size of the surface.
struct Target {
    Image image;
    BarSize size;
};
Target target(const SurfaceSize &size) {
    return {Image(size.width, size.height, size.bar.device_scale), size.bar};
}
// Draws the case. `prepare` can change the Cairo context before the frame. The result of draw()
// is in `drawn`.
Image draw_on(Renderer &renderer, const RenderCase &item, Edge edge, const SurfaceSize &size,
              const std::function<void(cairo_t *)> &prepare, bool &drawn) {
    auto [image, fitted] = target(size);
    auto settings = item.settings;
    settings.edge = edge;
    const std::unique_ptr<cairo_t, ContextDeleter> cairo(cairo_create(image.surface()));
    if (prepare) {
        prepare(cairo.get());
    }
    drawn = renderer.draw(cairo.get(), fitted, item.snapshot, settings, edge, false, item.hover,
                          render_time());
    cairo_surface_flush(image.surface());
    return std::move(image);
}
Image draw(Renderer &renderer, const RenderCase &item, Edge edge, const SurfaceSize &size,
           bool fallback = false, std::optional<bool> hover = std::nullopt) {
    auto [image, fitted] = target(size);
    auto settings = item.settings;
    settings.edge = edge;
    const std::unique_ptr<cairo_t, ContextDeleter> cairo(cairo_create(image.surface()));
    require(renderer.draw(cairo.get(), fitted, item.snapshot, settings, edge, fallback,
                          hover.value_or(item.hover), render_time()),
            "The renderer draws the case");
    cairo_surface_flush(image.surface());
    return std::move(image);
}
// The result of a frame of the size `bar` on the surface `surface`, on a context with a path and
// a current point of the caller.
struct PathFrame {
    Image image;
    bool drawn{};
    // True when the context has a path or a current point after draw().
    bool path{};
};
PathFrame draw_on_path(Renderer &renderer, const RenderCase &item, const SurfaceSize &surface,
                       const BarSize &bar) {
    auto image = target(surface).image;
    const std::unique_ptr<cairo_t, ContextDeleter> cairo(cairo_create(image.surface()));
    cairo_rectangle(cairo.get(), 0, 0, 10, 10);
    cairo_move_to(cairo.get(), 5, 5);
    const bool drawn = renderer.draw(cairo.get(), bar, item.snapshot, item.settings, Edge::top,
                                     false, item.hover, render_time());
    cairo_path_t *path = cairo_copy_path(cairo.get());
    const bool left = path->num_data != 0 || cairo_has_current_point(cairo.get());
    cairo_path_destroy(path);
    cairo_surface_flush(image.surface());
    return {std::move(image), drawn, left};
}
Path font_file() {
    const auto file = default_font_file();
    require(file.has_value(), "Find the application font next to the test");
    return *file;
}
Box center_box(Box b) {
    return {b.x + b.width / 2, b.y + b.height / 2, 0, 0};
}
bool same_box(Box a, Box b) {
    return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
}

// The file of the system sans-serif font, which is a font file of another family.
Path other_font_file() {
    FcPattern *pattern = FcNameParse(reinterpret_cast<const FcChar8 *>("sans-serif"));
    require(pattern != nullptr, "Make a fontconfig pattern");
    FcConfigSubstitute(nullptr, pattern, FcMatchPattern);
    FcDefaultSubstitute(pattern);
    FcResult result{};
    FcPattern *match = FcFontMatch(nullptr, pattern, &result);
    FcPatternDestroy(pattern);
    FcChar8 *file{}, *family{};
    std::string path, name;
    if (match && FcPatternGetString(match, FC_FILE, 0, &file) == FcResultMatch &&
        FcPatternGetString(match, FC_FAMILY, 0, &family) == FcResultMatch) {
        path = reinterpret_cast<const char *>(file);
        name = reinterpret_cast<const char *>(family);
    }
    if (match) {
        FcPatternDestroy(match);
    }
    require(!path.empty() && name != kApplicationFamily,
            "The system has a sans-serif font that is not Geist Mono");
    return path;
}
void font_tests() {
    const Renderer application(font_file());
    require(application.font_status().application &&
                application.font_status().family == kApplicationFamily &&
                application.font_status().reason.empty(),
            "The renderer loads Geist Mono from the font file");
    const linux_test::Tree tree("font");
    tree.write("not-a-font.ttf", "This is not a font\n");
    for (const auto &file :
         {tree.root() / "missing.ttf", tree.root() / "not-a-font.ttf", other_font_file()}) {
        Renderer fallback(file);
        const auto &status = fallback.font_status();
        require(!status.application && !status.family.empty() && !status.reason.empty(),
                "A font file that does not load gives the fallback with a reason");
        const auto item = find_case("valid");
        const auto size = bar_size(item, Edge::top, 1920, 1);
        const auto frame = draw(fallback, item, Edge::top, size);
        Renderer reference(font_file());
        const auto expected = draw(reference, item, Edge::top, size);
        for (const auto &core : fallback.layout().cores) {
            const auto c = center_box(core.label);
            require(frame.point(c.x, c.y) == expected.point(c.x, c.y),
                    "The fallback font changes no gauge color");
        }
    }
}
// The font file loads, and then it is removed before the first frame. Cairo cannot make the font
// (Pango writes warnings), and the frame fails.
void removed_font_tests() {
    const linux_test::Tree tree("removed-font");
    const auto copy = tree.root() / "GeistMono.ttf";
    std::filesystem::copy_file(font_file(), copy);
    Renderer renderer(copy);
    require(renderer.font_status().application, "The copy of the font file loads");
    std::filesystem::remove(copy);
    const auto item = find_case("valid");
    const auto size = bar_size(item, Edge::top, 1920, 1);
    bool drawn = true;
    (void)draw_on(renderer, item, Edge::top, size, {}, drawn);
    require(!drawn, "A font that Cairo cannot make fails the frame");
    // A text of the cache gets new fonts when the Pango context changes. After a good frame, the
    // font file is removed, and a frame with another transformation uses the cached texts.
    const auto cached_copy = tree.root() / "GeistMono-cached.ttf";
    std::filesystem::copy_file(font_file(), cached_copy);
    Renderer cached(cached_copy);
    (void)draw_on(cached, item, Edge::top, size, {}, drawn);
    require(drawn, "The first frame with the copy of the font file is good");
    std::filesystem::remove(cached_copy);
    (void)draw_on(
        cached, item, Edge::top, size, [](cairo_t *cairo) { cairo_scale(cairo, 2, 2); }, drawn);
    require(!drawn, "A cached text with a font that Cairo cannot make fails the frame");
}
// Makes a fontconfig configuration the current configuration of the process for the life of
// the object, and then the old configuration again, also after a failed check.
class CurrentFonts {
  public:
    explicit CurrentFonts(FcConfig *config) : previous_(FcConfigReference(nullptr)) {
        require(previous_ != nullptr && FcConfigSetCurrent(config), "Change the fontconfig setup");
    }
    ~CurrentFonts() {
        FcConfigSetCurrent(previous_);
        FcConfigDestroy(previous_);
    }
    CurrentFonts(const CurrentFonts &) = delete;
    CurrentFonts &operator=(const CurrentFonts &) = delete;

  private:
    FcConfig *previous_;
};
// The application font is missing and the system has no font: a fontconfig configuration in
// the test folder has no font folder.
void no_font_tests() {
    const linux_test::Tree tree("no-font");
    tree.write("fonts.conf", "<?xml version=\"1.0\"?>\n"
                             "<!DOCTYPE fontconfig SYSTEM \"urn:fontconfig:fonts.dtd\">\n"
                             "<fontconfig></fontconfig>\n");
    const std::unique_ptr<FcConfig, decltype(&FcConfigDestroy)> empty(FcConfigCreate(),
                                                                      &FcConfigDestroy);
    const auto file = tree.root() / "fonts.conf";
    require(empty && FcConfigParseAndLoad(empty.get(),
                                          reinterpret_cast<const FcChar8 *>(file.c_str()), FcTrue),
            "Load a fontconfig configuration with no font");
    const CurrentFonts fonts(empty.get());
    const auto missing = tree.root() / "missing.ttf";
    Renderer renderer(missing);
    const auto &status = renderer.font_status();
    require(!status.application && status.family.empty() &&
                status.reason.find(wide(missing.native())) != std::wstring::npos &&
                status.reason.find(L"no font") != std::wstring::npos,
            "No font gives an empty family and a reason with the font file");
    const auto item = find_case("valid");
    bool drawn = true;
    const auto image =
        draw_on(renderer, item, Edge::top, bar_size(item, Edge::top, 1920, 1), {}, drawn);
    require(!drawn && image.blank(), "No font makes draw return false and draw nothing");
    require(renderer.layout().cores.empty() && renderer.layout().blocks.empty() &&
                renderer.hit_test(10, 10) == 0,
            "No font leaves no layout");
    const auto size = bar_size(item, Edge::top, 1920, 1);
    const auto with_path = draw_on_path(renderer, item, size, size.bar);
    require(!with_path.drawn && !with_path.path, "No font leaves no path of the caller");
}
void layout_tests() {
    const auto item = find_case("valid");
    Renderer renderer(font_file());
    const auto size = bar_size(item, Edge::top, 1920, 1);
    const auto frame = draw(renderer, item, Edge::top, size);
    auto settings = item.settings;
    auto expected = make_snapshot_layout(size.bar.width, size.bar.height, Edge::top, item.snapshot,
                                         1, settings);
    snap_layout(expected, 96);
    const auto &layout = renderer.layout();
    require(layout.fits && layout.cores.size() == expected.cores.size() &&
                layout.blocks.size() == expected.blocks.size(),
            "The renderer uses the layout of the model");
    const auto now = render_time();
    for (std::size_t i = 0; i < layout.cores.size(); ++i) {
        const auto &core = layout.cores[i];
        require(same_box(core.label, expected.cores[i].label), "A core is at its model position");
        const auto metric = core_metric(core, item.snapshot, now, settings.interval_ms);
        const auto c = center_box(core.label);
        require(near(frame.point(c.x, c.y), pixel(heat_color(metric.value))),
                "A core has the heat color of its value");
        require(renderer.hit_test(c.x, c.y) == i + 1, "The hit test finds a core");
    }
    for (std::size_t index = 0; index < layout.blocks.size(); ++index) {
        const auto &block = layout.blocks[index];
        if (index > 0) {
            const auto c = center_box(block.bounds);
            require(renderer.hit_test(c.x, c.y) == layout.cores.size() + index + 1,
                    "The hit test finds a block");
        }
        for (std::size_t i = 0; i < block.types.size() && block.types[i] != Gauge::count; ++i) {
            const auto &meter = block.meters[i];
            require(same_box(meter, expected.blocks[index].meters[i]),
                    "A meter is at its model position");
            const auto gauge = block.types[i];
            const auto metric = presented_metric(
                aged_metric(block_metric(block, gauge, item.snapshot), now, settings.interval_ms));
            const auto fraction = graphic_fraction(gauge, metric);
            const auto palette = gauge_palette(gauge);
            const auto y = meter.y + meter.height / 2;
            // Each meter fills from the left on a horizontal bar.
            if (fraction > 0.1) {
                const auto hue = gauge == Gauge::gpu_decode
                                     ? palette.hue
                                     : tone(palette.track, palette.hue, fraction);
                require(near(frame.point(meter.x + meter.width * fraction / 2, y), pixel(hue)),
                        "The filled part of a meter has the tone of its value");
            }
            if (fraction < 0.9) {
                require(near(frame.point(meter.x + meter.width * (1 + fraction) / 2, y),
                             pixel(palette.track)),
                        "The empty part of a meter has the track color");
            }
        }
    }
    require(renderer.hit_test(-1, -1) == 0, "The hit test finds nothing outside the bar");
    require(frame.at(0, 0) == pixel(kBorder) && frame.at(0, frame.height() - 1) == pixel(kBorder),
            "A horizontal bar has a border line at the top and at the bottom");
}
// The bar gives Renderer::layout() to metric_tooltip. The text must be the text of the model
// layout, on each gauge and between two blocks.
void tooltip_tests() {
    const auto item = find_case("two-disks");
    Renderer renderer(font_file());
    const auto size = bar_size(item, Edge::top, 1920, 1);
    (void)draw(renderer, item, Edge::top, size);
    auto expected = make_snapshot_layout(size.bar.width, size.bar.height, Edge::top, item.snapshot,
                                         1, item.settings);
    snap_layout(expected, 96);
    const auto text = [&](const Layout &layout, Box at) {
        return metric_tooltip(layout, at.x, at.y, item.snapshot, item.settings, render_time(),
                              CpuSource::proc_stat);
    };
    std::vector<Box> gauges;
    for (const auto &core : expected.cores) {
        gauges.push_back(center_box(core.label));
        const auto tip = text(renderer.layout(), gauges.back());
        require(tip.contains(L"/proc/stat") && !tip.contains(L"% Processor Time"),
                "Linux CPU tiles identify the sampled procfs counter");
    }
    for (const auto &block : expected.blocks) {
        gauges.push_back(center_box(block.icon));
        gauges.push_back(center_box(block.graphic));
    }
    for (std::size_t i = 1; i < expected.blocks.size(); ++i) {
        const auto &left = expected.blocks[i - 1].bounds;
        const auto &right = expected.blocks[i].bounds;
        const Box space{(left.x + left.width + right.x) / 2, left.y + left.height / 2};
        const auto hint = text(expected, space);
        require(renderer.hit_test(space.x, space.y) == 0 && text(renderer.layout(), space) == hint,
                "The tooltip between two blocks is the text of the model");
        for (const auto &gauge : gauges) {
            const auto details = text(expected, gauge);
            require(renderer.hit_test(gauge.x, gauge.y) != 0 && details != hint &&
                        text(renderer.layout(), gauge) == details,
                    "The tooltip on a gauge is the text of the model");
        }
    }
}
// A logical point on the line from the top left to the bottom right of a status mark, or on
// the line from the bottom left to the top right, at 1/8 of the width.
struct MarkPoints {
    Box main, anti, center;
};
MarkPoints mark_points(Box b, float unit) {
    const float x = b.x + unit + (b.width - 2 * unit) / 8;
    const float rise = (b.height - 2 * unit) / 8;
    return {{x, b.y + unit + rise, 0, 0}, {x, b.y + b.height - unit - rise, 0, 0}, center_box(b)};
}
// True when a pixel of the column at `p` (one pixel up to one pixel down) has the color of a
// status mark, which is the primary text color.
bool marked(const Image &frame, Box p, float scale) {
    const int x = static_cast<int>(std::floor(p.x * scale));
    const int y = static_cast<int>(std::floor(p.y * scale));
    const auto mark = pixel(kPrimary);
    for (int dy = -1; dy <= 1; ++dy) {
        if (distance(frame.at(x, y + dy), mark) < 120) {
            return true;
        }
    }
    return false;
}
void state_tests() {
    // The RAM meter is the tallest meter of a horizontal bar.
    struct Expected {
        std::string_view name;
        bool main, anti, center;
    };
    constexpr std::array<Expected, 6> states{{{"valid", false, false, false},
                                              {"warming-up", false, false, false},
                                              {"stale", false, false, true},
                                              {"unavailable", true, false, true},
                                              {"error", true, true, true},
                                              {"retained", false, false, false}}};
    for (const auto &state : states) {
        const auto item = find_case(state.name);
        Renderer renderer(font_file());
        const auto frame = draw(renderer, item, Edge::top, bar_size(item, Edge::top, 1920, 1));
        const auto &layout = renderer.layout();
        const auto ram = std::ranges::find(layout.blocks, 1U, &Layout::Block::kind);
        require(ram != layout.blocks.end(), "The bar has a RAM block");
        const auto meter = ram->meters[0];
        const float unit = layout.content_scale;
        require(meter.height - 2 * unit >= 8, "The RAM meter is tall enough for the marks");
        const auto points = mark_points(meter, unit);
        require(marked(frame, points.main, 1) == state.main &&
                    marked(frame, points.anti, 1) == state.anti &&
                    marked(frame, points.center, 1) == state.center,
                "Each state has its own mark at the known points");
        const auto track = pixel(gauge_palette(Gauge::ram).track);
        if (!state.anti) {
            const auto anti = frame.point(points.anti.x, points.anti.y);
            const bool filled = state.name == "valid" || state.name == "retained";
            require(filled ? !near(anti, track) : near(anti, track),
                    "A valid meter has its fill and a meter without a value has its track");
        }
    }
    const auto valid = find_case("valid");
    const auto retained = find_case("retained");
    Renderer first(font_file()), second(font_file());
    const auto size = bar_size(valid, Edge::top, 1920, 1);
    require(draw(first, valid, Edge::top, size).same(draw(second, retained, Edge::top, size)),
            "A retained value draws as the valid value");
}
void glow_tests() {
    const auto valid = find_case("valid");
    const auto idle = find_case("warming-up");
    Renderer renderer(font_file());
    const auto size = bar_size(valid, Edge::top, 1920, 1);
    const auto hot = draw(renderer, valid, Edge::top, size);
    const auto layout = renderer.layout();
    const auto cold = draw(renderer, idle, Edge::top, size);
    const auto now = render_time();
    bool found{};
    for (const auto &core : layout.cores) {
        if (core_metric(core, valid.snapshot, now, valid.settings.interval_ms).value <= 85) {
            continue;
        }
        // The pixel left of the core is in the gap between two cores or in the margin.
        const auto y = core.label.y + core.label.height / 2;
        const auto x = core.label.x - 0.5F;
        found = true;
        require(hot.point(x, y) != pixel(kBackground), "A hot core has a glow around it");
        require(cold.point(x, y) == pixel(kBackground), "An idle core has no glow");
    }
    require(found, "The valid case has a core over 85%");
}
void hover_tests() {
    const auto item = find_case("hover");
    Renderer renderer(font_file());
    const auto size = bar_size(item, Edge::top, 1920, 1);
    const auto plain = draw(renderer, item, Edge::top, size, false, false);
    const auto shown = draw(renderer, item, Edge::top, size, false, true);
    require(!plain.same(shown), "The pointer shows the values over the graphics");
    for (int y = 0; y < plain.height(); ++y) {
        for (int x = 0; x < plain.width(); ++x) {
            const bool inside = std::ranges::any_of(renderer.layout().blocks, [&](const auto &b) {
                return x + 1 >= b.graphic.x && x <= b.graphic.x + b.graphic.width &&
                       y + 1 >= b.graphic.y && y <= b.graphic.y + b.graphic.height;
            });
            require(inside || plain.at(x, y) == shown.at(x, y),
                    "The values over the graphics stay in the graphic boxes");
        }
    }
}
void rotation_tests() {
    const auto item = find_case("valid");
    Renderer top_renderer(font_file()), left_renderer(font_file()), right_renderer(font_file());
    const auto top = draw(top_renderer, item, Edge::top, bar_size(item, Edge::top, 1920, 1));
    const auto left = draw(left_renderer, item, Edge::left, bar_size(item, Edge::left, 960, 1));
    const auto right = draw(right_renderer, item, Edge::right, bar_size(item, Edge::right, 960, 1));
    require(left.at(0, 0) == pixel(kBorder) && left.at(left.width() - 1, 0) == pixel(kBorder),
            "A vertical bar has a border line at the left and at the right");
    const auto &blocks = top_renderer.layout().blocks;
    require(left_renderer.layout().fits && right_renderer.layout().fits &&
                left_renderer.layout().blocks.size() == blocks.size() &&
                right_renderer.layout().blocks.size() == blocks.size(),
            "The vertical bars have the blocks of the top bar");
    const auto now = render_time();
    for (const auto &block : left_renderer.layout().blocks) {
        for (std::size_t i = 0; i < block.types.size() && block.types[i] != Gauge::count; ++i) {
            const auto gauge = block.types[i];
            const auto fraction = graphic_fraction(
                gauge, presented_metric(aged_metric(block_metric(block, gauge, item.snapshot), now,
                                                    item.settings.interval_ms)));
            if (fraction < 0.1 || fraction > 0.9) {
                continue;
            }
            // A meter of a vertical bar fills from the bottom.
            const auto &meter = block.meters[i];
            const auto x = meter.x + meter.width / 2;
            const auto palette = gauge_palette(gauge);
            require(!near(left.point(x, meter.y + meter.height * (1 - fraction / 2)),
                          pixel(palette.track)) &&
                        near(left.point(x, meter.y + meter.height * (1 - fraction) / 2),
                             pixel(palette.track)),
                    "A meter of a vertical bar fills from the bottom");
        }
    }
    for (std::size_t i = 0; i < blocks.size(); ++i) {
        const auto along = top.ink(blocks[i].readout);
        const auto box = left_renderer.layout().blocks[i].readout;
        const auto up = left.ink(box);
        const auto down = right.ink(right_renderer.layout().blocks[i].readout);
        require(along.count > 0 && up.count > 0 && down.count > 0, "Each readout has text");
        require(along.width() > along.height(), "The text of a horizontal bar runs across");
        require(up.height() > up.width() && down.height() > down.width(),
                "The text of a vertical bar runs along the bar");
        // The left text reads from the bottom to the top, the right text from the top to the
        // bottom: each is the other turned through 180 degrees in the same box.
        const int w = static_cast<int>(std::lround(box.width));
        const int h = static_cast<int>(std::lround(box.height));
        require(std::abs(down.left - (w - 1 - up.right)) <= 2 &&
                    std::abs(down.top - (h - 1 - up.bottom)) <= 2 &&
                    std::abs(down.width() - up.width()) <= 2 &&
                    std::abs(down.height() - up.height()) <= 2,
                "The left text is the right text turned through 180 degrees");
        require(std::abs(up.height() - along.width()) <= 2,
                "The text of a vertical bar is the text of a horizontal bar turned");
    }
}
void scale_tests() {
    const auto item = find_case("valid");
    Renderer one(font_file()), two(font_file());
    const auto single = draw(one, item, Edge::top, bar_size(item, Edge::top, 1920, 1));
    const auto twice = draw(two, item, Edge::top, bar_size(item, Edge::top, 1920, 2));
    require(twice.width() == 2 * single.width() && twice.height() == 2 * single.height(),
            "Scale 2 gives two times the pixels in each direction");
    const auto &cores = one.layout().cores;
    require(two.layout().cores.size() == cores.size(), "Both scales have the same cores");
    for (std::size_t i = 0; i < cores.size(); ++i) {
        const auto a = center_box(cores[i].label);
        const auto b = center_box(two.layout().cores[i].label);
        require(std::abs(a.x - b.x) <= 0.5F && std::abs(a.y - b.y) <= 0.5F,
                "A core has the same logical position at both scales");
        require(near(single.point(a.x, a.y), twice.point(b.x, b.y)),
                "A core has the same color at both scales");
    }
    require(twice.at(0, 0) == pixel(kBorder) && twice.at(1, 1) != pixel(kBorder),
            "The border is one device pixel at scale 2");
    const auto ink_one = single.ink({0, 1, 1920, 58});
    const auto ink_two = twice.ink({0, 1, 1920, 58});
    const double ratio = static_cast<double>(ink_two.count) / static_cast<double>(ink_one.count);
    require(ratio > 3.6 && ratio < 4.4, "Scale 2 gives four times the drawn pixels");
    // The renderer also draws at a scale that is not whole. The size starts from whole pixels:
    // 92 pixels at scale 1.5 are 61.33 DIPs, and the far border is the last whole pixel.
    const auto pixels = [](int width, int height) {
        return SurfaceSize{
            width,
            height,
            {static_cast<float>(width) / 1.5F, static_cast<float>(height) / 1.5F, 1.5F, 1}};
    };
    Renderer fraction(font_file());
    const auto horizontal_bar = draw(fraction, item, Edge::top, pixels(2880, 92));
    const int bottom = horizontal_bar.height() - 1;
    require(horizontal_bar.at(1, bottom) == pixel(kBorder) &&
                horizontal_bar.at(1, bottom - 1) == pixel(kBackground),
            "The far border is one whole device pixel at scale 1.5");
    const auto vertical_bar = draw(fraction, item, Edge::right, pixels(92, 1440));
    const int right = vertical_bar.width() - 1;
    require(vertical_bar.at(right, 1) == pixel(kBorder) &&
                vertical_bar.at(right - 1, 1) == pixel(kBackground),
            "The far border is one whole device pixel at scale 1.5");
}
// The render tool refuses a surface over the size limit, and the limit is the one of Cairo.
void surface_limit_tests() {
    constexpr int largest = linux_test::kMaximumSurfacePixels;
    const auto at_limit = linux_test::surface_size(largest, 60, 1);
    const auto too_wide = linux_test::surface_size(8192, 60, 4);
    const auto too_tall = linux_test::surface_size(60, 8192, 4);
    require(at_limit.width == largest && linux_test::cairo_can_make(at_limit),
            "A side of 32767 pixels is accepted");
    require(too_wide.width == largest + 1 && !linux_test::cairo_can_make(too_wide) &&
                too_tall.height == largest + 1 && !linux_test::cairo_can_make(too_tall),
            "A side over 32767 pixels is refused");
    const auto status = [](int width, int height) {
        cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height);
        const auto result = cairo_surface_status(surface);
        cairo_surface_destroy(surface);
        return result;
    };
    require(status(largest, 1) == CAIRO_STATUS_SUCCESS &&
                status(largest + 1, 1) != CAIRO_STATUS_SUCCESS &&
                status(1, largest + 1) != CAIRO_STATUS_SUCCESS,
            "Cairo makes a surface of 32767 pixels and no larger one");
}
// The size of the render tool is in whole DIPs, and the pixels are the DIPs times the scale.
void thickness_tests() {
    const auto item = find_case("valid");
    const auto fitted = linux_test::surface_size(1920, 61, 3);
    require(fitted.width == 5760 && fitted.height == 183 && fitted.bar.width == 1920 &&
                fitted.bar.height == 61 && fitted.bar.device_scale == 3,
            "The pixel size is the size in DIPs times the scale");
    auto settings = item.settings;
    settings.edge = Edge::top;
    const auto minimum = minimum_thickness(1920, static_cast<float>(kMaximumThicknessDips),
                                           Edge::top, item.snapshot.processors, 1, settings,
                                           disk_widget_count(item.snapshot.disks, settings));
    require(linux_test::case_thickness(item, Edge::top, 1920, 1) ==
                    static_cast<int>(std::ceil(minimum)) &&
                linux_test::case_thickness(item, Edge::top, 1920, 61) == 61,
            "A thickness under the minimum gives the minimum of the model in whole DIPs");
}
// The render tool takes whole numbers only, in their ranges.
void argument_tests() {
    using linux_test::parse_whole;
    require(parse_whole("1", 1, 16384) == 1 && parse_whole("16384", 1, 16384) == 16384 &&
                parse_whole("0", 0, 16384) == 0 && parse_whole("4", 1, 4) == 4,
            "A whole number in its range is accepted");
    for (const std::string_view text :
         {"1.5", "2.0", "1e2", "+3", "-1", " 3", "3 ", "", "0x2", "0", "5"}) {
        require(!parse_whole(text, 1, 4),
                "A fraction, a sign, a space or a number outside its range is refused");
    }
    for (const std::string_view text : {"60.5", "16385", "99999999999"}) {
        require(!parse_whole(text, 0, 16384),
                "A fraction, a sign, a space or a number outside its range is refused");
    }
}
// A frame that fails leaves no layout, on each path: a context in an error state, a target that
// fails in the painting, and an exception. A good frame comes before each failed frame.
void failed_layout_tests() {
    const auto item = find_case("valid");
    const auto size = bar_size(item, Edge::top, 1920, 1);
    Renderer renderer(font_file());
    (void)draw(renderer, item, Edge::top, size);
    const auto point = center_box(renderer.layout().blocks.front().bounds);
    require(renderer.hit_test(point.x, point.y) != 0, "A good frame has a layout for the hit test");
    const auto empty = [&] {
        return renderer.layout().cores.empty() && renderer.layout().blocks.empty() &&
               renderer.hit_test(point.x, point.y) == 0;
    };
    bool drawn = true;
    // A restore with no save puts the context into an error state before the call.
    (void)draw_on(
        renderer, item, Edge::top, size, [](cairo_t *cairo) { cairo_restore(cairo); }, drawn);
    require(!drawn && empty(), "A context in an error state leaves no layout");
    (void)draw(renderer, item, Edge::top, size);
    drawn = true;
    // A finished surface fails at the first paint.
    (void)draw_on(
        renderer, item, Edge::top, size,
        [](cairo_t *cairo) { cairo_surface_finish(cairo_get_target(cairo)); }, drawn);
    require(!drawn && empty(), "A target that fails in the painting leaves no layout");
    (void)draw(renderer, item, Edge::top, size);
    // Scale 2 needs new glow masks, and the first of them fails.
    mask_failures.arm(0);
    drawn = true;
    (void)draw_on(renderer, item, Edge::top, bar_size(item, Edge::top, 1920, 2), {}, drawn);
    const bool used = mask_failures.calls() > 0;
    mask_failures.disarm();
    require(used && !drawn && empty(), "A frame that fails with an exception leaves no layout");
}
// draw() refuses a size outside the ranges of the model (BarSize): it draws nothing and leaves
// no layout and no path. The ends of the ranges are accepted.
void size_tests() {
    const auto item = find_case("valid");
    const auto good = bar_size(item, Edge::top, 1920, 1);
    Renderer renderer(font_file());
    const auto expected = draw(renderer, item, Edge::top, good);
    struct Range {
        float BarSize::*field;
        float lowest, highest;
    };
    constexpr std::array<Range, 4> ranges{{{&BarSize::width, 1, 100000},
                                           {&BarSize::height, 1, 100000},
                                           {&BarSize::device_scale, 0.5F, 10},
                                           {&BarSize::text_scale, 1, 2.25F}}};
    constexpr float infinity = std::numeric_limits<float>::infinity();
    for (const auto &range : ranges) {
        for (const float value :
             {std::numeric_limits<float>::quiet_NaN(), infinity, -infinity, 0.0F, -1.0F,
              std::nextafter(range.lowest, 0.0F), std::nextafter(range.highest, infinity)}) {
            auto bar = good.bar;
            bar.*range.field = value;
            const auto refused = draw_on_path(renderer, item, good, bar);
            require(!refused.drawn && refused.image.blank() && !refused.path &&
                        renderer.layout().cores.empty(),
                    "A size outside the ranges of the model draws nothing");
        }
        for (const float value : {range.lowest, range.highest}) {
            auto bar = good.bar;
            bar.*range.field = value;
            require(draw_on_path(renderer, item, good, bar).drawn,
                    "The ends of the ranges of the model are accepted");
        }
    }
    require(draw(renderer, item, Edge::top, good).same(expected),
            "The frame after a refused size is complete");
}
// Two layouts with the same model positions of the cores and the blocks.
bool same_layout(const Layout &a, const Layout &b) {
    return a.fits == b.fits && a.content_scale == b.content_scale &&
           std::ranges::equal(
               a.cores, b.cores,
               [](const auto &x, const auto &y) { return same_box(x.label, y.label); }) &&
           std::ranges::equal(a.blocks, b.blocks, [](const auto &x, const auto &y) {
               return same_box(x.bounds, y.bounds);
           });
}
// Each call of a replaced Cairo function in a frame of the valid case fails one time: one call
// in each run, on a new renderer. Most failures fail the frame: draw() returns false and leaves no
// layout and no path. A font that fails after a text of a readout was drawn leaves a current
// point of the frame, which draw() removes. Pango also makes font options that the frame does not
// need; when such a call fails, the frame is the good frame. After each failure, the next frame
// is the frame of a new renderer: the same pixels, the same layout and no path. Each function has
// a call that fails the frame.
void failure_tests() {
    const auto item = find_case("valid");
    const auto size = bar_size(item, Edge::top, 1920, 1);
    Renderer reference(font_file());
    const auto expected = draw_on_path(reference, item, size, size.bar);
    require(expected.drawn && !expected.path, "A good frame leaves no path");
    const auto good = [&](const Renderer &renderer, const PathFrame &frame) {
        return frame.drawn && !frame.path && frame.image.same(expected.image) &&
               same_layout(renderer.layout(), reference.layout());
    };
    struct Function {
        FailurePoint *failure;
        const char *name;
    };
    const std::array<Function, 3> functions{{{&mask_failures, "cairo_image_surface_create (A8)"},
                                             {&option_failures, "cairo_font_options_create"},
                                             {&font_failures, "cairo_scaled_font_create"}}};
    for (const auto &[point, name] : functions) {
        FailurePoint &failure = *point;
        int calls{};
        int failed_frames{};
        // The calls whose failure gives the good frame.
        std::string not_needed;
        {
            Renderer counted(font_file());
            failure.arm(-1);
            require(draw_on_path(counted, item, size, size.bar).drawn,
                    "The renderer draws the case");
            calls = failure.calls();
        }
        for (int call = 0; call < calls; ++call) {
            Renderer renderer(font_file());
            failure.arm(call);
            const auto frame = draw_on_path(renderer, item, size, size.bar);
            const bool reached = failure.calls() > call;
            failure.disarm();
            require(reached, "The selected call comes in the frame");
            if (frame.drawn) {
                require(good(renderer, frame), "A failed call that the frame does not need gives "
                                               "the good frame");
                not_needed += std::format(" {}", call);
            } else {
                ++failed_frames;
                require(renderer.layout().cores.empty() && renderer.layout().blocks.empty(),
                        "A failed frame leaves no layout");
                require(!frame.path, "A failed frame leaves no path");
            }
            require(good(renderer, draw_on_path(renderer, item, size, size.bar)),
                    "The frame after a failed call is the frame of a new renderer");
        }
        require(failed_frames > 0, "A call that fails one time fails the frame");
        // The calls are numbered from 0 in the order of the frame.
        std::cout << std::format("{}: {} calls in the frame, {} fail it; calls not needed:{}\n",
                                 name, calls, failed_frames,
                                 not_needed.empty() ? " none" : not_needed);
    }
}
// A Cairo state of the caller, other than the transformation and the clip, does not change the
// frame. The caller gets its state again, with no path and no current point.
void caller_state_tests() {
    for (const auto *name : {"valid", "stale", "error"}) {
        const auto item = find_case(name);
        const auto size = bar_size(item, Edge::top, 1920, 1);
        Renderer clean(font_file()), changed(font_file());
        const auto expected = draw(clean, item, Edge::top, size);
        const auto prepare = [](cairo_t *cairo) {
            cairo_set_operator(cairo, CAIRO_OPERATOR_XOR);
            cairo_set_source_rgb(cairo, 1, 0, 1);
            cairo_set_line_width(cairo, 7);
            cairo_set_line_cap(cairo, CAIRO_LINE_CAP_SQUARE);
            cairo_set_line_join(cairo, CAIRO_LINE_JOIN_BEVEL);
            cairo_set_miter_limit(cairo, 1);
            constexpr std::array<double, 2> dashes{1, 3};
            cairo_set_dash(cairo, dashes.data(), static_cast<int>(dashes.size()), 0.5);
            cairo_set_fill_rule(cairo, CAIRO_FILL_RULE_EVEN_ODD);
            cairo_set_antialias(cairo, CAIRO_ANTIALIAS_NONE);
            cairo_set_tolerance(cairo, 5);
#if CAIRO_VERSION >= CAIRO_VERSION_ENCODE(1, 18, 0)
            cairo_set_hairline(cairo, 1);
#endif
            cairo_font_options_t *options = cairo_font_options_create();
            cairo_font_options_set_antialias(options, CAIRO_ANTIALIAS_NONE);
            cairo_font_options_set_hint_style(options, CAIRO_HINT_STYLE_FULL);
            cairo_font_options_set_hint_metrics(options, CAIRO_HINT_METRICS_ON);
            cairo_set_font_options(cairo, options);
            cairo_font_options_destroy(options);
            cairo_set_font_size(cairo, 30);
            cairo_rectangle(cairo, 0, 0, 1920, 60);
            cairo_move_to(cairo, 5, 5);
        };
        bool drawn{};
        const auto frame = draw_on(changed, item, Edge::top, size, prepare, drawn);
        require(drawn && frame.same(expected),
                "The Cairo state of the caller does not change the frame");
    }
    const auto item = find_case("valid");
    const auto size = bar_size(item, Edge::top, 1920, 1);
    auto [image, fitted] = target(size);
    const std::unique_ptr<cairo_t, ContextDeleter> cairo(cairo_create(image.surface()));
    cairo_set_operator(cairo.get(), CAIRO_OPERATOR_XOR);
    cairo_set_line_width(cairo.get(), 7);
    cairo_set_fill_rule(cairo.get(), CAIRO_FILL_RULE_EVEN_ODD);
    cairo_set_antialias(cairo.get(), CAIRO_ANTIALIAS_NONE);
    cairo_rectangle(cairo.get(), 0, 0, 10, 10);
    Renderer renderer(font_file());
    require(renderer.draw(cairo.get(), fitted, item.snapshot, item.settings, Edge::top, false,
                          false, render_time()) &&
                cairo_get_operator(cairo.get()) == CAIRO_OPERATOR_XOR &&
                cairo_get_line_width(cairo.get()) == 7 &&
                cairo_get_fill_rule(cairo.get()) == CAIRO_FILL_RULE_EVEN_ODD &&
                cairo_get_antialias(cairo.get()) == CAIRO_ANTIALIAS_NONE &&
                !cairo_has_current_point(cairo.get()),
            "The caller gets its state again with an empty path");
}
void edge_case_tests() {
    const auto item = find_case("valid");
    Renderer renderer(font_file());
    const auto size = bar_size(item, Edge::top, 1920, 1);
    const auto marked = draw(renderer, item, Edge::top, size, true);
    const float scale = renderer.layout().content_scale;
    require(near(marked.point(4 * scale, 4 * scale), pixel(rgb(0xF2B840))),
            "A fallback monitor has the mark at the top left");
    const auto small = draw(renderer, item, Edge::top, linux_test::surface_size(200, 40, 1));
    require(!renderer.layout().fits && renderer.hit_test(100, 20) == 0,
            "A bar that is too small has no layout");
    require(small.ink({0, 1, 200, 38}).count > 0, "A bar that is too small shows a text");
    const std::unique_ptr<cairo_surface_t, SurfaceDeleter> broken(
        cairo_image_surface_create(CAIRO_FORMAT_ARGB32, -1, -1));
    const std::unique_ptr<cairo_t, ContextDeleter> cairo(cairo_create(broken.get()));
    require(!renderer.draw(cairo.get(), size.bar, item.snapshot, item.settings, Edge::top, false,
                           false, render_time()),
            "A Cairo context in an error state gives false");
    require(!renderer.draw(nullptr, size.bar, item.snapshot, item.settings, Edge::top, false, false,
                           render_time()),
            "No Cairo context gives false");
}
// The private font configuration has only Geist Mono, so it has no fallback font for a
// character that Geist Mono does not have. Each text that the renderer can draw for the cases
// must have a glyph for each character.
void glyph_tests() {
    const FontMap fonts(font_file());
    require(fonts.status().application, "Load the application font");
    PangoContext *context = pango_font_map_create_context(fonts.get());
    PangoLayout *layout = pango_layout_new(context);
    PangoFontDescription *description = pango_font_description_new();
    pango_font_description_set_family(description, kApplicationFamily);
    pango_font_description_set_absolute_size(description, 11.0 * PANGO_SCALE);
    pango_layout_set_font_description(layout, description);
    pango_font_description_free(description);
    const auto check = [layout](const std::wstring &value) {
        const auto text = utf8(value);
        pango_layout_set_text(layout, text.c_str(), static_cast<int>(text.size()));
        require(pango_layout_get_unknown_glyphs_count(layout) == 0,
                "Geist Mono has each character of the texts of the bar");
    };
    const auto now = render_time();
    for (const auto &item : render_cases()) {
        const auto &settings = item.settings;
        Renderer renderer(font_file());
        (void)draw(renderer, item, Edge::top, bar_size(item, Edge::top, 1920, 1));
        std::vector<std::wstring> texts{cpu_summary(item.snapshot, settings, now),
                                        ram_summary(item.snapshot, now, settings.interval_ms),
                                        ram_capacity_text(item.snapshot, now, settings.interval_ms),
                                        L"Layout needs more space — open Settings", L"\u2026"};
        for (const auto &block : renderer.layout().blocks) {
            const auto readout =
                component_readout(block.kind, block.disk, item.snapshot, settings, now);
            texts.push_back(readout.primary.text);
            texts.push_back(readout.secondary[0].text);
            texts.push_back(readout.secondary[1].text);
            for (const auto gauge : block.types) {
                if (gauge != Gauge::count) {
                    texts.push_back(compact_value(aged_metric(
                        block_metric(block, gauge, item.snapshot), now, settings.interval_ms)));
                }
            }
            if (const auto *temperature = block_temperature(block, item.snapshot)) {
                const auto value = presented_metric(temperature->metric).value;
                texts.push_back(std::format(L"{}\u00B0C", static_cast<int>(std::round(value))));
            }
        }
        for (const auto &text : texts) {
            check(text);
        }
    }
    g_object_unref(layout);
    g_object_unref(context);
}
void case_tests() {
    // Each case draws on each edge at both scales. The render tool writes the same frames.
    for (const auto &item : render_cases()) {
        Renderer renderer(font_file());
        for (const auto edge : {Edge::top, Edge::bottom, Edge::left, Edge::right}) {
            for (const int scale : {1, 2}) {
                const int length = horizontal(edge) ? 1920 : 960;
                (void)draw(renderer, item, edge, bar_size(item, edge, length, scale));
                require(renderer.layout().fits, "Each case fits on each edge");
            }
        }
    }
}
// Each C++ allocation of an entry point fails one time (allocation_failure.hpp). The
// constructor gives an exception or the renderer of a call with no failure, and the renderer
// releases each fontconfig configuration that it holds: the count of the configurations does
// not change. draw() gives false or the good frame. A frame that fails leaves no layout and no
// path, and the next frame is the frame of a new renderer: the same pixels, the same layout and
// no path. Each run of draw() has a new renderer.
void allocation_tests() {
    using linux_test::Ending;
    using linux_test::sweep;
    std::optional<Result<Path>> found;
    sweep(
        "default_font_file",
        [&] {
            found.emplace(default_font_file());
            return found->has_value();
        },
        [&](bool, Ending ending) {
            require(ending != Ending::success || **found == font_file(),
                    "A good default_font_file gives the font file next to the test");
            found.reset();
        });

    const auto application = font_file();
    const linux_test::Tree tree("allocation");
    const auto missing = tree.root() / "missing.ttf";
    for (const bool loads : {true, false}) {
        const auto &file = loads ? application : missing;
        long held{};
        sweep(
            loads ? "Renderer (application font)" : "Renderer (missing font file)",
            [&] {
                held = configurations.load();
                const Renderer renderer(file);
                const auto &status = renderer.font_status();
                return status.application == loads && !status.family.empty();
            },
            [&](bool, Ending) {
                require(configurations.load() == held,
                        "A renderer releases its fontconfig configurations, also after a failed "
                        "allocation");
            });
    }

    const auto item = find_case("valid");
    const auto size = bar_size(item, Edge::top, 1920, 1);
    Renderer reference(application);
    const auto expected = draw_on_path(reference, item, size, size.bar);
    require(expected.drawn && !expected.path, "A good frame leaves no path");
    // Each run draws with a new renderer on a new image, on a context with a path and a current
    // point of the caller, as draw_on_path() does.
    std::optional<Renderer> renderer;
    std::optional<Image> image;
    std::unique_ptr<cairo_t, ContextDeleter> cairo;
    const auto prepare = [&] {
        cairo.reset();
        image.reset();
        renderer.emplace(application);
        image.emplace(target(size).image);
        cairo.reset(cairo_create(image->surface()));
        cairo_rectangle(cairo.get(), 0, 0, 10, 10);
        cairo_move_to(cairo.get(), 5, 5);
    };
    prepare();
    const auto now = render_time();
    sweep(
        "Renderer::draw (valid)",
        [&] {
            return renderer->draw(cairo.get(), size.bar, item.snapshot, item.settings, Edge::top,
                                  false, item.hover, now);
        },
        [&](bool, Ending ending) {
            cairo_path_t *path = cairo_copy_path(cairo.get());
            const bool left = path->num_data != 0 || cairo_has_current_point(cairo.get());
            cairo_path_destroy(path);
            cairo_surface_flush(image->surface());
            const auto &layout = renderer->layout();
            if (ending == Ending::success) {
                require(!left && image->same(expected.image) &&
                            same_layout(layout, reference.layout()),
                        "A failed allocation that the frame does not need gives the good frame");
            } else {
                require(!left && layout.cores.empty() && layout.blocks.empty(),
                        "A failed allocation makes draw return false with no layout and no path");
            }
            const auto next = draw_on_path(*renderer, item, size, size.bar);
            require(next.drawn && !next.path && next.image.same(expected.image) &&
                        same_layout(renderer->layout(), reference.layout()),
                    "The frame after a failed allocation is the frame of a new renderer");
            prepare();
        });

    const auto core = center_box(reference.layout().cores.front().label);
    sweep(
        "Renderer::hit_test", [&] { return reference.hit_test(core.x, core.y) == 1; },
        [](bool, Ending) {});
}
} // namespace

void run_linux_renderer_tests() {
    font_tests();
    no_font_tests();
    removed_font_tests();
    layout_tests();
    tooltip_tests();
    state_tests();
    glow_tests();
    hover_tests();
    rotation_tests();
    scale_tests();
    surface_limit_tests();
    thickness_tests();
    argument_tests();
    failure_tests();
    failed_layout_tests();
    size_tests();
    caller_state_tests();
    edge_case_tests();
    glyph_tests();
    case_tests();
    allocation_tests();
}
#endif
