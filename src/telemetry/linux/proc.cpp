// Linux only. The guard leaves an empty translation unit for the Windows clang-tidy target,
// which reads every .cpp file under src/ and tests/ with Windows flags.
#if defined(__linux__)
#include "telemetry/linux/proc.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <limits>
#include <utility>

namespace loadbar::linux_os {
namespace {
constexpr std::size_t kMaximumLines = 65536;
constexpr std::uint64_t kRouteUp = 0x0001;
constexpr std::uint64_t kRouteReject = 0x0200;
constexpr std::array<std::size_t, 6> kBusyFields{0, 1, 2, 5, 6, 7};
constexpr std::uint64_t kMaximumKibibytes = std::numeric_limits<std::uint64_t>::max() / 1024;
// The CPU numbers that this code stores.
constexpr Range kCpuNumber{0, kMaximumCpus - 1};
// Takes the next field that spaces or tabs separate; empty at the end of the line.
std::string_view next_field(std::string_view &line) noexcept {
    const auto start = line.find_first_not_of(" \t");
    if (start == std::string_view::npos) {
        line = {};
        return {};
    }
    line.remove_prefix(start);
    const auto end = std::min(line.find_first_of(" \t"), line.size());
    const auto field = line.substr(0, end);
    line.remove_prefix(end);
    return field;
}
// Takes the next line without its line end.
std::optional<std::string_view> next_line(std::string_view &text) noexcept {
    if (text.empty()) {
        return std::nullopt;
    }
    const auto end = std::min(text.find('\n'), text.size());
    const auto line = text.substr(0, end);
    text.remove_prefix(std::min(end + 1, text.size()));
    return line;
}
Error invalid(std::wstring operation) {
    return Error{std::move(operation), 0};
}
// The only conversion of text to a number. The range is part of each call.
template <class T>
std::optional<T> parse(std::string_view text, int base, T minimum, T maximum) noexcept {
    T value{};
    const auto *end = text.data() + text.size();
    const auto [stop, error] = std::from_chars(text.data(), end, value, base);
    if (text.empty() || error != std::errc{} || stop != end || value < minimum || value > maximum) {
        return std::nullopt;
    }
    return value;
}
bool add(std::uint64_t &sum, std::uint64_t value) noexcept {
    if (value > std::numeric_limits<std::uint64_t>::max() - sum) {
        return false;
    }
    sum += value;
    return true;
}
// Reads the rest of a line as numbers and keeps the first N. Returns the count of fields, or no
// value when a field is not a number.
template <std::size_t N>
std::optional<std::size_t> read_numbers(std::string_view rest,
                                        std::array<std::uint64_t, N> &fields) noexcept {
    std::size_t count = 0;
    for (auto field = next_field(rest); !field.empty(); field = next_field(rest)) {
        // The widest field of /proc/stat (u64) and of /proc/diskstats (unsigned long).
        const auto value = parse_number(field, kAnyU64);
        if (!value) {
            return std::nullopt;
        }
        if (count < N) {
            fields[count] = *value;
        }
        ++count;
    }
    return count;
}
// The printf conversions of /proc/net/route: %X, %d and %u of 32-bit values.
constexpr Range kU32{0, std::numeric_limits<std::uint32_t>::max()};
constexpr SignedRange kS32{std::numeric_limits<std::int32_t>::min(),
                           std::numeric_limits<std::int32_t>::max()};
// fib_info::fib_priority is a u32. Linux before 6.14 writes it with "%d", so a value above
// 2147483647 is negative. Linux 6.14 and later write it with "%u". Both forms are valid.
constexpr SignedRange kRouteMetric{std::numeric_limits<std::int32_t>::min(),
                                   std::numeric_limits<std::uint32_t>::max()};
std::optional<std::int64_t> signed32(std::string_view text) noexcept {
    return parse_signed(text, kS32);
}
bool unsigned32(std::string_view text) noexcept {
    return parse_number(text, kU32).has_value();
}
} // namespace
std::optional<std::uint64_t> parse_number(std::string_view text, Range range) noexcept {
    return parse<std::uint64_t>(text, 10, range.minimum, range.maximum);
}
std::optional<std::uint64_t> parse_hex(std::string_view text, Range range,
                                       std::size_t digits) noexcept {
    if (text.size() != digits) {
        return std::nullopt;
    }
    return parse<std::uint64_t>(text, 16, range.minimum, range.maximum);
}
std::optional<std::int64_t> parse_signed(std::string_view text, SignedRange range) noexcept {
    return parse<std::int64_t>(text, 10, range.minimum, range.maximum);
}
std::optional<std::uint64_t> parse_interface_index(std::string_view text) noexcept {
    return parse_number(text, kInterfaceIndex);
}
Result<std::vector<unsigned>> parse_cpu_list(std::string_view text) {
    std::vector<unsigned> result;
    while (!text.empty()) {
        const auto comma = text.find(',');
        const auto range = text.substr(0, comma);
        text = comma == std::string_view::npos ? std::string_view{} : text.substr(comma + 1);
        if (comma != std::string_view::npos && text.empty()) {
            return std::unexpected(invalid(L"Parse CPU list (a comma at the end)"));
        }
        const auto dash = range.find('-');
        const auto first = parse_number(range.substr(0, dash), kCpuNumber);
        auto last = first;
        if (dash != std::string_view::npos) {
            last = parse_number(range.substr(dash + 1), kCpuNumber);
        }
        const bool valid = first && last && *first <= *last;
        if (!valid || result.size() + (*last - *first) >= kMaximumCpus) {
            return std::unexpected(invalid(L"Parse CPU list"));
        }
        for (auto cpu = *first; cpu <= *last; ++cpu) {
            result.push_back(static_cast<unsigned>(cpu));
        }
    }
    std::ranges::sort(result);
    if (std::ranges::adjacent_find(result) != result.end()) {
        return std::unexpected(invalid(L"Parse CPU list (a CPU appears twice)"));
    }
    return result;
}
Result<void> parse_proc_stat(std::string_view text, std::vector<CpuLine> &out) {
    out.clear();
    while (const auto line = next_line(text)) {
        auto rest = *line;
        const auto name = next_field(rest);
        if (!name.starts_with("cpu") || name.size() == 3) {
            continue;
        }
        const auto cpu = parse_number(name.substr(3), kCpuNumber);
        // user, nice, system, idle, iowait, irq, softirq, steal, guest and guest_nice. Linux
        // writes these ten since 2.6.33. A shorter line lost a field, so its counters moved. A
        // later field is accepted when it is a number.
        std::array<std::uint64_t, 10> fields{};
        const auto count = read_numbers(rest, fields);
        CpuTimes times;
        std::copy_n(fields.begin(), times.counters.size(), times.counters.begin());
        bool valid = cpu && count && *count >= fields.size() && out.size() < kMaximumCpus;
        for (const auto index : kBusyFields) {
            valid = valid && add(times.busy, fields[index]);
        }
        times.total = times.busy;
        valid = valid && add(times.total, fields[3]) && add(times.total, fields[4]);
        if (!valid) {
            return std::unexpected(invalid(L"Parse /proc/stat CPU line"));
        }
        out.push_back({static_cast<unsigned>(*cpu), times});
    }
    if (out.empty()) {
        return std::unexpected(invalid(L"Parse /proc/stat (no per-CPU line)"));
    }
    std::ranges::sort(out, {}, &CpuLine::cpu);
    if (std::ranges::adjacent_find(out, {}, &CpuLine::cpu) != out.end()) {
        return std::unexpected(invalid(L"Parse /proc/stat (a CPU appears twice)"));
    }
    return {};
}
Result<MemoryInfo> parse_meminfo(std::string_view text) {
    std::optional<std::uint64_t> total, available;
    while (const auto line = next_line(text)) {
        auto rest = *line;
        const auto key = next_field(rest);
        std::optional<std::uint64_t> *target = nullptr;
        if (key == "MemTotal:") {
            target = &total;
        } else if (key == "MemAvailable:") {
            target = &available;
        } else {
            continue;
        }
        const auto value = parse_number(next_field(rest), {0, kMaximumKibibytes});
        const auto unit = next_field(rest);
        const bool valid = value && unit == "kB" && next_field(rest).empty();
        if (!valid || target->has_value()) {
            return std::unexpected(invalid(L"Parse /proc/meminfo line"));
        }
        *target = *value * 1024;
    }
    if (!total || !available) {
        return std::unexpected(invalid(L"Parse /proc/meminfo (no MemTotal or MemAvailable)"));
    }
    return MemoryInfo{*total, *available};
}
Result<void> parse_diskstats(std::string_view text, std::vector<DiskLine> &out) {
    out.clear();
    while (const auto line = next_line(text)) {
        auto rest = *line;
        if (rest.find_first_not_of(" \t") == std::string_view::npos) {
            continue;
        }
        const auto major = parse_number(next_field(rest), kDeviceMajor);
        const auto minor = parse_number(next_field(rest), kDeviceMinor);
        const auto name = next_field(rest);
        // Linux writes 11 counters, 15 since 4.18 and 17 since 5.5. A record with another count
        // lost a field, so its counters moved. Each counter is a number, also an unused one.
        std::array<std::uint64_t, 11> fields{};
        const auto count = read_numbers(rest, fields);
        const bool known = count && (*count == 11 || *count == 15 || *count >= 17);
        const bool valid = major && minor && !name.empty() && known && out.size() < kMaximumLines;
        if (!valid) {
            return std::unexpected(invalid(L"Parse /proc/diskstats line"));
        }
        DiskLine disk{static_cast<unsigned>(*major), static_cast<unsigned>(*minor), name};
        disk.sectors_read = fields[2];
        disk.sectors_written = fields[6];
        disk.io_ticks = fields[9];
        out.push_back(disk);
    }
    // The kernel writes each disk one time, so a second record with a number or a name makes
    // the text malformed. Linux before 6.1 gives no device number to a hidden disk (an NVMe
    // multipath path), so its record has 0:0. The number check does not compare such records.
    const auto twice = [&out](auto projection, auto compared) {
        std::vector<decltype(projection(out.front()))> keys;
        keys.reserve(out.size());
        for (const auto &disk : out) {
            if (compared(disk)) {
                keys.push_back(projection(disk));
            }
        }
        std::ranges::sort(keys);
        return std::ranges::adjacent_find(keys) != keys.end();
    };
    const auto number = [](const DiskLine &disk) { return std::pair{disk.major, disk.minor}; };
    const auto name = [](const DiskLine &disk) { return disk.name; };
    const auto numbered = [](const DiskLine &disk) { return disk.major != 0 || disk.minor != 0; };
    const auto each = [](const DiskLine &) { return true; };
    if (twice(number, numbered) || twice(name, each)) {
        return std::unexpected(invalid(L"Parse /proc/diskstats (a disk appears twice)"));
    }
    return {};
}
Result<std::vector<DefaultRoute>> parse_ipv4_routes(std::string_view text) {
    // Linux writes each record as "%s\t%08X\t%08X\t%04X\t%d\t%u\t%d\t%08X\t%d\t%u\t%u". Linux
    // 6.14 and later write the metric (the seventh field) with "%u".
    constexpr std::array<std::string_view, 11> columns{"Iface",  "Destination", "Gateway", "Flags",
                                                       "RefCnt", "Use",         "Metric",  "Mask",
                                                       "MTU",    "Window",      "IRTT"};
    std::vector<DefaultRoute> result;
    const auto header = next_line(text);
    auto names = header.value_or(std::string_view{});
    bool known = header.has_value();
    for (const auto column : columns) {
        known = known && next_field(names) == column;
    }
    if (!known || !next_field(names).empty()) {
        return std::unexpected(invalid(L"Parse /proc/net/route header"));
    }
    while (const auto line = next_line(text)) {
        auto rest = *line;
        std::array<std::string_view, columns.size()> fields{};
        for (auto &field : fields) {
            field = next_field(rest);
        }
        if (fields[0].empty()) {
            continue;
        }
        // A missing field moves the later ones, so the record must be complete. The flags are
        // RTF_UP, RTF_GATEWAY, RTF_HOST and RTF_REJECT (fib_flag_trans), so "%04X" writes four
        // digits.
        const auto destination = parse_hex(fields[1], kU32, 8);
        const auto flags = parse_hex(fields[3], kU32, 4);
        const auto metric = parse_signed(fields[6], kRouteMetric);
        const auto mask = parse_hex(fields[7], kU32, 8);
        bool valid = next_field(rest).empty() && destination && parse_hex(fields[2], kU32, 8);
        valid = valid && flags && signed32(fields[4]) && unsigned32(fields[5]);
        valid = valid && metric && mask && signed32(fields[8]);
        valid = valid && unsigned32(fields[9]) && unsigned32(fields[10]);
        if (!valid || result.size() >= kMaximumLines) {
            return std::unexpected(invalid(L"Parse /proc/net/route line"));
        }
        const bool usable = (*flags & kRouteUp) != 0 && (*flags & kRouteReject) == 0;
        if (*destination == 0 && *mask == 0 && usable) {
            // A negative metric is the "%d" form of a value above 2147483647.
            result.push_back({std::string(fields[0]), static_cast<std::uint32_t>(*metric)});
        }
    }
    return result;
}
std::optional<LinkState> parse_link_state(std::string_view text) noexcept {
    constexpr std::array<std::string_view, 7> names{
        "unknown", "notpresent", "down", "lowerlayerdown", "testing", "dormant", "up"};
    const auto found = std::ranges::find(names, text);
    if (found == names.end()) {
        return std::nullopt;
    }
    return static_cast<LinkState>(found - names.begin());
}
} // namespace loadbar::linux_os
#endif
