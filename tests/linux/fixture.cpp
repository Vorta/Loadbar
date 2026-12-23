// Linux only. The guard leaves an empty translation unit for the Windows clang-tidy target,
// which reads every .cpp file under src/ and tests/ with Windows flags.
#if defined(__linux__)
#include "fixture.hpp"

#include "platform/linux/system.hpp"

#include <algorithm>
#include <format>
#include <fstream>
#include <stdexcept>
#include <string>
#include <utility>

#include <fcntl.h>
#include <sys/socket.h>
#include <sys/un.h>

namespace loadbar::linux_test {
namespace {
std::filesystem::path &fixture_base() {
    static std::filesystem::path base;
    return base;
}
// Never a relative path: the constructor removes the folder before it creates it again.
std::filesystem::path fixture_folder(std::string_view name) {
    if (!fixture_base().is_absolute() || name.empty()) {
        throw std::runtime_error("The fixture folder is not set");
    }
    return fixture_base() / name;
}
} // namespace
void require(bool condition, const char *message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}
void set_fixture_base(std::filesystem::path base) {
    fixture_base() = std::move(base);
}
Tree::Tree(std::string_view name) : root_(fixture_folder(name)) {
    std::filesystem::remove_all(root_);
    std::filesystem::create_directories(root_);
}
void Tree::write(std::string_view path, std::string_view text) const {
    const auto file = root_ / path;
    std::filesystem::create_directories(file.parent_path());
    std::ofstream stream(file, std::ios::binary | std::ios::trunc);
    stream << text;
    require(static_cast<bool>(stream), "Cannot write a fixture file");
}
void Tree::folder(std::string_view path) const {
    std::filesystem::create_directories(root_ / path);
}
void Tree::link(std::string_view path, std::string_view target) const {
    const auto file = root_ / path;
    std::filesystem::create_directories(file.parent_path());
    std::filesystem::create_symlink(target, file);
}
void Tree::socket(std::string_view path) const {
    const auto file = root_ / path;
    std::filesystem::create_directories(file.parent_path());
    // A socket address has room for 107 bytes, so the bind goes through the folder descriptor.
    const linux_os::FileDescriptor folder(
        ::open(file.parent_path().c_str(), O_PATH | O_DIRECTORY | O_CLOEXEC));
    const linux_os::FileDescriptor endpoint(::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0));
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    const auto name = std::format("/proc/self/fd/{}/{}", folder.get(), file.filename().native());
    require(folder && endpoint && name.size() < sizeof address.sun_path, "Make a fixture socket");
    std::ranges::copy(name, address.sun_path);
    const auto *generic = reinterpret_cast<const sockaddr *>(&address);
    require(::bind(endpoint.get(), generic, sizeof address) == 0, "Bind a fixture socket");
}
void Tree::remove(std::string_view path) const {
    std::filesystem::remove_all(root_ / path);
}
void write_machine(const Tree &tree) {
    const std::string cpu = "sys/devices/system/cpu/";
    tree.write(cpu + "online", "0-3\n");
    tree.write(cpu + "cpu0/topology/core_cpus_list", "0-1\n");
    tree.write(cpu + "cpu1/topology/core_cpus_list", "0-1\n");
    tree.write(cpu + "cpu2/topology/core_cpus_list", "2\n");
    tree.write(cpu + "cpu3/topology/core_cpus_list", "3\n");
    tree.write("sys/devices/cpu_core/cpus", "0-1\n");
    tree.write("sys/devices/cpu_atom/cpus", "2-3\n");

    const std::string disk = "sys/block/nvme0n1/";
    tree.write(disk + "size", "2000000000\n");
    tree.write(disk + "dev", "259:0\n");
    tree.write(disk + "diskseq", "1\n");
    tree.write(disk + "wwid", "eui.0200000000000001\n");
    tree.write(disk + "device/model", "Example SSD 1TB          \n");
    tree.write(disk + "device/device/power/runtime_status", "active\n");
    const std::string sensors = disk + "device/hwmon4/";
    tree.write(sensors + "name", "nvme\n");
    tree.write(sensors + "temp1_label", "Composite\n");
    tree.write(sensors + "temp1_input", "32850\n");
    tree.write(sensors + "temp1_max", "85850\n");
    tree.write(sensors + "temp1_crit", "87850\n");
    tree.write(sensors + "temp2_label", "Sensor 1\n");
    tree.write(sensors + "temp2_input", "40850\n");
    tree.write("sys/block/loop0/size", "8\n");
    tree.write("sys/block/loop0/dev", "7:0\n");

    tree.write("sys/class/net/lo/type", "772\n");
    tree.write("sys/class/net/lo/ifindex", "1\n");
    tree.write("sys/class/net/lo/operstate", "unknown\n");
    const std::string wifi = "sys/class/net/wlan0/";
    tree.write(wifi + "type", "1\n");
    tree.write(wifi + "ifindex", "3\n");
    tree.write(wifi + "operstate", "up\n");
    tree.folder(wifi + "device");
    tree.write(wifi + "statistics/rx_bytes", "1000\n");
    tree.write(wifi + "statistics/tx_bytes", "500\n");
    std::string route = kRouteHeader;
    route += "wlan0\t00000000\t0100A8C0\t0003\t0\t0\t600\t00000000\t0\t0\t0\n";
    tree.write("proc/net/route", route);

    const std::string coretemp = "sys/class/hwmon/hwmon9/";
    tree.write(coretemp + "name", "coretemp\n");
    tree.write(coretemp + "temp1_label", "Package id 0\n");
    tree.write(coretemp + "temp1_input", "51000\n");
    tree.write(coretemp + "temp1_max", "110000\n");
    tree.write(coretemp + "temp1_crit", "110000\n");
    tree.write(coretemp + "temp2_label", "Core 0\n");
    tree.write(coretemp + "temp2_input", "48000\n");
    tree.write("sys/class/hwmon/hwmon4/name", "nvme\n");

    tree.write("proc/stat", proc_stat({{0, 0}, {0, 0}, {0, 0}, {0, 0}}));
    tree.write("proc/meminfo", "MemTotal: 16777216 kB\nMemAvailable: 4194304 kB\n");
    tree.write("proc/diskstats", diskstats(0, 0, 0));
}
std::string proc_stat(std::initializer_list<std::pair<unsigned, unsigned>> cpus) {
    std::string text = "cpu 0 0 0 0 0 0 0 0 0 0\n";
    unsigned number = 0;
    for (const auto &[busy, idle] : cpus) {
        text += std::format("cpu{} {} 0 0 {} 0 0 0 0 0 0\n", number++, busy, idle);
    }
    return text + "intr 0\nctxt 0\n";
}
std::string diskstats(unsigned read, unsigned written, unsigned ticks) {
    // Fields after the name: reads, merged reads, sectors read, read time, writes, merged
    // writes, sectors written, write time, I/O in flight, I/O time, weighted I/O time.
    auto text = std::format(" 259 0 nvme0n1 1 0 {} 1 1 0 {} 1 0 {} 2", read, written, ticks);
    text += " 0 0 0 0 0 0\n 259 1 nvme0n1p1 1 0 8 1 0 0 0 0 0 1 1 0 0 0 0 0 0\n";
    text += "   7 0 loop0 1 0 8 1 0 0 0 0 0 1 1\n";
    return text;
}
} // namespace loadbar::linux_test
#endif
