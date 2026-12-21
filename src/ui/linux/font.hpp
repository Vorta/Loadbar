#pragma once

#include "platform/linux/system.hpp"

#include <memory>
#include <string>

typedef struct _PangoFontMap PangoFontMap;

namespace loadbar::linux_os {
// The family of the bar text: the Geist Mono file of the repository, as on Windows.
inline constexpr const char *kApplicationFamily = "Geist Mono";
// The family when the application font cannot load.
inline constexpr const char *kFallbackFamily = "monospace";
struct FontStatus {
    // True when the bar text uses Geist Mono from the application font file.
    bool application{};
    // The family that Pango gives for the bar text, for example "Geist Mono" or "DejaVu Sans Mono".
    // Empty when no font is available.
    std::string family;
    // Why the application font is not used. Empty when it is used.
    std::wstring reason;
};
// A Pango font map for the bar text. The application font goes into a private fontconfig
// configuration that has only this file and no cache folder, so fontconfig writes no cache for it.
// Nothing installs the font or adds a font or a configuration to the system or the user. When Pango
// makes its first font map, it also initializes the system configuration of fontconfig. fontconfig
// can then update its cache of the system and user font folders in the cache folder of the user, as
// in each program that uses fontconfig. If the file does not load as Geist Mono, the font map is
// the system font map of Pango and the family is "monospace". If the system has no font for
// "monospace" either, there is no font map, the family is empty and the reason tells it. The
// constructor makes the font map one time; nothing tries again later. When an exception stops the
// constructor, it releases the configuration and the font map.
class FontMap {
  public:
    explicit FontMap(const Path &file);
    FontMap(const FontMap &) = delete;
    FontMap &operator=(const FontMap &) = delete;
    // Null when no font is available.
    [[nodiscard]] PangoFontMap *get() const noexcept {
        return map_.get();
    }
    [[nodiscard]] const char *family() const noexcept {
        return status_.application ? kApplicationFamily : kFallbackFamily;
    }
    [[nodiscard]] const FontStatus &status() const noexcept {
        return status_;
    }

  private:
    // Gives up a reference of the font map (g_object_unref).
    struct MapDeleter {
        void operator()(PangoFontMap *map) const noexcept;
    };
    std::unique_ptr<PangoFontMap, MapDeleter> map_;
    FontStatus status_;
};
// The font file next to the executable: <folder of the executable>/fonts/GeistMono.ttf. The
// build copies the font and its license there.
[[nodiscard]] Result<Path> default_font_file();
} // namespace loadbar::linux_os
