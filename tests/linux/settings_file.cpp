// Linux only. The guard leaves an empty translation unit for the Windows clang-tidy target,
// which reads every .cpp file under src/ and tests/ with Windows flags.
#if defined(__linux__)
#include "allocation_failure.hpp"
#include "fixture.hpp"

#include "platform/linux/settings_file.hpp"

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include <sys/stat.h>
#include <unistd.h>

namespace {
using namespace loadbar;
using namespace loadbar::linux_os;
using linux_test::require;
using linux_test::Tree;
namespace fs = std::filesystem;

std::string file_text(const fs::path &path) {
    std::ifstream stream(path, std::ios::binary);
    require(static_cast<bool>(stream), "Open a test file");
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}
void write_text(const fs::path &path, std::string_view text) {
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream << text;
    require(static_cast<bool>(stream), "Write a test file");
}
unsigned mode_of(const fs::path &path) {
    struct stat status{};
    require(::stat(path.c_str(), &status) == 0, "Read the mode of a test file");
    return status.st_mode & 07777U;
}
std::ptrdiff_t entries(const fs::path &folder) {
    return std::distance(fs::directory_iterator(folder), fs::directory_iterator());
}
// Gives the folder a mode for the life of the object, and then its old mode again, also after a
// failed check. The fixture folder stays removable.
class FolderMode {
  public:
    FolderMode(fs::path folder, unsigned mode)
        : folder_(std::move(folder)), old_(mode_of(folder_)) {
        require(::chmod(folder_.c_str(), mode) == 0, "Change the mode of a test folder");
    }
    ~FolderMode() {
        ::chmod(folder_.c_str(), old_);
    }
    FolderMode(const FolderMode &) = delete;
    FolderMode &operator=(const FolderMode &) = delete;

  private:
    fs::path folder_;
    unsigned old_;
};

// Gives the process a umask for the life of the object, and then its old umask again, also
// after a failed check.
class Umask {
  public:
    explicit Umask(mode_t mask) : old_(::umask(mask)) {}
    ~Umask() {
        ::umask(old_);
    }
    Umask(const Umask &) = delete;
    Umask &operator=(const Umask &) = delete;

