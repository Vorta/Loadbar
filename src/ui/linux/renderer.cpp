// Linux only. The guard leaves an empty translation unit for the Windows clang-tidy target,
// which reads every .cpp file under src/ and tests/ with Windows flags.
#if defined(__linux__)
#include "ui/linux/renderer.hpp"

#include "model/geometry.hpp"
#include "model/strip_style.hpp"
#include "model/temperature.hpp"

#include <cairo.h>
#include <pango/pangocairo.h>
#include <pango/pangofc-fontmap.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <format>
#include <numbers>
#include <span>

namespace loadbar::linux_os {
namespace {
// The text cache can grow by the texts of one frame above this size before a frame clears it.
constexpr std::size_t kTextCacheSize = 256;
// The bounds of the glow cache of the Windows renderer: 32 masks and 16 MiB.
constexpr std::size_t kGlowCount = 32;
constexpr std::size_t kGlowBudget = std::size_t{16} * 1024 * 1024;
// The inactive color of a logical processor without a valid value (Windows: inactive_).
constexpr Color kInactive = rgb(0x1A2129);

// A failure of a Cairo or Pango object that is not the target, for example a glow mask. The
// status of the target does not show it, so draw() catches it and returns false.
struct FrameFailure {};

// Gives the path, the operator, the line width, cap, join and miter limit, the dash, the fill
// rule, the antialias, the tolerance and the hairline the values of a new Cairo context. The
// frame sets the source before each use. The transformation and the clip of the caller stay. The
// font options and the font of the context have no effect: Pango sets its own font, with its own
// options, for each text.
void reset_state(cairo_t *cairo) {
    cairo_new_path(cairo);
    cairo_set_operator(cairo, CAIRO_OPERATOR_OVER);
    cairo_set_line_width(cairo, 2.0);
    cairo_set_line_cap(cairo, CAIRO_LINE_CAP_BUTT);
    cairo_set_line_join(cairo, CAIRO_LINE_JOIN_MITER);
    cairo_set_miter_limit(cairo, 10.0);
    cairo_set_dash(cairo, nullptr, 0, 0);
    cairo_set_fill_rule(cairo, CAIRO_FILL_RULE_WINDING);
    cairo_set_antialias(cairo, CAIRO_ANTIALIAS_DEFAULT);
    cairo_set_tolerance(cairo, 0.1);
#if CAIRO_VERSION >= CAIRO_VERSION_ENCODE(1, 18, 0)
    // Cairo 1.18 added hairlines. An older Cairo has no such state.
    cairo_set_hairline(cairo, 0);
#endif
}

// Saves the Cairo state and restores it at the end of the scope, also after an exception.
class Saved {
  public:
    explicit Saved(cairo_t *cairo) noexcept : cairo_(cairo) {
        cairo_save(cairo_);
    }
    ~Saved() {
        cairo_restore(cairo_);
    }
    Saved(const Saved &) = delete;
    Saved &operator=(const Saved &) = delete;

