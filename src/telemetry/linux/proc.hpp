#pragma once

#include "platform/linux/system.hpp"

#include <array>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Pure parsers of kernel text. They read no file, so tests feed them malformed text directly.
namespace loadbar::linux_os {
inline constexpr std::size_t kMaximumCpus = 65536;
inline constexpr std::size_t kProcFileLimit = 1024 * 1024;
// The range of a number. Each parse states the range of its field, so no call can omit it. A
// value outside the range is malformed: the kernel cannot write it.
struct Range {
    std::uint64_t minimum{}, maximum{};
};
struct SignedRange {
    std::int64_t minimum{}, maximum{};
};
// u64 and unsigned long (64 bits on x86-64): counters, sizes and sector counts.
inline constexpr Range kAnyU64{0, std::numeric_limits<std::uint64_t>::max()};
// net_device::ifindex is an int above zero (include/linux/netdevice.h).
inline constexpr Range kInterfaceIndex{1, std::numeric_limits<std::int32_t>::max()};
// net_device::type is an unsigned short (include/linux/netdevice.h).
inline constexpr Range kLinkType{0, std::numeric_limits<std::uint16_t>::max()};
// dev_t is a u32 with a 20-bit minor (MINORBITS in include/linux/kdev_t.h), so the major has 12
// bits.
inline constexpr Range kDeviceMajor{0, (1U << 12U) - 1};
inline constexpr Range kDeviceMinor{0, (1U << 20U) - 1};
// gendisk::diskseq is a u64 (include/linux/blkdev.h).
inline constexpr Range kDiskSequence = kAnyU64;
// Plain numbers: no space, suffix or "0x" prefix, and a sign only where the type has one.
[[nodiscard]] std::optional<std::uint64_t> parse_number(std::string_view text,
                                                        Range range) noexcept;
// A field of the kernel format "%0<digits>X": exactly that number of hexadecimal digits.
[[nodiscard]] std::optional<std::uint64_t> parse_hex(std::string_view text, Range range,
                                                     std::size_t digits) noexcept;
[[nodiscard]] std::optional<std::int64_t> parse_signed(std::string_view text,
                                                       SignedRange range) noexcept;
// The `ifindex` of an interface. Discovery and the counter reader both use it.
[[nodiscard]] std::optional<std::uint64_t> parse_interface_index(std::string_view text) noexcept;
// A kernel CPU list such as "0-3,8,10-11", as sorted unique CPU numbers. Empty text is no CPU.
[[nodiscard]] Result<std::vector<unsigned>> parse_cpu_list(std::string_view text);
struct CpuTimes {
    // user, nice, system, idle, iowait, irq, softirq and steal. Each one can go back on its own.
    std::array<std::uint64_t, 8> counters{};
    std::uint64_t busy{}, total{};
};
struct CpuLine {
    unsigned cpu{};
    CpuTimes times;
};
// The per-CPU lines of /proc/stat, in clock ticks. Busy time is user, nice, system, irq, softirq
// and steal. Guest time is already part of user and nice time, so it is not added again. Each
// per-CPU line has at least ten fields, and each field is a number.
[[nodiscard]] Result<void> parse_proc_stat(std::string_view text, std::vector<CpuLine> &out);
struct MemoryInfo {
    std::uint64_t total{}, available{};
};
// MemTotal and MemAvailable of /proc/meminfo, in bytes (the kernel writes KiB as "kB").
[[nodiscard]] Result<MemoryInfo> parse_meminfo(std::string_view text);
struct DiskLine {
    unsigned major{}, minor{};
    // Borrowed from the parsed text; valid until that text changes.
    std::string_view name;
    // Sectors are 512-byte units on every device. io_ticks is milliseconds with I/O in flight.
    std::uint64_t sectors_read{}, sectors_written{}, io_ticks{};
};
// Each record has the device number, the name and 11, 15 or at least 17 counters, all numbers.
[[nodiscard]] Result<void> parse_diskstats(std::string_view text, std::vector<DiskLine> &out);
struct DefaultRoute {
    std::string device;
    std::uint32_t metric{};
};
// IPv4 default routes that are up and are not reject routes, from /proc/net/route. That file
// lists only the main routing table. /proc/net/ipv6_route lists all tables, so it is not used.
// The header and each record have the 11 columns of the kernel, and each number must be valid. The
// hexadecimal fields have the width of the kernel format ("%08X", flags "%04X").
[[nodiscard]] Result<std::vector<DefaultRoute>> parse_ipv4_routes(std::string_view text);
// The operational states of an interface (`operstate`, RFC 2863), in the order of the kernel.
enum class LinkState : std::uint8_t {
    unknown,
    notpresent,
    down,
    lowerlayerdown,
    testing,
    dormant,
    up
};
// One of the names that the kernel writes. Other text, also an empty text, is no state.
[[nodiscard]] std::optional<LinkState> parse_link_state(std::string_view text) noexcept;
} // namespace loadbar::linux_os
