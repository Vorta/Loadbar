#pragma once

#include <cstddef>
#include <expected>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Linux-only helpers. Linux code lives in loadbar::linux_os, so its names never meet the
// Windows names of the same meaning (for example Error in platform/windows.hpp).
namespace loadbar::linux_os {
using Path = std::filesystem::path;
// The failed operation and its errno value. Code 0 means that the data was read but is not valid.
struct Error {
    std::wstring operation;
    int code{};
};
template <class T> using Result = std::expected<T, Error>;
[[nodiscard]] std::wstring error_text(const Error &error);
// Kernel and file system text is UTF-8. An invalid sequence becomes U+FFFD.
[[nodiscard]] std::wstring wide(std::string_view text);
[[nodiscard]] std::string utf8(std::wstring_view text);
// Reads a whole file into reused storage. A file longer than `limit` bytes is an error, so a
// parser never sees a cut text.
[[nodiscard]] Result<void> read_file(const Path &path, std::size_t limit, std::string &out);
// Reads a sysfs attribute (at most one page) without its line end.
[[nodiscard]] Result<std::string> read_attribute(const Path &path);
// The sorted names in a directory. A directory with more than `limit` entries is an error.
[[nodiscard]] Result<std::vector<std::string>> list_directory(const Path &path, std::size_t limit);
// False when the path is not there. A failure of the check itself is an error.
[[nodiscard]] Result<bool> path_exists(const Path &path);
class FileDescriptor {
  public:
    explicit FileDescriptor(int value = -1) noexcept : value_(value) {}
    ~FileDescriptor();
    FileDescriptor(const FileDescriptor &) = delete;
    FileDescriptor &operator=(const FileDescriptor &) = delete;
    FileDescriptor(FileDescriptor &&other) noexcept : value_(std::exchange(other.value_, -1)) {}
    FileDescriptor &operator=(FileDescriptor &&other) noexcept;
    void reset(int value = -1) noexcept;
    [[nodiscard]] int get() const noexcept {
        return value_;
    }
    explicit operator bool() const noexcept {
        return value_ >= 0;
    }

  private:
    int value_{-1};
};
} // namespace loadbar::linux_os
