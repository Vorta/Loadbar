// Linux only. The guard leaves an empty translation unit for the Windows clang-tidy target,
// which reads every .cpp file under src/ and tests/ with Windows flags.
#if defined(__linux__)
#include "platform/linux/system.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <fcntl.h>
#include <format>
#include <optional>
#include <system_error>
#include <unistd.h>

namespace loadbar::linux_os {
namespace {
constexpr std::size_t kAttributeLimit = 4096;
constexpr char32_t kReplacement = 0xFFFD;
std::size_t sequence_length(unsigned char lead) noexcept {
    if (lead < 0x80) {
        return 1;
    }
    if (lead >= 0xC2 && lead <= 0xDF) {
        return 2;
    }
    if (lead >= 0xE0 && lead <= 0xEF) {
        return 3;
    }
    if (lead >= 0xF0 && lead <= 0xF4) {
        return 4;
    }
    return 0;
}
// Decodes one complete sequence. Overlong forms, surrogates and values above U+10FFFF are invalid.
std::optional<char32_t> decode(std::string_view bytes) noexcept {
    const auto lead = static_cast<unsigned char>(bytes.front());
    if (bytes.size() == 1) {
        return lead;
    }
    auto value = static_cast<std::uint32_t>(lead & (0xFFU >> (bytes.size() + 1)));
    for (const char byte : bytes.substr(1)) {
        const auto next = static_cast<unsigned char>(byte);
        if ((next & 0xC0U) != 0x80U) {
            return std::nullopt;
        }
        value = (value << 6U) | (next & 0x3FU);
    }
    constexpr std::array<std::uint32_t, 5> minimum{0, 0, 0x80, 0x800, 0x10000};
    if (value < minimum[bytes.size()] || value > 0x10FFFF || (value >= 0xD800 && value <= 0xDFFF)) {
        return std::nullopt;
    }
    return static_cast<char32_t>(value);
}
} // namespace
std::wstring error_text(const Error &error) {
    if (error.code == 0) {
        return std::format(L"{} (invalid data)", error.operation);
    }
    const auto message = wide(std::generic_category().message(error.code));
    return std::format(L"{} (errno {}: {})", error.operation, error.code, message);
}
std::wstring wide(std::string_view text) {
    std::wstring result;
    result.reserve(text.size());
    while (!text.empty()) {
        const auto length = sequence_length(static_cast<unsigned char>(text.front()));
        std::optional<char32_t> value;
        if (length != 0 && length <= text.size()) {
            value = decode(text.substr(0, length));
        }
        // An invalid lead or continuation byte costs one byte, so decoding always advances.
        result.push_back(static_cast<wchar_t>(value.value_or(kReplacement)));
        text.remove_prefix(value ? length : 1);
    }
    return result;
}
std::string utf8(std::wstring_view text) {
    std::string result;
    result.reserve(text.size());
    for (const wchar_t character : text) {
        auto value = static_cast<std::uint32_t>(character);
        if (value > 0x10FFFF || (value >= 0xD800 && value <= 0xDFFF)) {
            value = kReplacement;
        }
        if (value < 0x80) {
            result.push_back(static_cast<char>(value));
        } else if (value < 0x800) {
            result.push_back(static_cast<char>(0xC0U | (value >> 6U)));
            result.push_back(static_cast<char>(0x80U | (value & 0x3FU)));
        } else if (value < 0x10000) {
            result.push_back(static_cast<char>(0xE0U | (value >> 12U)));
            result.push_back(static_cast<char>(0x80U | ((value >> 6U) & 0x3FU)));
            result.push_back(static_cast<char>(0x80U | (value & 0x3FU)));
        } else {
            result.push_back(static_cast<char>(0xF0U | (value >> 18U)));
            result.push_back(static_cast<char>(0x80U | ((value >> 12U) & 0x3FU)));
            result.push_back(static_cast<char>(0x80U | ((value >> 6U) & 0x3FU)));
            result.push_back(static_cast<char>(0x80U | (value & 0x3FU)));
        }
    }
    return result;
}
Result<void> read_file(const Path &path, std::size_t limit, std::string &out) {
    out.clear();
    const int descriptor = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    const int open_error = errno;
    const FileDescriptor file(descriptor);
    if (!file) {
        return std::unexpected(Error{L"Open " + wide(path.native()), open_error});
    }
    // One byte above the limit shows that the file is longer than the limit.
    out.resize(std::min(limit + 1, std::max<std::size_t>(out.capacity(), 4096)));
    std::size_t size = 0;
    while (size <= limit) {
        if (size == out.size()) {
            out.resize(std::min(limit + 1, out.size() * 2));
        }
        const auto count = ::read(file.get(), out.data() + size, out.size() - size);
        const int read_error = errno;
        if (count < 0 && read_error == EINTR) {
            continue;
        }
        if (count < 0) {
            out.clear();
            return std::unexpected(Error{L"Read " + wide(path.native()), read_error});
        }
        if (count == 0) {
            out.resize(size);
            return {};
        }
        size += static_cast<std::size_t>(count);
    }
    out.clear();
    return std::unexpected(Error{L"Read " + wide(path.native()) + L" over the size limit", EFBIG});
}
Result<std::string> read_attribute(const Path &path) {
    std::string text;
    if (auto read = read_file(path, kAttributeLimit, text); !read) {
        return std::unexpected(std::move(read.error()));
    }
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) {
        text.pop_back();
    }
    return text;
}
Result<std::vector<std::string>> list_directory(const Path &path, std::size_t limit) {
    std::error_code code;
    std::filesystem::directory_iterator entry(path, code);
    std::vector<std::string> names;
    for (; !code && entry != std::filesystem::directory_iterator(); entry.increment(code)) {
        if (names.size() == limit) {
            auto operation = L"List " + wide(path.native()) + L" over the limit";
            return std::unexpected(Error{std::move(operation), E2BIG});
        }
        names.push_back(entry->path().filename().native());
    }
    if (code) {
        return std::unexpected(Error{L"List " + wide(path.native()), code.value()});
    }
    std::ranges::sort(names);
    return names;
}
Result<bool> path_exists(const Path &path) {
    std::error_code code;
    const bool found = std::filesystem::exists(path, code);
    if (code) {
        return std::unexpected(Error{L"Find " + wide(path.native()), code.value()});
    }
    return found;
}
FileDescriptor::~FileDescriptor() {
    reset();
}
FileDescriptor &FileDescriptor::operator=(FileDescriptor &&other) noexcept {
    if (this != &other) {
        reset(std::exchange(other.value_, -1));
    }
    return *this;
}
void FileDescriptor::reset(int value) noexcept {
    if (value_ >= 0) {
        // Linux releases the descriptor also when close reports an error, so never retry it.
        static_cast<void>(::close(value_));
    }
    value_ = value;
}
} // namespace loadbar::linux_os
#endif
