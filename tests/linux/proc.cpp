// Linux only. The guard leaves an empty translation unit for the Windows clang-tidy target,
// which reads every .cpp file under src/ and tests/ with Windows flags.
#if defined(__linux__)
#include "telemetry/linux/proc.hpp"
#include "fixture.hpp"
#include "platform/linux/system.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace {
using loadbar::linux_test::kRouteHeader;
using loadbar::linux_test::require;
namespace os = loadbar::linux_os;

void number_tests() {
    const auto number = [](std::string_view text) { return os::parse_number(text, os::kAnyU64); };
    require(number("42") == 42U && !number(""), "Plain number");
    require(!number(" 1") && !number("1 ") && !number("-1"), "A number has no space and no sign");
    require(number("18446744073709551615") && !number("12x") && !number("18446744073709551616"),
            "A number has no suffix and fits 64 bits");
    const auto hex = [](std::string_view text) { return os::parse_hex(text, os::kAnyU64, 8); };
    require(hex("00000201") == 0x201U && !hex("0x000001") && !hex("000000201"),
            "A hexadecimal number has no more digits than its width");
    require(os::parse_signed("-5", {-5, 5}) == -5 && !os::parse_signed("6", {-5, 5}) &&
                !os::parse_signed("-6", {-5, 5}),
            "Signed number in its range");
    // Each value outside the kernel type is malformed.
    require(os::parse_interface_index("2147483647") && !os::parse_interface_index("2147483648") &&
                !os::parse_interface_index("0"),
            "An interface index is an int above zero");
    require(os::parse_number("65535", os::kLinkType) && !os::parse_number("65536", os::kLinkType),
            "A link type is an unsigned short");
    require(os::parse_number("4095", os::kDeviceMajor) &&
                !os::parse_number("4096", os::kDeviceMajor) &&
                os::parse_number("1048575", os::kDeviceMinor) &&
                !os::parse_number("1048576", os::kDeviceMinor),
            "A device number has a 12-bit major and a 20-bit minor");
}
void cpu_list_tests() {
    const auto list = os::parse_cpu_list("0-3,8,10-11");
    const std::vector<unsigned> expected{0, 1, 2, 3, 8, 10, 11};
    require(list && *list == expected, "CPU list with ranges");
    require(os::parse_cpu_list("") && os::parse_cpu_list("")->empty(), "Empty CPU list");
    require(os::parse_cpu_list("12-21,0-11")->size() == 22, "CPU list order does not matter");
    for (const auto *text : {"3-1", "1,1", "a", "0-65536", "1,", "-1", "0--1"}) {
        require(!os::parse_cpu_list(text), "Malformed CPU list");
    }
}
void proc_stat_tests() {
    const std::string text = "cpu  10 0 10 80 0 0 0 0 0 0\n"
                             "cpu1 7 1 2 50 3 4 5 6 2 1\n"
                             "cpu0 1 2 3 4 5 6 7 8 9 10\n"
                             "intr 12345 0 0\n"
                             "ctxt 99\n"
                             "cpu2 1 2 3 4 5 6 7 8 9 10 11\n";
    std::vector<os::CpuLine> lines;
    require(os::parse_proc_stat(text, lines).has_value() && lines.size() == 3,
            "Per-CPU lines of /proc/stat");
    // Busy is user, nice, system, irq, softirq and steal; guest is already in user and nice.
    require(lines[0].cpu == 0 && lines[0].times.busy == 1 + 2 + 3 + 6 + 7 + 8, "Busy CPU time");
    require(lines[0].times.total == lines[0].times.busy + 4 + 5, "Total CPU time");
    const std::array<std::uint64_t, 8> counters{1, 2, 3, 4, 5, 6, 7, 8};
    require(lines[0].times.counters == counters, "The eight counters stay apart");
    require(lines[1].cpu == 1 && lines[1].times.busy == 25 && lines[1].times.total == 78,
            "Lines are sorted by CPU number");
    require(lines[2].cpu == 2 && lines[2].times.total == 36, "A later numeric field is accepted");
    const std::string limit = "cpu0 18446744073709551615 1 0 0 0 0 0 0 0 0\n";
    for (const auto *bad : {"cpu0 1 2 3 4 5 6 7 8 9\n", "cpu0 1 2 3 x 5 6 7 8 9 10\n",
                            "cpu0 1 2 3 4 5 6 7 8 9 10 x\n", ""}) {
        require(!os::parse_proc_stat(bad, lines), "Malformed /proc/stat");
    }
    for (const auto *bad : {"cpu 1 2 3 4 5 6 7 8 9 10\n", "cpuX 1 2 3 4 5 6 7 8 9 10\n"}) {
        require(!os::parse_proc_stat(bad, lines), "No valid per-CPU line in /proc/stat");
    }
    const std::string twice = "cpu0 1 1 1 1 1 1 1 1 1 1\ncpu0 1 1 1 1 1 1 1 1 1 1\n";
    require(!os::parse_proc_stat(twice, lines), "A CPU that appears twice");
    require(!os::parse_proc_stat(limit, lines), "Overflow of the busy CPU time");
}
void meminfo_tests() {
    const auto info = os::parse_meminfo("MemTotal:       63947300 kB\n"
                                        "MemFree:        10000000 kB\n"
                                        "MemAvailable:   51000000 kB\n");
    require(info && info->total == 63947300ULL * 1024 && info->available == 51000000ULL * 1024,
            "MemTotal and MemAvailable in bytes");
    for (const auto *bad :
         {"MemTotal: 1 kB\n", "MemTotal: 1 MB\nMemAvailable: 1 kB\n",
          "MemTotal: 1 kB\nMemTotal: 1 kB\nMemAvailable: 1 kB\n",
          "MemTotal: x kB\nMemAvailable: 1 kB\n", "MemTotal: 1 kB extra\nMemAvailable: 1 kB\n"}) {
        require(!os::parse_meminfo(bad), "Malformed /proc/meminfo");
    }
}
void diskstats_tests() {
    const std::string text =
        " 259       0 nvme0n1 1000 10 2048 500 300 5 4096 700 0 900 1200 0 0 0 0 20 30\n"
        " 259       1 nvme0n1p1 10 0 80 5 0 0 0 0 0 5 5 0 0 0 0 0 0\n"
        "\n"
        "   7       0 loop0 1 2 3 4 5 6 7 8 9 10 11\n";
    std::vector<os::DiskLine> lines;
    require(os::parse_diskstats(text, lines).has_value() && lines.size() == 3,
            "All lines of /proc/diskstats");
    const auto &disk = lines[0];
    require(disk.major == 259 && disk.minor == 0 && disk.name == "nvme0n1", "Disk number");
    require(disk.sectors_read == 2048 && disk.sectors_written == 4096 && disk.io_ticks == 900,
            "Disk counters");
    require(lines[2].io_ticks == 10, "Eleven counters are enough");
    require(os::parse_diskstats("8 0 sda 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15\n", lines) &&
                lines[0].io_ticks == 10,
            "The fifteen counters of Linux 4.18");
    for (const auto *bad :
         {"259 0 nvme0n1 1 2 3 4 5 6 7 8 9 10\n", "259 0 nvme0n1 1 2 3 4 5 6 7 8 9 10 x\n",
          "259 x nvme0n1 1 2 3 4 5 6 7 8 9 10 11\n", "4096 0 sda 1 2 3 4 5 6 7 8 9 10 11\n",
          "8 0 sda 1 2 3 4 5 6 7 8 9 10 11\n8 0 sdb 1 2 3 4 5 6 7 8 9 10 11\n",
          "8 0 sda 1 2 3 4 5 6 7 8 9 10 11\n8 1 sda 1 2 3 4 5 6 7 8 9 10 11\n",
          // Records with 0:0 are not compared by number, but their names are.
          "0 0 nvme0c0n1 1 2 3 4 5 6 7 8 9 10 11\n0 0 nvme0c0n1 1 2 3 4 5 6 7 8 9 10 11\n",
          "8 0 sda 1 2 3 4 5 6 7 8 9 10 11 12 13 14\n",
          "8 0 sda 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16\n",
          "8 0 sda 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 x\n"}) {
        require(!os::parse_diskstats(bad, lines), "Malformed /proc/diskstats");
    }
}
void route_tests() {
    const auto ipv4 = os::parse_ipv4_routes(
        "Iface\tDestination\tGateway \tFlags\tRefCnt\tUse\tMetric\tMask\t\tMTU\tWindow\tIRTT\n"
        "wlan0\t00000000\t0100A8C0\t0003\t0\t0\t600\t00000000\t0\t0\t0\n"
        "wlan0\t0000A8C0\t00000000\t0001\t0\t0\t600\t00FFFFFF\t0\t0\t0\n"
        "eth0\t00000000\t0100A8C0\t0002\t0\t0\t100\t00000000\t0\t0\t0\n"
        "tun0\t00000000\t00000000\t0201\t0\t0\t50\t00000000\t0\t0\t0\n");
    require(ipv4 && ipv4->size() == 1, "Only default routes that are up and not reject");
    require((*ipv4)[0].device == "wlan0" && (*ipv4)[0].metric == 600, "IPv4 default route");
    require(!os::parse_ipv4_routes("wlan0\t00000000\t0\t0003\t0\t0\t600\t00000000\n"),
            "The IPv4 route table has a header");
    require(!os::parse_ipv4_routes("Iface\tDestination\tGateway\tFlags\n"),
            "The header has the eleven columns");
    const std::string header = kRouteHeader;
    const auto large = os::parse_ipv4_routes(
        header + "eth0\t00000000\t0100A8C0\t0003\t0\t0\t-1\t00000000\t0\t0\t0\n");
    require(large && large->size() == 1 && (*large)[0].metric == 4294967295U,
            "Linux before 6.14 writes a metric above 2147483647 as a negative number");
    // Linux 6.14 and later write the metric with "%u". The third record is not a default route,
    // and its metric must not fail the read.
    const auto unsigned_metrics = os::parse_ipv4_routes(
        header + "eth0\t00000000\t0100A8C0\t0003\t0\t0\t2147483648\t00000000\t0\t0\t0\n"
                 "eth1\t00000000\t0100A8C0\t0003\t0\t0\t4294967295\t00000000\t0\t0\t0\n"
                 "eth2\t0000A8C0\t00000000\t0001\t0\t0\t4294967295\t00FFFFFF\t0\t0\t0\n");
    require(unsigned_metrics && unsigned_metrics->size() == 2 &&
                (*unsigned_metrics)[0].metric == 2147483648U &&
                (*unsigned_metrics)[1].metric == 4294967295U,
            "Linux 6.14 and later write the metric as an unsigned number");
    // A missing metric, an extra field, fields that are not numbers or do not fit, and fields with
    // another width than "%08X" and "%04X" (a mask of six digits, flags of three digits).
    for (const auto *bad : {"eth0\t00000000\t0100A8C0\t0003\t0\t0\t\t00000000\t0\t0\t0\n",
                            "eth0\t00000000\t0100A8C0\t0003\t0\t0\t9\t000000\t0\t0\t0\n",
                            "eth0\t00000000\t0100A8C0\t003\t0\t0\t9\t00000000\t0\t0\t0\n",
                            "eth0\t00000000\t0100A8C0\t0003\t0\t4294967296\t9\t00000000\t0\t0\t0\n",
                            "eth0\t00000000\t0100A8C0\t0003\t0\t0\t9\t00000000\t0\t0\t0\t0\n",
                            "eth0\t00000000\t0100A8C0\t0003\t0\t0\t9\t00000000\tx\t0\t0\n",
                            "eth0\t00000000\tzz\t0003\t0\t0\t9\t00000000\t0\t0\t0\n",
                            "eth0\t00000000\t0100A8C0\t0003\t0\t0\t4294967296\t00000000\t0\t0\t0\n",
                            "br0\t00000000\t0100A8C0\t0003\t0\t0\t-2147483649\t00000000\t0\t0\t0\n",
                            "eth0\t00000000\t0100A8C0\t0003\t0\t0\t9\t00000000\t2147483648\t0\t0\n",
                            "eth0\t100000000\t0100A8C0\t0003\t0\t0\t9\t00000000\t0\t0\t0\n"}) {
        require(!os::parse_ipv4_routes(header + bad), "Malformed IPv4 route");
    }
}
} // namespace

void run_linux_proc_tests() {
    number_tests();
    cpu_list_tests();
    proc_stat_tests();
    meminfo_tests();
    diskstats_tests();
    route_tests();
}
#endif