  private:
    cairo_t *cairo_;
};
void source(cairo_t *cairo, Color color) {
    cairo_set_source_rgba(cairo, color.r, color.g, color.b, color.a);
}
void rectangle(cairo_t *cairo, Box b) {
    cairo_rectangle(cairo, b.x, b.y, b.width, b.height);
}
// A rounded rectangle. As in Direct2D, the radius is at most half of the shorter side.
void rounded(cairo_t *cairo, Box b, double radius) {
    const double r = std::clamp(radius, 0.0, std::min<double>(b.width, b.height) / 2);
    if (r <= 0) {
        rectangle(cairo, b);
        return;
    }
    constexpr double quarter = std::numbers::pi / 2;
    const double right = b.x + b.width, bottom = b.y + b.height;
    cairo_new_sub_path(cairo);
    cairo_arc(cairo, right - r, b.y + r, r, -quarter, 0);
    cairo_arc(cairo, right - r, bottom - r, r, 0, quarter);
    cairo_arc(cairo, b.x + r, bottom - r, r, quarter, 2 * quarter);
    cairo_arc(cairo, b.x + r, b.y + r, r, 2 * quarter, 3 * quarter);
    cairo_close_path(cairo);
}
// The transform of the text in a readout or overlay box on a left or right edge, as
// OverlayTransform of the Windows renderer: the text runs along the bar.
void rotate(cairo_t *cairo, Box b, Edge edge) {
    cairo_matrix_t matrix;
    if (edge == Edge::right) {
        cairo_matrix_init(&matrix, 0, 1, -1, 0, b.x + b.width, b.y);
    } else if (edge == Edge::left) {
        cairo_matrix_init(&matrix, 0, -1, 1, 0, b.x, b.y + b.height);
    } else {
        return;
    }
    cairo_transform(cairo, &matrix);
}
// The icon paths of the Windows renderer, in a 16 x 16 box.
void icon_path(cairo_t *cairo, unsigned kind) {
    const auto box = [&](double x, double y, double w, double h, double r) {
        rounded(cairo,
                {static_cast<float>(x), static_cast<float>(y), static_cast<float>(w),
                 static_cast<float>(h)},
                r);
    };
    const auto circle = [&](double x, double y, double r) {
        cairo_new_sub_path(cairo);
        cairo_arc(cairo, x, y, r, 0, 2 * std::numbers::pi);
    };
    const auto line = [&](std::initializer_list<std::pair<double, double>> points,
                          bool closed = false) {
        cairo_move_to(cairo, points.begin()->first, points.begin()->second);
        for (auto it = std::next(points.begin()); it != points.end(); ++it) {
            cairo_line_to(cairo, it->first, it->second);
        }
        if (closed) {
            cairo_close_path(cairo);
        }
    };
    switch (kind) {
    case 0:
        box(4, 4, 8, 8, 1.5);
        box(6.5, 6.5, 3, 3, 0.5);
        for (const double p : {6.0, 10.0}) {
            line({{p, 1.8}, {p, 4}});
            line({{p, 12}, {p, 14.2}});
            line({{1.8, p}, {4, p}});
            line({{12, p}, {14.2, p}});
        }
        break;
    case 1:
        box(1.5, 4, 13, 6.5, 1);
        for (const double p : {4.2, 6.7, 9.3, 11.8}) {
            line({{p, 6.3}, {p, 8.3}});
        }
        for (const double p : {3.5, 6.0, 10.0, 12.5}) {
            line({{p, 10.5}, {p, 12.5}});
        }
        break;
    case 2:
        box(1.5, 3.5, 11, 8, 1);
        circle(6.5, 7.5, 2.2);
        line({{12.5, 5}, {14.5, 5}, {14.5, 10}, {12.5, 10}});
        line({{3.5, 11.5}, {3.5, 13.5}, {8.5, 13.5}, {8.5, 11.5}});
        break;
    case 3:
        box(1.5, 3, 13, 10, 2);
        line({{1.5, 9}, {14.5, 9}});
        break;
    default:
        line({{2.5, 3.5},
              {13.5, 3.5},
              {13.5, 10.5},
              {11, 10.5},
              {11, 12.5},
              {5, 12.5},
              {5, 10.5},
              {2.5, 10.5}},
             true);
        for (const double p : {5.5, 8.0, 10.5}) {
            line({{p, 5.5}, {p, 7}});
        }
        break;
    }
}
enum class Align : std::uint8_t { leading, center, trailing };
// True when Cairo made the font of each run of the text. The iteration lays out the text again
// when the Pango context changed. A font that Cairo cannot make, for example because its file
// was removed after the start, draws boxes, and the target shows no error.
bool fonts_made(PangoLayout *layout) {
    struct IterDeleter {
        void operator()(PangoLayoutIter *iter) const noexcept {
            pango_layout_iter_free(iter);
        }
    };
    const std::unique_ptr<PangoLayoutIter, IterDeleter> iter(pango_layout_get_iter(layout));
    bool made = true;
    do {
        if (const PangoLayoutRun *run = pango_layout_iter_get_run_readonly(iter.get())) {
            PangoFont *font = run->item->analysis.font;
            cairo_scaled_font_t *scaled =
                font && PANGO_IS_CAIRO_FONT(font)
                    ? pango_cairo_font_get_scaled_font(PANGO_CAIRO_FONT(font))
                    : nullptr;
            made = scaled && cairo_scaled_font_status(scaled) == CAIRO_STATUS_SUCCESS;
        }
    } while (made && pango_layout_iter_next_run(iter.get()));
    return made;
}
// True when each value of the size is in the range of the model: make_snapshot_layout() lays out
// a width and a height of 1 to 100000 DIPs with a text scale of 1 to 2.25, and snap_layout()
// snaps to the pixels of 48 to 960 DPI (a device scale of 0.5 to 10). NaN is in no range.
bool drawable(BarSize size) noexcept {
    const auto within = [](float value, float lowest, float highest) {
        return value >= lowest && value <= highest;
    };
    return within(size.width, 1, 100000) && within(size.height, 1, 100000) &&
           within(size.device_scale, 0.5F, 10) && within(size.text_scale, 1, 2.25F);
}
} // namespace
void Renderer::TextDeleter::operator()(PangoLayout *layout) const noexcept {
    g_object_unref(layout);
}
void Renderer::ContextDeleter::operator()(PangoContext *context) const noexcept {
    g_object_unref(context);
}
void Renderer::SurfaceDeleter::operator()(cairo_surface_t *surface) const noexcept {
    cairo_surface_destroy(surface);
}
Renderer::Renderer(const Path &font_file) : fonts_(font_file) {}
// The members go in the reverse order of their declaration: the texts, then the Pango context,
// then the font map.
Renderer::~Renderer() = default;
std::size_t Renderer::hit_test(float x, float y) const noexcept {
    const auto contains = [=](Box b) {
        return x >= b.x && y >= b.y && x < b.x + b.width && y < b.y + b.height;
    };
    for (std::size_t i = 0; i < layout_.cores.size(); ++i) {
        if (contains(layout_.cores[i].label)) {
            return i + 1;
        }
    }
    for (std::size_t i = 0; i < layout_.blocks.size(); ++i) {
        if (contains(layout_.blocks[i].bounds)) {
            return layout_.cores.size() + i + 1;
        }
    }
    return 0;
}
bool Renderer::draw(cairo_t *cairo, BarSize size, const Snapshot &snapshot,
                    const Settings &settings, Edge edge, bool fallback, bool hover,
                    Clock::time_point now) noexcept {
    bool drawn = false;
    if (cairo && cairo_status(cairo) == CAIRO_STATUS_SUCCESS && fonts_.get() && drawable(size)) {
        try {
            const Saved saved(cairo);
            // cairo_save keeps no path, so the path of the caller goes away here.
            reset_state(cairo);
            cairo_ = cairo;
            frame(size, snapshot, settings, edge, fallback, hover, now);
            drawn = true;
        } catch (...) {
        }
        cairo_ = nullptr;
    }
    if (cairo) {
        // Each call with a context comes here. cairo_restore keeps the path, so a frame that
        // fails can leave a path or a current point, and the early return leaves the path of the
        // caller. A context in an error state ignores this call and shows no path.
        cairo_new_path(cairo);
        drawn = drawn && cairo_status(cairo) == CAIRO_STATUS_SUCCESS;
    }
    if (!drawn) {
        // A call that returns false leaves no layout for the hit test.
        layout_ = {};
    }
    return drawn;
}
void Renderer::prepare_fonts(float content_scale, float temperature_size) {
    if (!context_) {
        struct OptionsDeleter {
            void operator()(cairo_font_options_t *options) const noexcept {
                cairo_font_options_destroy(options);
            }
        };
        const std::unique_ptr<cairo_font_options_t, OptionsDeleter> options(
            cairo_font_options_create());
        // Gray antialias with no hinting keeps the glyph positions independent of the scale.
        cairo_font_options_set_antialias(options.get(), CAIRO_ANTIALIAS_GRAY);
        cairo_font_options_set_hint_style(options.get(), CAIRO_HINT_STYLE_NONE);
        cairo_font_options_set_hint_metrics(options.get(), CAIRO_HINT_METRICS_OFF);
        std::unique_ptr<PangoContext, ContextDeleter> context(
            pango_font_map_create_context(fonts_.get()));
        // Pango keeps a copy of the options.
        pango_cairo_context_set_font_options(context.get(), options.get());
        pango_context_set_round_glyph_positions(context.get(), FALSE);
        // Cairo gives an error object in place of options that it cannot make, and Pango keeps
        // a copy of it. Text with such options does not have the look of the bar.
        auto *kept =
            const_cast<cairo_font_options_t *>(pango_cairo_context_get_font_options(context.get()));
        if (!kept || cairo_font_options_status(kept) != CAIRO_STATUS_SUCCESS) {
            throw FrameFailure{};
        }
        // The renderer takes the context.
        context_ = std::move(context);
    }
    pango_cairo_update_context(cairo_, context_.get());
    if (content_scale != content_scale_ || temperature_size != temperature_size_ ||
        texts_.size() > kTextCacheSize) {
        texts_.clear();
        content_scale_ = content_scale;
        temperature_size_ = temperature_size;
    }
}
Renderer::Text Renderer::text(const std::wstring &value, unsigned font) {
    auto key = std::pair{font, utf8(value)};
    auto found = texts_.find(key);
    if (found == texts_.end()) {
        // The five text styles of the Windows renderer: the CPU total of the hover text, the
        // second readout line and the CPU classes, the RAM hover text, the hover values, and
        // the temperature.
        const std::array sizes{11 * content_scale_, 9 * content_scale_, 10 * content_scale_,
                               9 * content_scale_, temperature_size_};
        std::unique_ptr<PangoLayout, TextDeleter> layout(pango_layout_new(context_.get()));
        struct DescriptionDeleter {
            void operator()(PangoFontDescription *description) const noexcept {
                pango_font_description_free(description);
            }
        };
        const std::unique_ptr<PangoFontDescription, DescriptionDeleter> description(
            pango_font_description_new());
        pango_font_description_set_family(description.get(), fonts_.family());
        pango_font_description_set_weight(description.get(),
                                          font == 1 ? PANGO_WEIGHT_NORMAL : PANGO_WEIGHT_MEDIUM);
        pango_font_description_set_absolute_size(description.get(),
                                                 sizes.at(font) * static_cast<double>(PANGO_SCALE));
        // The layout keeps a copy of the description.
        pango_layout_set_font_description(layout.get(), description.get());
        pango_layout_set_single_paragraph_mode(layout.get(), TRUE);
        pango_layout_set_text(layout.get(), key.second.c_str(),
                              static_cast<int>(key.second.size()));
        // The cache takes the layout. When the emplace cannot allocate its node, `layout` keeps
        // the layout and releases it.
        found = texts_.emplace(std::move(key), std::move(layout)).first;
    }
    Text result{found->second.get()};
    // Each call checks the fonts, also for a text of the cache: a change of the Pango context
    // (another scale or transformation) gives a text new fonts. prepare_fonts() gave the context
    // the state of this frame before, and drawing does not change the context.
    if (!fonts_made(result.layout)) {
        // Pango keeps the font that Cairo could not make, in the text and in the font cache of
        // the font map. The two caches are cleared, so the next frame makes its fonts again.
        texts_.clear();
        if (PANGO_IS_FC_FONT_MAP(fonts_.get())) {
            pango_fc_font_map_cache_clear(PANGO_FC_FONT_MAP(fonts_.get()));
        }
        throw FrameFailure{};
    }
    PangoRectangle ink{}, logical{};
    pango_layout_get_extents(result.layout, &ink, &logical);
    const double unit = PANGO_SCALE;
    result.advance = logical.width / unit;
    result.height = logical.height / unit;
    result.baseline = pango_layout_get_baseline(result.layout) / unit;
    result.ink_bottom = (ink.y + ink.height) / unit;
    return result;
}
void Renderer::show(const Text &value, double x, double y, Color color) const {
    source(cairo_, color);
    cairo_move_to(cairo_, x, y);
    pango_cairo_show_layout(cairo_, value.layout);
}
void Renderer::fill(Color color) const {
    source(cairo_, color);
    cairo_fill(cairo_);
}
void Renderer::icon(unsigned kind, Box b, Color color) const {
    const Saved saved(cairo_);
    cairo_translate(cairo_, b.x, b.y);
    cairo_scale(cairo_, b.width / 16, b.height / 16);
    icon_path(cairo_, kind);
    source(cairo_, color);
    cairo_set_line_width(cairo_, 1.3);
    cairo_set_line_cap(cairo_, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cairo_, CAIRO_LINE_JOIN_ROUND);
    cairo_stroke(cairo_);
    if (kind == 3) {
        cairo_arc(cairo_, 11.5, 11, 0.7, 0, 2 * std::numbers::pi);
        cairo_fill(cairo_);
    }
}
void Renderer::status_mark(Box b, Status status) const {
    const Saved saved(cairo_);
    source(cairo_, kPrimary);
    const double cy = b.y + b.height / 2;
    const double unit = content_scale_;
    if (status == Status::warming_up) {
        for (int i = 0; i < 3; ++i) {
            const double x = b.x + b.width * (i + 1) / 4.0;
            cairo_new_sub_path(cairo_);
            cairo_arc(cairo_, x, cy, 0.6 * unit, 0, 2 * std::numbers::pi);
        }
        cairo_fill(cairo_);
        return;
    }
    cairo_set_line_width(cairo_, unit);
    if (status == Status::stale) {
        cairo_move_to(cairo_, b.x + unit, cy);
        cairo_line_to(cairo_, b.x + b.width - unit, cy);
    } else {
        cairo_move_to(cairo_, b.x + unit, b.y + unit);
        cairo_line_to(cairo_, b.x + b.width - unit, b.y + b.height - unit);
        if (status == Status::error) {
            cairo_move_to(cairo_, b.x + unit, b.y + b.height - unit);
            cairo_line_to(cairo_, b.x + b.width - unit, b.y + unit);
        }
    }
    cairo_stroke(cairo_);
}
void Renderer::meter(Box b, Status status, double fraction, Color hue, Color track,
                     float radius) const {
    const double r = radius * content_scale_;
    rounded(cairo_, b, r);
    fill(track);
    if (status != Status::valid) {
        status_mark(b, status);
        return;
    }
    if (fraction <= 0) {
        return;
    }
    Box part = b;
    const auto share = static_cast<float>(fraction);
    if (horizontal(edge_)) {
        part.width = std::min(b.width, std::max(content_scale_, b.width * share));
    } else {
        part.height = std::min(b.height, std::max(content_scale_, b.height * share));
        part.y = b.y + b.height - part.height;
    }
    const Saved saved(cairo_);
    rectangle(cairo_, part);
    cairo_clip(cairo_);
    rounded(cairo_, b, r);
    fill(hue);
}
void Renderer::glow(Box b, Color hue, float radius, float alpha) {
    radius *= content_scale_;
    const float dpi = 96 * device_scale_;
    auto found = std::ranges::find_if(glows_, [&](const Glow &g) {
        return g.width == b.width && g.height == b.height && g.radius == radius &&
               g.device_scale == device_scale_ && g.content_scale == content_scale_;
    });
    if (found == glows_.end()) {
        // The mask of the Windows renderer: two passes of a Gaussian kernel (sigma 4 pixels at
        // scale 1) blur the rounded rectangle in device pixels.
        const double physical_scale = device_scale_;
        const double physical_pad =
            std::round(glow_padding_dips(content_scale_, dpi) * physical_scale);
        const double full_width = std::ceil(b.width * physical_scale) + physical_pad * 2;
        const double full_height = std::ceil(b.height * physical_scale) + physical_pad * 2;
        if (!std::isfinite(full_width) || !std::isfinite(full_height) || full_width <= 0 ||
            full_height <= 0) {
            return;
        }
        // A compact mask has one mask pixel for each device pixel. A large mask has a bounded
        // resolution, and the drawing stretches it to its extent.
        const double reduction = std::min({1.0, 1024 / full_width, 1024 / full_height,
                                           std::sqrt(65536 / (full_width * full_height))});
        const int width = std::max(1, static_cast<int>(std::floor(full_width * reduction)));
        const int height = std::max(1, static_cast<int>(std::floor(full_height * reduction)));
        if (width > 1024 || height > 1024 || static_cast<std::uint64_t>(width) * height > 65536) {
            return;
        }
        const auto scale = static_cast<float>(physical_scale * reduction);
        const auto mask_pad = static_cast<float>(physical_pad * reduction);
        const int pad = std::max(1, static_cast<int>(std::ceil(mask_pad)));
        const auto count = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
        std::unique_ptr<cairo_surface_t, SurfaceDeleter> surface(
            cairo_image_surface_create(CAIRO_FORMAT_A8, width, height));
        if (cairo_surface_status(surface.get()) != CAIRO_STATUS_SUCCESS) {
            // The mask is not the target, so the status of the target does not show this.
            throw FrameFailure{};
        }
        const int stride = cairo_image_surface_get_stride(surface.get());
        const auto bytes = static_cast<std::size_t>(stride) * static_cast<std::size_t>(height);
        std::size_t cached_bytes{};
        for (const auto &entry : glows_) {
            cached_bytes += entry.bytes;
        }
        while (!glows_.empty() &&
               (glows_.size() >= kGlowCount || cached_bytes + bytes > kGlowBudget)) {
            cached_bytes -= glows_.front().bytes;
            glows_.erase(glows_.begin());
        }
        std::vector<float> mask(count), temp(count);
        const float rx = std::min(radius, std::min(b.width, b.height) / 2) * scale;
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
                const float px = static_cast<float>(x) - mask_pad + 0.5F,
                            py = static_cast<float>(y) - mask_pad + 0.5F;
                if (px < 0 || py < 0 || px >= b.width * scale || py >= b.height * scale) {
                    continue;
                }
                const float cx = std::clamp(px, rx, b.width * scale - rx),
                            cy = std::clamp(py, rx, b.height * scale - rx);
                mask[static_cast<std::size_t>(y) * width + x] =
                    (px - cx) * (px - cx) + (py - cy) * (py - cy) <= rx * rx ? 1.0F : 0.0F;
            }
        }
        std::vector<float> kernel(static_cast<std::size_t>(pad) * 2 + 1);
        float sum{};
        for (int k = -pad; k <= pad; ++k) {
            const float v = std::exp(-static_cast<float>(k * k) /
                                     (2 * 16 * scale * scale * content_scale_ * content_scale_));
            kernel[static_cast<std::size_t>(k + pad)] = v;
            sum += v;
        }
        for (auto &v : kernel) {
            v /= sum;
        }
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
                float v{};
                for (int k = -pad; k <= pad; ++k) {
                    if (x + k >= 0 && x + k < width) {
                        v += mask[static_cast<std::size_t>(y) * width + x + k] *
                             kernel[static_cast<std::size_t>(k + pad)];
                    }
                }
                temp[static_cast<std::size_t>(y) * width + x] = v;
            }
        }
        cairo_surface_flush(surface.get());
        unsigned char *pixels = cairo_image_surface_get_data(surface.get());
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
                float v{};
                for (int k = -pad; k <= pad; ++k) {
                    if (y + k >= 0 && y + k < height) {
                        v += temp[static_cast<std::size_t>(y + k) * width + x] *
                             kernel[static_cast<std::size_t>(k + pad)];
                    }
                }
                pixels[static_cast<std::size_t>(y) * stride + x] =
                    static_cast<unsigned char>(std::clamp(v * 255, 0.0F, 255.0F));
            }
        }
        cairo_surface_mark_dirty(surface.get());
        // The cache takes the mask. When push_back cannot allocate, the temporary Glow releases
        // the mask.
        glows_.push_back({b.width, b.height, radius, device_scale_, content_scale_,
                          static_cast<float>(full_width / physical_scale),
                          static_cast<float>(full_height / physical_scale), width, height,
                          std::move(surface), bytes});
        found = std::prev(glows_.end());
    } else if (std::next(found) != glows_.end()) {
        std::rotate(found, std::next(found), glows_.end());
        found = std::prev(glows_.end());
    }
    const float pad = glow_padding_dips(content_scale_, dpi);
    const Saved saved(cairo_);
    cairo_translate(cairo_, b.x - pad, b.y - pad);
    cairo_scale(cairo_, found->extent_width / static_cast<float>(found->pixel_width),
                found->extent_height / static_cast<float>(found->pixel_height));
    hue.a = alpha;
    source(cairo_, hue);
    cairo_mask_surface(cairo_, found->mask.get(), 0, 0);
}
void Renderer::readout(const Layout::Block &block, const Snapshot &snapshot,
                       const Settings &settings, Clock::time_point now) {
    auto box = block.readout;
    const Saved saved(cairo_);
    rectangle(cairo_, box);
    cairo_clip(cairo_);
    rotate(cairo_, box, edge_);
    if (!horizontal(edge_)) {
        box = {0, 0, box.height, box.width};
    }
    const auto values = component_readout(block.kind, block.disk, snapshot, settings, now);
    const double line = 11 * content_scale_;
    // Each part has the box of the Windows layout: the full width and one line, with the
    // baseline at `y`. That box is the clip of the text.
    const auto draw = [&](const ReadoutPart &part, unsigned font, double x, double y) {
        if (part.text.empty()) {
            return 0.0;
        }
        const auto value = text(part.text, font);
        const double top = y - value.baseline - (line - value.height) / 2;
        const Saved clipped(cairo_);
        cairo_rectangle(cairo_, x, top, box.width, line);
        cairo_clip(cairo_);
        show(value, x, y - value.baseline, part.color);
        return value.advance;
    };
    const double top = box.y + (box.height - strip_style::kReadoutBand * content_scale_) / 2;
    draw(values.primary, 0, box.x, top + strip_style::kReadoutPrimaryBaseline * content_scale_);
    const double secondary = top + strip_style::kReadoutSecondaryBaseline * content_scale_;
    const double advance = draw(values.secondary[0], 1, box.x, secondary);
    draw(values.secondary[1], 1, box.x + advance + (advance > 0 ? 5.4 * content_scale_ : 0),
         secondary);
}
void Renderer::overlay(std::size_t index, const Snapshot &snapshot, const Settings &settings,
                       Clock::time_point now) {
    const auto &block = layout_.blocks[index];
    auto b = block.graphic;
    const Saved saved(cairo_);
    rectangle(cairo_, b);
    cairo_clip(cairo_);
    rotate(cairo_, b, edge_);
    if (!horizontal(edge_)) {
        b = {0, 0, b.height, b.width};
    }
    const float scale = content_scale_;
    // Draws a text in the box of its Windows layout. The text is in the vertical center of the
    // box and has the alignment on the width. The box is the clip of the text.
    const auto place = [&](const Text &value, Box box, Align align, Color color) {
        double x = box.x;
        if (align == Align::center) {
            x += (box.width - value.advance) / 2;
        } else if (align == Align::trailing) {
            x += box.width - value.advance;
        }
        const Saved clipped(cairo_);
        rectangle(cairo_, box);
        cairo_clip(cairo_);
        show(value, x, box.y + (box.height - value.height) / 2, color);
    };
    if (index == 0) {
        const auto value = cpu_summary(snapshot, settings, now);
        const auto split = value.find(L"  P ");
        const float primary_height = split == std::wstring::npos ? b.height : b.height * 0.55F;
        rounded(cairo_, b, 2 * scale);
        fill(rgb(0x0E1116, 0.78F));
        place(text(value.substr(0, split), 0), {b.x, b.y, b.width, primary_height}, Align::center,
              kPrimary);
        if (split != std::wstring::npos) {
            place(text(value.substr(split + 2), 1),
                  {b.x, b.y + primary_height, b.width, b.height - primary_height}, Align::center,
                  kSecondary);
        }
        return;
    }
    if (block.kind == 1) {
        const auto color = gauge_palette(Gauge::ram).text;
        const float available = b.width - 10 * scale;
        const auto full = text(ram_summary(snapshot, now, settings.interval_ms), 2);
        const bool one_line = full.advance <= available;
        const float width = one_line ? static_cast<float>(full.advance) + 10 * scale : b.width;
        const float left = b.x + b.width - width;
        rounded(cairo_, {left, b.y, width, b.height}, 4 * scale);
        fill(rgb(0x0E1116, 0.85F));
        if (one_line) {
            place(full, {left + 5 * scale, b.y, 1000 * scale, b.height}, Align::leading, color);
            return;
        }
        auto capacity = ram_capacity_text(snapshot, now, settings.interval_ms);
        if (text(capacity, 3).advance > available) {
            capacity = L"…"; // The details keep the exact capacity.
        }
        place(text(capacity, 3), {b.x + 5 * scale, b.y, available, b.height / 2}, Align::trailing,
              color);
        const auto percentage =
            compact_value(aged_metric(snapshot.gauges[0], now, settings.interval_ms));
        place(text(percentage, 3), {b.x + 5 * scale, b.y + b.height / 2, available, b.height / 2},
              Align::trailing, color);
        return;
    }
    struct Part {
        Text value;
        float box_width{};
        Color color;
    };
    std::array<Part, 3> parts{};
    std::size_t count{};
    double total{};
    for (const auto gauge : block.types) {
        if (gauge == Gauge::count) {
            break;
        }
        auto metric = aged_metric(block_metric(block, gauge, snapshot), now, settings.interval_ms);
        if (gauge == Gauge::gpu_memory && presented_metric(metric).status == Status::valid &&
            presented_metric(snapshot.gpu_memory_bytes).status == Status::valid) {
            metric = aged_metric(snapshot.gpu_memory_bytes, now, settings.interval_ms);
        }
        const auto value = text(compact_value(metric), 3);
        const double added = value.advance + (count == 0 ? 0 : 5 * scale);
        if (total + added + 10 * scale > b.width) {
            if (count == 0) {
                parts.front() = {text(L"…", 3), b.width - 10 * scale, gauge_palette(gauge).text};
                count = 1;
                total = parts.front().value.advance;
            }
            break;
        }
        parts.at(count) = {value, 1000 * scale, gauge_palette(gauge).text};
        ++count;
        total += added;
    }
    if (count == 0) {
        return;
    }
    const float width = std::min(b.width, static_cast<float>(total) + 10 * scale);
    const float left = b.x + b.width - width;
    rounded(cairo_, {left, b.y, width, b.height}, 3 * scale);
    fill(rgb(0x0E1116, 0.85F));
    double x = left + 5 * scale;
    for (const auto &part : std::span(parts).first(count)) {
        place(part.value, {static_cast<float>(x), b.y, part.box_width, b.height}, Align::leading,
              part.color);
        x += part.value.advance + 5 * scale;
    }
}
void Renderer::frame(BarSize size, const Snapshot &snapshot, const Settings &settings, Edge edge,
                     bool fallback, bool hover, Clock::time_point now) {
    const bool along = horizontal(edge);
    edge_ = edge;
    device_scale_ = size.device_scale;
    layout_ =
        make_snapshot_layout(size.width, size.height, edge, snapshot, size.text_scale, settings);
    snap_layout(layout_, 96 * size.device_scale);
    prepare_fonts(layout_.fits ? layout_.content_scale : size.text_scale,
                  layout_.temperature_font_size);
    const float scale = content_scale_;
    cairo_set_operator(cairo_, CAIRO_OPERATOR_SOURCE);
    source(cairo_, kBackground);
    cairo_paint(cairo_);
    cairo_set_operator(cairo_, CAIRO_OPERATOR_OVER);
    if (!layout_.fits) {
        // The Windows text adds "open Settings"; the first Linux build has no Settings window.
        const auto message = text(L"Layout needs more space", 2);
        show(message, 0, (size.height - message.height) / 2, kPrimary);
    } else {
        struct Reading {
            double value{}, fraction{};
            Status status{Status::unavailable};
        };
        std::vector<Reading> cores(layout_.cores.size());
        bool cpu_valid{};
        for (std::size_t index = 0; index < layout_.cores.size(); ++index) {
            const auto &core = layout_.cores[index];
            const auto m = core_metric(core, snapshot, now, settings.interval_ms);
            cores[index] = {m.value, 0, m.status};
            cpu_valid = cpu_valid || m.status == Status::valid;
            if (m.status == Status::valid && m.value > 85) {
                glow(core.label, heat_color(m.value),
                     strip_style::core_radius(core.label.width, core.label.height, scale) / scale,
                     0.60F);
            }
        }
        std::vector<std::array<Reading, 3>> blocks(layout_.blocks.size());
        for (std::size_t index = 0; index < layout_.blocks.size(); ++index) {
            const auto &block = layout_.blocks[index];
            for (std::size_t i = 0; i < block.types.size(); ++i) {
                const auto g = block.types[i];
                if (g == Gauge::count) {
                    break;
                }
                const auto m = presented_metric(
                    aged_metric(block_metric(block, g, snapshot), now, settings.interval_ms));
                blocks[index][i] = {m.value, graphic_fraction(g, m), m.status};
                if (glows(g, m)) {
                    glow(block.meters[i], gauge_palette(g).hue, 3, 0.55F);
                }
            }
        }
        for (std::size_t index = 0; index < layout_.cores.size(); ++index) {
            const auto &core = layout_.cores[index];
            const auto &m = cores[index];
            // Each logical processor has its own solid color, with no utilization bar.
            const auto color = m.status == Status::valid ? heat_color(m.value) : kInactive;
            rounded(cairo_, core.label,
                    strip_style::core_radius(core.label.width, core.label.height, scale));
            fill(color);
            if (m.status != Status::valid) {
                status_mark(core.label, m.status);
            }
        }
        for (std::size_t index = 0; index < layout_.blocks.size(); ++index) {
            const auto &block = layout_.blocks[index];
            bool valid = block.kind == 0 && cpu_valid;
            for (std::size_t i = 0; i < block.types.size(); ++i) {
                const auto g = block.types[i];
                if (g == Gauge::count) {
                    break;
                }
                const auto &m = blocks[index][i];
                const auto palette = gauge_palette(g);
                meter(block.meters[i], m.status, m.fraction,
                      g == Gauge::gpu_decode ? palette.hue
                                             : tone(palette.track, palette.hue, m.fraction),
                      palette.track,
                      block.kind == 1 ? 4.0F
                      : i == 0        ? 3.0F
                                      : 2.0F);
                valid = valid || m.status == Status::valid;
            }
            auto color = component_icon_color(block.kind);
            const auto *temperature = block_temperature(block, snapshot);
            if (settings.show_temperatures && temperature && block.temperature.width > 0) {
                const auto value = presented_metric(temperature->metric).value;
                const auto appearance = temperature_appearance(block.kind, value);
                color = appearance.icon;
                if (appearance.glow_alpha > 0) {
                    glow(block.icon, appearance.text, 3, appearance.glow_alpha);
                }
                const auto &box = block.temperature;
                const auto label =
                    text(std::format(L"{}°C", static_cast<int>(std::round(value))), 4);
                // A horizontal bar puts the bottom of the glyphs on the bottom of the box; a
                // vertical bar centers the text in the box.
                const double y = along ? box.y + box.height - label.ink_bottom
                                       : box.y + (box.height - label.height) / 2;
                show(label, box.x + (box.width - label.advance) / 2, y, appearance.text);
                valid = true;
            }
            if (!valid) {
                color.a = 0.4F;
            }
            icon(block.kind, block.icon, color);
            if (settings.always_show_readout) {
                readout(block, snapshot, settings, now);
            } else if (hover && settings.show_hover_info) {
                overlay(index, snapshot, settings, now);
            }
        }
        rectangle(cairo_, layout_.divider);
        fill(kDivider);
        if (fallback) {
            cairo_arc(cairo_, 4 * scale, 4 * scale, 2 * scale, 0, 2 * std::numbers::pi);
            fill(rgb(0xF2B840));
        }
    }
    // One device pixel on each long side, as on Windows.
    const double pixel = 1.0 / size.device_scale;
    if (along) {
        cairo_rectangle(cairo_, 0, 0, size.width, pixel);
        cairo_rectangle(cairo_, 0, size.height - pixel, size.width, pixel);
    } else {
        cairo_rectangle(cairo_, 0, 0, pixel, size.height);
        cairo_rectangle(cairo_, size.width - pixel, 0, pixel, size.height);
    }
    fill(kBorder);
}
} // namespace loadbar::linux_os
#endif
