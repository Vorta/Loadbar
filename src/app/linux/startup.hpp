#pragma once

#include "model/settings.hpp"
#include "platform/linux/instance_lock.hpp"
#include "platform/linux/settings_file.hpp"
#include "platform/linux/system.hpp"
#include "ui/linux/font.hpp"

#include <optional>
#include <string>
#include <string_view>

// The decisions of the start of the Linux application, without a display. main() prints each
// message on standard error and ends with the exit code when there is one.
namespace loadbar::linux_os {
// Writes "loadbar: ", the two texts and a line end on standard error.
void print_message(std::string_view first, std::string_view second = {}) noexcept;
struct StartStep {
    // UTF-8. Empty when there is nothing to print.
    std::string message;
    // The exit code when the start ends at this step. Empty when the start continues.
    std::optional<int> exit;
};
// The lock path is not known (XDG_RUNTIME_DIR is not set or not absolute): a message and exit 1.
[[nodiscard]] StartStep lock_path_step(const Error &error);
// The result of acquire_instance: an error gives a message and exit 1. Another holder of the lock
// gives a note and exit 0, as on Windows. The lock of this process gives nothing.
[[nodiscard]] StartStep lock_step(const Result<std::optional<InstanceLock>> &lock,
                                  const Path &path);
struct StartSettings {
    Settings settings;
    // UTF-8. Empty when the settings come from the file or from the first file that the start
    // wrote.
    std::string message;
    // The path of the file when the settings come from it. Empty when the program must never write
    // the file.
    std::optional<Path> file;
};
// Reads the settings file with load_settings, which writes the first file when the file is
// missing. When the path is not known, or the file cannot be read or decoded, the result is
// first_settings() with a message that names the error (and the file), and no path: the program
// then writes no file.
[[nodiscard]] StartSettings start_settings(const Result<Path> &path);
// No font at all (an empty family): a message with the reason and exit 1. The fallback font: a
// message with the reason, and the start continues. The application font gives nothing.
[[nodiscard]] StartStep font_step(const FontStatus &status);
} // namespace loadbar::linux_os
