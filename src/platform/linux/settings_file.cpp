// Linux only. The guard leaves an empty translation unit for the Windows clang-tidy target,
// which reads every .cpp file under src/ and tests/ with Windows flags.
#if defined(__linux__)
#include "platform/linux/settings_file.hpp"

#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>
#include <utility>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace loadbar::linux_os {
namespace {
bool absolute(const char *value) noexcept {
    return value && value[0] == '/';
}
// Reads a regular file and accepts at most `limit` bytes. A larger file gives EFBIG; the function
// can read up to one buffer (65,536 bytes) more than `limit` before it finds that. O_NONBLOCK
// prevents a wait in the open of a FIFO; it has no effect on the read of a regular file.
Result<std::string> read_regular(const Path &path, std::size_t limit) {
    // The constructor of FileDescriptor does not change errno.
    const FileDescriptor file(::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOCTTY | O_NONBLOCK));
    const int open_error = errno;
    if (!file) {
        return std::unexpected(Error{L"Open " + wide(path.native()), open_error});
    }
    struct stat status{};
    if (::fstat(file.get(), &status) != 0) {
        const int stat_error = errno;
        return std::unexpected(Error{L"Read " + wide(path.native()), stat_error});
    }
    if (!S_ISREG(status.st_mode)) {
        return std::unexpected(Error{L"Read " + wide(path.native()) + L": not a file", EINVAL});
    }
    std::string text;
    std::array<char, 65536> buffer{};
    while (true) {
        const auto count = ::read(file.get(), buffer.data(), buffer.size());
        const int read_error = errno;
        if (count < 0 && read_error == EINTR) {
            continue;
        }
        if (count < 0) {
            return std::unexpected(Error{L"Read " + wide(path.native()), read_error});
        }
        if (count == 0) {
            return text;
        }
        const auto size = static_cast<std::size_t>(count);
        if (text.size() + size > limit) {
            auto operation = L"Read " + wide(path.native()) + L" over the size limit";
            return std::unexpected(Error{std::move(operation), EFBIG});
        }
        text.append(buffer.data(), size);
    }
}
// Makes the folder and its missing parents with mode 0700, as the XDG Base Directory
// Specification tells.
Result<void> make_folder(const Path &folder) {
    if (::mkdir(folder.c_str(), 0700) == 0) {
        return {};
    }
    int error = errno;
    if (error == ENOENT && folder.has_relative_path()) {
        if (auto parent = make_folder(folder.parent_path()); !parent) {
            return parent;
        }
        if (::mkdir(folder.c_str(), 0700) == 0) {
            return {};
        }
        error = errno;
    }
    if (error == EEXIST) {
        return {};
    }
    return std::unexpected(Error{L"Make the folder " + wide(folder.native()), error});
}
// Owns a file name: the destructor removes the name, unless release() was called. It removes
// the name also when an exception passes.
class OwnedName {
  public:
    explicit OwnedName(std::string name) noexcept : name_(std::move(name)) {}
    ~OwnedName() noexcept {
        if (!name_.empty()) {
            ::unlink(name_.c_str());
        }
    }
    OwnedName(const OwnedName &) = delete;
    OwnedName &operator=(const OwnedName &) = delete;
    [[nodiscard]] const std::string &get() const noexcept {
        return name_;
    }
    // The name is no longer owned: for example, a rename gave the file another name.
    void release() noexcept {
        name_.clear();
    }