  private:
    mode_t old_;
};

void path_tests() {
    require(settings_path("/config", "/home/example").value() == "/config/loadbar/settings",
            "XDG_CONFIG_HOME gives the settings folder");
    for (const char *config : {static_cast<const char *>(nullptr), "", "relative/config"}) {
        require(settings_path(config, "/home/example").value() ==
                    "/home/example/.config/loadbar/settings",
                "An unset, empty or relative XDG_CONFIG_HOME falls back to HOME/.config");
    }
    require(!settings_path(nullptr, nullptr) && !settings_path("relative", "relative"),
            "No absolute folder gives an error");
}
void first_file_tests() {
    const Tree tree("settings-first");
    const auto path = tree.root() / "config" / "loadbar" / "settings";
    const auto missing = read_settings(path);
    require(!missing && missing.error().code == ENOENT, "A missing file gives ENOENT");
    auto defaults = Settings{};
    defaults.gpu_visible = false;
    require(first_settings() == defaults, "The first file has the defaults without the GPU");
    const auto loaded = load_settings(path);
    require(loaded && loaded->created && loaded->settings == first_settings(),
            "A missing file becomes the first file");
    require(file_text(path) == utf8(encode_settings(first_settings())) + "\n",
            "The file holds the encoded settings and a line end");
    require(mode_of(path) == 0600U, "The settings file has mode 0600");
    require(mode_of(path.parent_path()) == 0700U && mode_of(tree.root() / "config") == 0700U,
            "The made folders have mode 0700");
    require(entries(path.parent_path()) == 1, "No temporary file stays");
    const auto again = load_settings(path);
    require(again && !again->created && again->settings == first_settings(),
            "A second load reads the first file");
}
// A symbolic link whose target is missing: the read gives ENOENT and the link of the first file
// gives EEXIST, as for a file that another program makes after the read. The first file must
// not replace what is at the path.
void first_file_link_tests() {
    const Tree tree("settings-link");
    const auto path = tree.root() / "settings";
    fs::create_symlink("missing-target", path);
    const auto loaded = load_settings(path);
    require(!loaded && loaded.error().code == ENOENT,
            "A symbolic link whose target is missing gives ENOENT");
    require(fs::is_symlink(path) && fs::read_symlink(path) == "missing-target" &&
                !fs::exists(tree.root() / "missing-target"),
            "The first file does not replace a symbolic link");
    require(entries(tree.root()) == 1, "A failed link leaves no temporary file");
}
void round_trip_tests() {
    const Tree tree("settings-round-trip");
    const auto path = tree.root() / "settings";
    auto settings = first_settings();
    settings.edge = Edge::right;
    settings.thickness = 64;
    settings.interval_ms = 2000;
    settings.always_show_readout = false;
    settings.network_id = L"invented \"network\" \\ \u010D";
    require(hide_disk(settings.hidden_disks, L"invented-disk-\u017E"), "Hide a test disk");
    require(write_settings(path, settings).has_value(), "Write the settings");
    require(read_settings(path).value() == settings, "The settings come back the same");
    settings.thickness = 80;
    require(write_settings(path, settings).has_value(), "Write the settings again");
    require(read_settings(path).value() == settings, "A write replaces the old file");
    require(entries(tree.root()) == 1, "No temporary file stays after a replace");
    write_text(path, utf8(encode_settings(settings)));
    require(read_settings(path).value() == settings, "A text without a line end also decodes");
}
// A umask that removes the bits of the owner does not change the mode of the settings file, for
// a replace and for the first file. The folder exists before the write.
void umask_tests() {
    const Tree tree("settings-umask");
    const auto path = tree.root() / "settings";
    require(write_settings(path, first_settings()).has_value(), "Write the first file");
    auto changed = first_settings();
    changed.thickness = 90;
    {
        const Umask mask(0777);
        require(write_settings(path, changed).has_value(), "Write the settings under umask 0777");
    }
    const auto replaced = read_settings(path);
    require(mode_of(path) == 0600U && replaced && *replaced == changed,
            "A replace under umask 0777 gives a file with mode 0600 that the next read opens");
    const auto first = tree.root() / "first";
    {
        const Umask mask(0777);
        const auto loaded = load_settings(first);
        require(loaded && loaded->created, "Make the first file under umask 0777");
    }
    const auto made = read_settings(first);
    require(mode_of(first) == 0600U && made && *made == first_settings(),
            "The first file under umask 0777 has mode 0600 and the next read opens it");
}
void bad_file_tests() {
    const Tree tree("settings-bad");
    const auto path = tree.root() / "settings";
    const std::string garbage = "Loadbar 99 garbage\n";
    write_text(path, garbage);
    auto loaded = load_settings(path);
    require(!loaded && loaded.error().code == 0, "A file that does not decode gives an error");
    require(file_text(path) == garbage, "A file that does not decode stays as it is");
    // The byte 0xFF is not UTF-8. wide() makes it U+FFFD, which is a valid identifier, so only
    // the UTF-8 check refuses the file.
    auto settings = first_settings();
    settings.network_id = L"x";
    auto text = utf8(encode_settings(settings));
    const auto at = text.find("\"x\"");
    require(at != std::string::npos, "Find the test identifier");
    text[at + 1] = '\xFF';
    write_text(path, text);
    loaded = load_settings(path);
    require(!loaded && loaded.error().code == 0 && file_text(path) == text,
            "A file that is not UTF-8 gives an error and stays as it is");
    write_text(path, std::string(kMaximumSettingsBytes + 1, ' '));
    loaded = load_settings(path);
    require(!loaded && loaded.error().code == EFBIG, "A file over the limit gives EFBIG");
    require(fs::file_size(path) == kMaximumSettingsBytes + 1, "A large file stays as it is");
    fs::resize_file(path, kMaximumSettingsBytes);
    loaded = load_settings(path);
    require(!loaded && loaded.error().code == 0, "A file at the limit is read and decoded");
    fs::remove(path);
    fs::create_directory(path);
    loaded = load_settings(path);
    require(!loaded && loaded.error().code == EINVAL && fs::is_directory(path),
            "A folder in place of the file gives an error and stays");
    fs::remove(path);
    require(::mkfifo(path.c_str(), 0600) == 0, "Make a test FIFO");
    loaded = load_settings(path);
    require(!loaded && loaded.error().code == EINVAL && fs::is_fifo(path),
            "A FIFO gives an error with no wait");
    auto invalid = first_settings();
    invalid.thickness = 1;
    const auto other = tree.root() / "other";
    const auto written = write_settings(other, invalid);
    require(!written && written.error().code == EINVAL && !fs::exists(other),
            "Settings that are not valid are not written");
    // A folder that is not empty cannot be replaced by a file.
    fs::remove(path);
    fs::create_directories(path / "content");
    const auto replaced = write_settings(path, first_settings());
    require(!replaced && fs::is_directory(path) && entries(tree.root()) == 1,
            "A failed rename leaves no temporary file");
}
void folder_tests() {
    // The root user writes into a folder with mode 0500, so these checks need another user.
    if (::geteuid() == 0) {
        throw std::runtime_error("Run the Linux desktop tests as a user that is not root");
    }
    const Tree tree("settings-folder");
    const auto folder = tree.root() / "loadbar";
    const auto path = folder / "settings";
    require(write_settings(path, first_settings()).has_value(), "Write the first file");
    const auto before = file_text(path);
    auto changed = first_settings();
    changed.thickness = 90;
    {
        const FolderMode locked(folder, 0500);
        const auto written = write_settings(path, changed);
        require(!written && written.error().code == EACCES,
                "A folder that is not writable gives EACCES");
    }
    require(file_text(path) == before && entries(folder) == 1,
            "A failed write leaves the old file and no temporary file");
    write_text(path, "Loadbar 99 garbage\n");
    {
        // Only a missing file starts a write, so a folder that is not writable does not change
        // the error of a file that does not decode.
        const FolderMode locked(folder, 0500);
        const auto loaded = load_settings(path);
        require(!loaded && loaded.error().code == 0,
                "A file that does not decode gives its decode error and no write");
    }
    {
        const FolderMode locked(tree.root(), 0500);
        const auto loaded = load_settings(tree.root() / "new" / "settings");
        require(!loaded && loaded.error().code == EACCES,
                "A settings folder that cannot be made gives EACCES");
    }
    require(!fs::exists(tree.root() / "new"), "A failed load makes no folder");
}
// True when the folder holds no name other than the settings file.
bool only_settings_file(const fs::path &folder) {
    return std::all_of(
        fs::directory_iterator(folder), fs::directory_iterator(),
        [](const fs::directory_entry &entry) { return entry.path().filename() == "settings"; });
}
// Each C++ allocation of an entry point fails one time (allocation_failure.hpp). The call
// gives an exception or an error value, or the result of a call with no failure. It leaves no
// temporary file. The settings file is missing or has the old or the new settings: a write
// that fails leaves the old settings, and a load with no file leaves no file or the first file.
void allocation_tests() {
    using linux_test::Ending;
    using linux_test::sweep;
    const Tree tree("settings-allocation");
    const auto folder = tree.root() / "loadbar";
    const auto path = folder / "settings";
    fs::create_directory(folder);
    auto old_settings = first_settings();
    old_settings.thickness = 64;
    auto new_settings = old_settings;
    new_settings.edge = Edge::right;
    new_settings.network_id = L"invented \"network\" \\ \u010D";
    require(hide_disk(new_settings.hidden_disks, L"invented-disk-\u017E"), "Hide a test disk");
    // The settings of the file, or no settings when the file is missing.
    const auto stored = [&]() -> std::optional<Settings> {
        require(only_settings_file(folder), "A failed allocation leaves no temporary file");
        if (!fs::exists(path)) {
            return std::nullopt;
        }
        auto read = read_settings(path);
        require(read.has_value(), "The settings file decodes after a failed allocation");
        return std::move(*read);
    };
    const auto write_old = [&] {
        require(write_settings(path, old_settings).has_value(), "Write the old settings");
    };

    std::optional<Result<Path>> found;
    sweep(
        "settings_path",
        [&] {
            found.emplace(settings_path(nullptr, "/home/example"));
            return found->has_value();
        },
        [&](bool, Ending ending) {
            require(ending != Ending::success ||
                        **found == "/home/example/.config/loadbar/settings",
                    "A good settings_path gives the settings file under HOME");
            found.reset();
        });

    write_old();
    const auto old_text = file_text(path);
    std::optional<Result<Settings>> read;
    sweep(
        "read_settings",
        [&] {
            read.emplace(read_settings(path));
            return read->has_value();
        },
        [&](bool, Ending ending) {
            require(ending != Ending::success || **read == old_settings,
                    "A good read gives the settings of the file");
            require(file_text(path) == old_text && only_settings_file(folder),
                    "A read changes no file");
            read.reset();
        });

    std::optional<Result<void>> written;
    sweep(
        "write_settings",
        [&] {
            written.emplace(write_settings(path, new_settings));
            return written->has_value();
        },
        [&](bool, Ending ending) {
            const auto settings = stored();
            require(settings &&
                        *settings == (ending == Ending::success ? new_settings : old_settings),
                    "A write gives the new settings, and a failed write leaves the old settings");
            written.reset();
            write_old();
        });

    std::optional<Result<LoadedSettings>> loaded;
    const auto load = [&] {
        loaded.emplace(load_settings(path));
        return loaded->has_value();
    };
    fs::remove(path);
    sweep("load_settings (no file)", load, [&](bool, Ending ending) {
        const auto settings = stored();
        require(!settings || *settings == first_settings(),
                "A failed load with no file leaves no file or the first file");
        require(ending != Ending::success ||
                    (settings && (*loaded)->created && (*loaded)->settings == first_settings()),
                "A load with no file writes the first file and gives its settings");
        loaded.reset();
        fs::remove(path);
    });

    write_old();
    sweep("load_settings (good file)", load, [&](bool, Ending ending) {
        require(file_text(path) == old_text && only_settings_file(folder),
                "A load of a good file changes no file");
        require(ending != Ending::success ||
                    (!(*loaded)->created && (*loaded)->settings == old_settings),
                "A load of a good file gives its settings");
        loaded.reset();
    });

    // The success of a damaged file is its decode error.
    const std::string garbage = "Loadbar 99 garbage\n";
    write_text(path, garbage);
    const auto decode_error = L"Decode " + wide(path.native());
    sweep(
        "load_settings (damaged file)",
        [&] {
            loaded.emplace(load_settings(path));
            return !loaded->has_value() && loaded->error().code == 0;
        },
        [&](bool, Ending ending) {
            require(file_text(path) == garbage && only_settings_file(folder),
                    "A load of a damaged file changes no file");
            require(ending != Ending::success || loaded->error().operation == decode_error,
                    "A load of a damaged file gives its decode error");
            loaded.reset();
        });
}
} // namespace

void run_linux_settings_file_tests() {
    path_tests();
    first_file_tests();
    first_file_link_tests();
    round_trip_tests();
    umask_tests();
    bad_file_tests();
    folder_tests();
    allocation_tests();
}
#endif
