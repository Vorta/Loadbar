// Linux only. The guard leaves an empty translation unit for the Windows clang-tidy target,
// which reads every .cpp file under src/ and tests/ with Windows flags.
#if defined(__linux__)
#include "app/linux/startup.hpp"

#include <cstdio>
#include <utility>

namespace loadbar::linux_os {
void print_message(std::string_view first, std::string_view second) noexcept {
    // Standard error has no buffer, so a crash later loses no message.
    std::fputs("loadbar: ", stderr);
    for (const auto text : {first, second}) {
        if (!text.empty()) {
            std::fwrite(text.data(), 1, text.size(), stderr);
        }
    }
    std::fputc('\n', stderr);
}
StartStep lock_path_step(const Error &error) {
    return {"Cannot start: " + utf8(error_text(error)), 1};
}
StartStep lock_step(const Result<std::optional<InstanceLock>> &lock, const Path &path) {
    if (!lock) {
        return {"Cannot start: " + utf8(error_text(lock.error())), 1};
    }
    if (!lock->has_value()) {
        return {"Loadbar runs already (another process holds " + path.native() + ")", 0};
    }
    return {};
}
StartSettings start_settings(const Result<Path> &path) {
    auto loaded =
        path ? load_settings(*path) : Result<LoadedSettings>(std::unexpected(path.error()));
    if (loaded) {
        return {std::move(loaded->settings), {}, *path};
    }
    return {first_settings(), "Cannot use the settings file: " + utf8(error_text(loaded.error())) +
                                  ". Loadbar uses the first settings and writes no file."};
}
StartStep font_step(const FontStatus &status) {
    if (status.family.empty()) {
        return {"Cannot start: no font: " + utf8(status.reason), 1};
    }
    if (!status.application) {
        return {"The bar uses the font " + status.family + ": " + utf8(status.reason), {}};
    }
    return {};
}
} // namespace loadbar::linux_os
#endif
