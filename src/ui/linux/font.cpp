// Linux only. The guard leaves an empty translation unit for the Windows clang-tidy target,
// which reads every .cpp file under src/ and tests/ with Windows flags.
#if defined(__linux__)
#include "ui/linux/font.hpp"

#include <fontconfig/fontconfig.h>
#include <pango/pangocairo.h>
#include <pango/pangofc-fontmap.h>

#include <array>
#include <cerrno>
#include <memory>
#include <sys/stat.h>
#include <unistd.h>

namespace loadbar::linux_os {
namespace {
struct ConfigDeleter {
    void operator()(FcConfig *config) const noexcept {
        FcConfigDestroy(config);
    }
};
// Gives up a reference of a GObject, for example a Pango context or a font.
struct ObjectDeleter {
    void operator()(void *object) const noexcept {
        g_object_unref(object);
    }
};
struct DescriptionDeleter {
    void operator()(PangoFontDescription *description) const noexcept {
        pango_font_description_free(description);
    }
};
using Description = std::unique_ptr<PangoFontDescription, DescriptionDeleter>;
// The family that the font map gives for the bar text, or an empty text.
std::string resolved_family(PangoFontMap *map, const char *family) {
    std::string result;
    const std::unique_ptr<PangoContext, ObjectDeleter> context(pango_font_map_create_context(map));
    const Description description(pango_font_description_new());
    pango_font_description_set_family(description.get(), family);
    pango_font_description_set_weight(description.get(), PANGO_WEIGHT_MEDIUM);
    pango_font_description_set_absolute_size(description.get(), 11.0 * PANGO_SCALE);
    const std::unique_ptr<PangoFont, ObjectDeleter> font(
        pango_font_map_load_font(map, context.get(), description.get()));
    if (font) {
        const Description loaded(pango_font_describe(font.get()));
        if (const char *name = pango_font_description_get_family(loaded.get())) {
            result = name;
        }
    }
    return result;
}
} // namespace
void FontMap::MapDeleter::operator()(PangoFontMap *map) const noexcept {
    g_object_unref(map);
}
FontMap::FontMap(const Path &file) {
    // An empty configuration reads no system configuration, scans no font folder and has no
    // cache folder.
    const std::unique_ptr<FcConfig, ConfigDeleter> config(FcConfigCreate());
    const auto *name = reinterpret_cast<const FcChar8 *>(file.c_str());
    if (config && FcConfigAppFontAddFile(config.get(), name)) {
        // The first font map of Pango also initializes the system configuration of fontconfig
        // (FcInit), which can update the font cache of the user (font.hpp).
        map_.reset(pango_cairo_font_map_new_for_font_type(CAIRO_FONT_TYPE_FT));
        if (map_ && PANGO_IS_FC_FONT_MAP(map_.get())) {
            // The font map takes its own reference to the configuration.
            pango_fc_font_map_set_config(PANGO_FC_FONT_MAP(map_.get()), config.get());
            status_.family = resolved_family(map_.get(), kApplicationFamily);
            status_.application = status_.family == kApplicationFamily;
        }
        if (!status_.application) {
            status_.reason =
                L"The font file " + wide(file.native()) + L" is not " + wide(kApplicationFamily);
        }
    } else {
        status_.reason = L"Load the font file " + wide(file.native());
    }
    if (!status_.application) {
        // The system font map of Pango, with the fonts and the rules of the system.
        map_.reset(pango_cairo_font_map_new());
        status_.family = map_ ? resolved_family(map_.get(), kFallbackFamily) : std::string{};
        if (status_.family.empty()) {
            // A font map with no font for the family draws only boxes. With no map, the
            // renderer draws nothing.
            map_.reset();
            status_.reason += L"; the system has no font for " + wide(kFallbackFamily);
        }
    }
}
Result<Path> default_font_file() {
    // The kernel gives the path of the executable. A path longer than the buffer is an error.
    std::array<char, 4096> buffer{};
    const auto length = ::readlink("/proc/self/exe", buffer.data(), buffer.size());
    if (length < 0) {
        const int read_error = errno;
        return std::unexpected(Error{L"Read /proc/self/exe", read_error});
    }
    if (static_cast<std::size_t>(length) >= buffer.size()) {
        return std::unexpected(Error{L"Read /proc/self/exe over the size limit", ENAMETOOLONG});
    }
    return font_file_near(Path(std::string(buffer.data(), static_cast<std::size_t>(length))));
}
Path font_file_near(const Path &executable) {
    const auto folder = executable.parent_path();
    auto first = folder / "fonts" / "GeistMono.ttf";
    for (auto candidate :
         {first, folder.parent_path() / "share" / "loadbar" / "fonts" / "GeistMono.ttf"}) {
        struct stat status{};
        if (::stat(candidate.c_str(), &status) == 0 && S_ISREG(status.st_mode)) {
            return candidate;
        }
    }
    return first;
}
} // namespace loadbar::linux_os
#endif
