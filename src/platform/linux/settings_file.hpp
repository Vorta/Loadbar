#pragma once

#include "model/settings.hpp"
#include "platform/linux/system.hpp"

#include <cstddef>

// The settings file of the Linux build. It holds one encode_settings text in UTF-8.
namespace loadbar::linux_os {
// The largest settings file that read_settings accepts, in bytes: four UTF-8 bytes for each
// character of the longest settings text, and the line end.
inline constexpr std::size_t kMaximumSettingsBytes = 4 * kMaximumSettingsCharacters + 1;
// $XDG_CONFIG_HOME/loadbar/settings, or $HOME/.config/loadbar/settings when XDG_CONFIG_HOME is
// not set, empty or not an absolute path. A null argument is a variable that is not set. When
// HOME is not an absolute path either, the result is an error.
[[nodiscard]] Result<Path> settings_path(const char *config_home, const char *home);
// The same path from the environment of the process.
[[nodiscard]] Result<Path> settings_path();
// The settings of the first file: the model defaults with the GPU family hidden, because the
// Linux build has no GPU data.
[[nodiscard]] Settings first_settings();
// Reads and decodes the file. A missing file gives ENOENT. A file that is not a regular file,
// is larger than kMaximumSettingsBytes, is not UTF-8 or does not decode gives an error.
[[nodiscard]] Result<Settings> read_settings(const Path &path);
// Writes the file: the text goes into a new file in the same folder, which then replaces the
// file (rename). A symbolic link at the path is replaced, not followed. The file gets mode 0600.
// A missing folder gets mode 0700, less the bits of the umask. When the umask removes the write or
// the search bit of the owner, the write fails for a user that is not root; the folders that it
// made stay, and no file changes. A failed write leaves the old file as it was. A text that does
// not decode to the same settings gives an error before a folder or a file is made.
[[nodiscard]] Result<void> write_settings(const Path &path, const Settings &settings);
struct LoadedSettings {
    Settings settings;
    // True when the file was missing and load_settings wrote the first file.
    bool created{};
};
// Reads the file. When the file is missing, writes the first file and gives its settings. The
// first file gets the path with a link, which never replaces a file: when another program made
// a file at the path after the read, load_settings reads that file one time again. A symbolic
// link whose target is missing gives an error and stays. On a file system with no hard links,
// the link fails and load_settings gives that error. An error never changes the file: a file
// that cannot be read or decoded stays as it is.
[[nodiscard]] Result<LoadedSettings> load_settings(const Path &path);
} // namespace loadbar::linux_os
