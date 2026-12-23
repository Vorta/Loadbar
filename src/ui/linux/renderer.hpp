#pragma once

#include "model/layout.hpp"
#include "model/presentation.hpp"
#include "ui/linux/font.hpp"

#include <cstddef>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

typedef struct _cairo cairo_t;
typedef struct _cairo_surface cairo_surface_t;
typedef struct _PangoContext PangoContext;
typedef struct _PangoLayout PangoLayout;

namespace loadbar::linux_os {
// The size of the bar surface. The user space of the Cairo context is in logical pixels (DIPs):
// a caller with device scale 2 gives a surface with two device pixels for each logical pixel.
// width * device_scale and height * device_scale must be whole numbers: the size of the target
// in device pixels. A caller that rounds the pixel size gives the pixel size divided by the
// scale. draw() does not check this; a size that breaks it gives a soft far border.
// draw() refuses a size outside the ranges of the model: a width or a height outside 1 to
// 100000, a device scale outside 0.5 to 10, a text scale outside 1 to 2.25, and a value that is
// not a number.
struct BarSize {
    float width{}, height{};
    // Device pixels for each logical pixel, for example 2 on a display with 200% scale.
    float device_scale{1};
    // The text size factor of the desktop (1 is the normal text size).
    float text_scale{1};
};
// Draws the bar of the shared model with Cairo and Pango. It uses the layout, the presentation
// and the geometry of src/model, and the colors, icons, glow and text sizes of the Windows
// renderer. It needs no display: the target can be a Cairo image surface.
class Renderer {
  public:
    explicit Renderer(const Path &font_file);
    ~Renderer();
    Renderer(const Renderer &) = delete;
    Renderer &operator=(const Renderer &) = delete;
    // Draws one frame. `fallback` adds the mark of a fallback monitor, as on Windows. `hover`
    // shows the values over the graphics when the settings show no readouts and show the hover
    // information.
    // The frame is in the user space and inside the clip of the caller. The path, the operator,
    // the line width, cap, join and miter limit, the dash, the fill rule, the antialias, the
    // tolerance and (with Cairo 1.18 or newer) the hairline get the values of a new context. The
    // frame sets the source before each use, and Pango sets its own font for each text.
    // cairo_restore gives the caller its state again at the end. The path is not kept: the
    // frame starts with an empty path, and after draw() a context that is not null has no path
    // and no current point, also after false. (A context in an error state shows none.)
    // Returns false when the context is null or is in an error state before or after the frame,
    // when no font is available (font_status().family is empty), when draw() refuses the size
    // (BarSize), when Cairo cannot make a glow mask, the font options or the font of a text, and
    // when an exception (for example no memory) stops the frame. An allocation failure inside
    // GLib, which Pango uses, ends the process. The caller can draw again later. After a font
    // that Cairo could not make, the next frame makes its fonts again. After false, layout() is
    // empty and hit_test() gives 0.
    [[nodiscard]] bool draw(cairo_t *cairo, BarSize size, const Snapshot &snapshot,
                            const Settings &settings, Edge edge, bool fallback, bool hover,
                            Clock::time_point now) noexcept;
    // The layout of the last frame, in logical pixels. The details of a gauge use it with
    // metric_tooltip of the model. It is empty before the first frame and after a draw() that
    // returned false.
    [[nodiscard]] const Layout &layout() const noexcept {
        return layout_;
    }
    // 0 for no gauge, 1 + i for core i, 1 + cores + i for block i (as tooltip_target on Windows).
    [[nodiscard]] std::size_t hit_test(float x, float y) const noexcept;
    [[nodiscard]] const FontStatus &font_status() const noexcept {
        return fonts_.status();
    }

  private:
    struct Text {
        PangoLayout *layout{};
        // Logical width and height, the baseline from the top, and the bottom of the ink.
        double advance{}, height{}, baseline{}, ink_bottom{};
    };
    struct TextDeleter {
        void operator()(PangoLayout *layout) const noexcept;
    };
    struct ContextDeleter {
        void operator()(PangoContext *context) const noexcept;
    };
    struct SurfaceDeleter {
        void operator()(cairo_surface_t *surface) const noexcept;
    };
    struct Glow {
        float width{}, height{}, radius{}, device_scale{}, content_scale{};
        float extent_width{}, extent_height{};
        int pixel_width{}, pixel_height{};
        std::unique_ptr<cairo_surface_t, SurfaceDeleter> mask;
        std::size_t bytes{};
    };
    void frame(BarSize size, const Snapshot &snapshot, const Settings &settings, Edge edge,
               bool fallback, bool hover, Clock::time_point now);
    void prepare_fonts(float content_scale, float temperature_size);
    [[nodiscard]] Text text(const std::wstring &value, unsigned font);
    // Draws `value` with the top left corner of its logical box at (x, y).
    void show(const Text &value, double x, double y, Color color) const;
    void icon(unsigned kind, Box bounds, Color color) const;
    void status_mark(Box bounds, Status status) const;
    void meter(Box bounds, Status status, double fraction, Color hue, Color track,
               float radius) const;
    void glow(Box bounds, Color hue, float radius, float alpha);
    void readout(const Layout::Block &block, const Snapshot &snapshot, const Settings &settings,
                 Clock::time_point now);
    void overlay(std::size_t index, const Snapshot &snapshot, const Settings &settings,
                 Clock::time_point now);
    void fill(Color color) const;

    FontMap fonts_;
    // The texts of texts_ use this context, so it comes before them: it is destroyed after them.
    std::unique_ptr<PangoContext, ContextDeleter> context_;
    cairo_t *cairo_{};
    Layout layout_;
    Edge edge_{Edge::top};
    float device_scale_{1};
    float content_scale_{};
    float temperature_size_{};
    // The texts of the last frames, by font and text. A frame clears the cache when the font
    // sizes change, when the cache has more than kTextCacheSize entries, and when Cairo cannot
    // make a font of a text.
    std::map<std::pair<unsigned, std::string>, std::unique_ptr<PangoLayout, TextDeleter>> texts_;
    std::vector<Glow> glows_;
};
} // namespace loadbar::linux_os