  private:
    std::string name_;
};
// Writes all bytes, or gives the first error. A short write continues at the first byte that is
// not written.
Result<void> write_all(int descriptor, std::string_view bytes, const std::wstring &name) {
    while (!bytes.empty()) {
        const auto count = ::write(descriptor, bytes.data(), bytes.size());
        const int write_error = errno;
        if (count < 0 && write_error == EINTR) {
            continue;
        }
        if (count < 0) {
            return std::unexpected(Error{L"Write " + name, write_error});
        }
        bytes.remove_prefix(static_cast<std::size_t>(count));
    }
    return {};
}
} // namespace
Result<Path> settings_path(const char *config_home, const char *home) {
    // The XDG Base Directory Specification tells to ignore a relative path.
    if (absolute(config_home)) {
        return Path(config_home) / "loadbar" / "settings";
    }
    if (absolute(home)) {
        return Path(home) / ".config" / "loadbar" / "settings";
    }
    return std::unexpected(
        Error{L"Find the settings folder: XDG_CONFIG_HOME and HOME are not absolute paths", 0});
}
Result<Path> settings_path() {
    return settings_path(std::getenv("XDG_CONFIG_HOME"), std::getenv("HOME"));
}
Settings first_settings() {
    Settings settings;
    settings.gpu_visible = false;
    return settings;
}
Result<Settings> read_settings(const Path &path) {
    auto bytes = read_regular(path, kMaximumSettingsBytes);
    if (!bytes) {
        return std::unexpected(std::move(bytes.error()));
    }
    // wide() changes each invalid sequence to U+FFFD. Only a valid UTF-8 text comes back as
    // the same bytes.
    const auto text = wide(*bytes);
    if (utf8(text) != *bytes) {
        return std::unexpected(Error{L"Decode " + wide(path.native()) + L": not UTF-8", 0});
    }
    auto settings = decode_settings(text);
    if (!settings) {
        return std::unexpected(Error{L"Decode " + wide(path.native()), 0});
    }
    return std::move(*settings);
}
namespace {
// How the new file gets the settings path.
enum class Place : std::uint8_t {
    // rename: the new file replaces the file at the path.
    replace,
    // link: the new file gets the path only when nothing is at the path; else EEXIST.
    create,
};
// Writes the settings into a new temporary file in the folder of `path` and gives it the path.
// The temporary name goes away on each path, also when an exception passes, unless an unlink
// fails.
Result<void> put_settings(const Path &path, const Settings &settings, Place place) {
    if (!valid_settings(settings)) {
        return std::unexpected(Error{L"Check the settings", EINVAL});
    }
    const auto text = encode_settings(settings);
    if (text.size() > kMaximumSettingsCharacters) {
        return std::unexpected(Error{L"Encode the settings over the size limit", EFBIG});
    }
    // encode_settings writes into a stream. When an allocation of the stream fails, the stream
    // can give a short text and no exception, so each text must decode to the same settings.
    if (const auto decoded = decode_settings(text); !decoded || *decoded != settings) {
        return std::unexpected(
            Error{L"Encode the settings: the text does not decode to the same settings", 0});
    }
    auto bytes = utf8(text);
    // utf8() changes a value that is not a Unicode scalar value to U+FFFD. Such a text would
    // not come back as the same settings.
    if (wide(bytes) != text) {
        return std::unexpected(Error{L"Encode the settings as UTF-8", EILSEQ});
    }
    bytes.push_back('\n');
    const auto folder = path.parent_path();
    const auto path_name = wide(path.native());
    if (!folder.empty()) {
        if (auto made = make_folder(folder); !made) {
            return made;
        }
    }
    // mkostemp makes the file with a name that no other file has. It asks for mode 0600, and the
    // umask of the process can remove bits from that mode.
    std::string pattern = (folder / ".settings.XXXXXX").native();
    FileDescriptor file(::mkostemp(pattern.data(), O_CLOEXEC));
    const int create_error = errno;
    if (!file) {
        auto operation = L"Make a temporary file in " + wide(folder.native());
        return std::unexpected(Error{std::move(operation), create_error});
    }
    OwnedName temporary(std::move(pattern));
    const auto name = wide(temporary.get());
    // The file has mode 0600 before it gets the path, so that the next read can open it.
    Result<void> written{};
    if (::fchmod(file.get(), 0600) != 0) {
        const int mode_error = errno;
        written = std::unexpected(Error{L"Set the mode of " + name, mode_error});
    }
    if (written) {
        written = write_all(file.get(), bytes, name);
    }
    if (written && ::fsync(file.get()) != 0) {
        const int sync_error = errno;
        written = std::unexpected(Error{L"Write " + name, sync_error});
    }
    file.reset();
    if (written && place == Place::replace) {
        if (::rename(temporary.get().c_str(), path.c_str()) == 0) {
            // After the rename the temporary name does not exist.
            temporary.release();
        } else {
            const int rename_error = errno;
            written = std::unexpected(Error{L"Replace " + path_name, rename_error});
        }
    }
    if (written && place == Place::create && ::link(temporary.get().c_str(), path.c_str()) != 0) {
        const int link_error = errno;
        written = std::unexpected(Error{L"Make " + path_name, link_error});
    }
    // In each other case the owner removes the temporary name. After a link it is a second name
    // of the settings file; a failed unlink leaves that second name, and the settings file is
    // complete.
    return written;
}
} // namespace
Result<void> write_settings(const Path &path, const Settings &settings) {
    return put_settings(path, settings, Place::replace);
}
Result<LoadedSettings> load_settings(const Path &path) {
    auto read = read_settings(path);
    if (read) {
        return LoadedSettings{std::move(*read), false};
    }
    if (read.error().code != ENOENT) {
        return std::unexpected(std::move(read.error()));
    }
    // The instance lock keeps away the other Loadbar processes of the same $XDG_RUNTIME_DIR, but
    // an editor or a synchronizer can make the file after the read. The link of the first file
    // never replaces such a file.
    auto settings = first_settings();
    auto created = put_settings(path, settings, Place::create);
    if (created) {
        return LoadedSettings{std::move(settings), true};
    }
    if (created.error().code != EEXIST) {
        return std::unexpected(std::move(created.error()));
    }
    // Something is at the path now: a file of another program, or a symbolic link whose target
    // is missing. It stays as it is. Read it one time again.
    auto again = read_settings(path);
    if (!again) {
        return std::unexpected(std::move(again.error()));
    }
    return LoadedSettings{std::move(*again), false};
}
} // namespace loadbar::linux_os
#endif
