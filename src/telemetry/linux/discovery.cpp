// Linux only. The guard leaves an empty translation unit for the Windows clang-tidy target,
// which reads every .cpp file under src/ and tests/ with Windows flags.
#if defined(__linux__)
#include "telemetry/linux/discovery.hpp"

#include "telemetry/linux/proc.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <filesystem>
#include <format>
#include <map>
#include <optional>
#include <span>
#include <system_error>
#include <utility>

namespace loadbar::linux_os {
namespace {
constexpr std::size_t kMaximumEntries = 4096;
constexpr std::size_t kMaximumDisks = 1024;
// The classes of the hybrid PMU lists, as in the first build. The model shows the higher class as
// P and the lower class as E. The low-power E-cores have the class of the other E-cores and the
// low_power mark, so the bar keeps two CPU groups.
constexpr unsigned kCoreClass = 1;
constexpr unsigned kAtomClass = 0;
// cacheinfo::level is an unsigned int (include/linux/cacheinfo.h).
constexpr Range kCacheLevel{0, std::numeric_limits<std::uint32_t>::max()};
std::size_t digits_end(std::string_view text) noexcept {
    std::size_t end = 0;
    while (end < text.size() && text[end] >= '0' && text[end] <= '9') {
        ++end;
    }
    return end;
}
// Orders "nvme2n1" before "nvme10n1". Kernel device names have no leading zeros.
bool natural_less(std::string_view left, std::string_view right) noexcept {
    while (!left.empty() && !right.empty()) {
        const auto left_digits = digits_end(left), right_digits = digits_end(right);
        if (left_digits != 0 && right_digits != 0) {
            const auto a = left.substr(0, left_digits), b = right.substr(0, right_digits);
            if (a.size() != b.size() || a != b) {
                return a.size() != b.size() ? a.size() < b.size() : a < b;
            }
            left.remove_prefix(left_digits);
            right.remove_prefix(right_digits);
            continue;
        }
        if (left.front() != right.front()) {
            return left.front() < right.front();
        }
        left.remove_prefix(1);
        right.remove_prefix(1);
    }
    return left.size() < right.size();
}
std::string trim(std::string text) {
    const auto first = text.find_first_not_of(" \t");
    if (first == std::string::npos) {
        return {};
    }
    text.erase(text.find_last_not_of(" \t") + 1);
    text.erase(0, first);
    return text;
}
Result<std::vector<unsigned>> read_cpu_list(const Path &path) {
    const auto text = read_attribute(path);
    if (!text) {
        return std::unexpected(text.error());
    }
    return parse_cpu_list(*text);
}
using RouteMetrics = std::map<std::string, std::uint32_t, std::less<>>;
// The lowest IPv4 default-route metric of each interface in the main routing table.
Result<RouteMetrics> read_routes(const Path &path) {
    std::string text;
    if (auto read = read_file(path, kProcFileLimit, text); !read) {
        return std::unexpected(std::move(read.error()));
    }
    const auto routes = parse_ipv4_routes(text);
    if (!routes) {
        return std::unexpected(routes.error());
    }
    RouteMetrics metrics;
    for (const auto &route : *routes) {
        const auto entry = metrics.try_emplace(route.device, route.metric).first;
        entry->second = std::min(entry->second, route.metric);
    }
    return metrics;
}
// The class and the low-power mark of a core type.
struct CoreType {
    unsigned efficiency{};
    bool low_power{};
};
// The kernel's hybrid PMUs list the CPUs of each core type. Linux 6.13 and later put the
// low-power E-cores of Arrow Lake-H in a third list, cpu_lowpower. Its CPUs get the class of
// cpu_atom and the low-power mark. Without the lists there is no class, and the model shows a
// uniform CPU. A list that cannot be read or is malformed, and a CPU in two lists, fail the
// topology scan.
Result<std::map<unsigned, CoreType>> core_classes(const Path &root) {
    constexpr std::array<std::pair<const char *, CoreType>, 3> lists{
        {{"cpu_core", {kCoreClass}},
         {"cpu_atom", {kAtomClass}},
         {"cpu_lowpower", {kAtomClass, true}}}};
    std::map<unsigned, CoreType> result;
    for (const auto &[name, type] : lists) {
        const auto cpus = read_cpu_list(root / "sys/devices" / name / "cpus");
        if (!cpus && cpus.error().code == ENOENT) {
            continue;
        }
        if (!cpus) {
            return std::unexpected(cpus.error());
        }
        for (const auto cpu : *cpus) {
            if (!result.try_emplace(cpu, type).second) {
                return std::unexpected(Error{L"CPU core types: a CPU has two core types", 0});
            }
        }
    }
    return result;
}
// True when the CPU has a cache of level 3 (cache/index*/level), false when it has none. Empty
// when the cache data is not complete: no cache folder or no index entry, or a level that cannot
// be read or is not a number.
std::optional<bool> level3_cache(const Path &cpu) {
    const auto cache = cpu / "cache";
    const auto names = list_directory(cache, kMaximumEntries);
    if (!names) {
        return std::nullopt;
    }
    bool indexed = false;
    bool level3 = false;
    for (const auto &name : *names) {
        if (!name.starts_with("index")) {
            continue;
        }
        indexed = true;
        const auto text = read_attribute(cache / name / "level");
        const auto level = text ? parse_number(*text, kCacheLevel) : std::nullopt;
        if (!level) {
            return std::nullopt;
        }
        level3 = level3 || *level == 3;
    }
    if (!indexed) {
        return std::nullopt;
    }
    return level3;
}
// The low-power E-cores of Meteor Lake are in the cpu_atom list. They have no cache of level 3,
// which the other E-cores share with the P-cores. When some online cpu_atom CPUs have that cache
// and some have none, the CPUs with none get the low-power mark, as the CPUs of cpu_lowpower. Their
// class does not change. When the cache data of an online cpu_atom CPU is not complete, no mark
// changes: the cache data is optional and gives no error. The threads of one core share its
// caches, so cache data that differs between them is not complete either. `numbers` has the CPU
// number of each processor, and `core` of each processor is the first CPU of its core list.
void low_power_marks(const Path &cpu_root, std::span<const unsigned> numbers,
                     std::vector<Processor> &processors) {
    std::vector<std::pair<std::size_t, bool>> atoms;
    for (std::size_t index = 0; index < processors.size(); ++index) {
        if (processors[index].efficiency_class != kAtomClass || processors[index].low_power) {
            continue;
        }
        const auto level3 = level3_cache(cpu_root / std::format("cpu{}", numbers[index]));
        if (!level3) {
            return;
        }
        atoms.emplace_back(index, *level3);
    }
    std::map<unsigned, bool> core_level3;
    for (const auto &[index, level3] : atoms) {
        const auto [entry, added] = core_level3.try_emplace(processors[index].core, level3);
        if (!added && entry->second != level3) {
            return;
        }
    }
    // With no level 3 cache on a cpu_atom CPU, the cache data gives no mark. When each one has
    // that cache, the loop changes nothing.
    if (std::ranges::none_of(atoms, [](const auto &atom) { return atom.second; })) {
        return;
    }
    for (const auto &[index, level3] : atoms) {
        if (!level3) {
            processors[index].low_power = true;
        }
    }
}
// The whole disks of the disk drivers: "sd" (SCSI, SATA and USB disks), "vd" (virtio) and "xvd"
// (Xen) with letters, "nvme<subsystem>n<namespace>" and "mmcblk<card>". Other names are virtual
// or stacked devices, NVMe multipath paths, eMMC hardware partitions, optical or floppy drives.
bool disk_name(std::string_view name) noexcept {
    // Removes the decimal number at the front; false when there is none.
    const auto number = [](std::string_view &text) {
        const auto end = digits_end(text);
        text.remove_prefix(end);
        return end != 0;
    };
    for (const std::string_view prefix : {"sd", "vd", "xvd"}) {
        if (name.starts_with(prefix)) {
            const auto rest = name.substr(prefix.size());
            return !rest.empty() && std::ranges::all_of(rest, [](char letter) {
                return letter >= 'a' && letter <= 'z';
            });
        }
    }
    if (name.starts_with("mmcblk")) {
        name.remove_prefix(6);
        return number(name) && name.empty();
    }
    if (!name.starts_with("nvme")) {
        return false;
    }
    name.remove_prefix(4);
    if (!number(name) || !name.starts_with('n')) {
        return false;
    }
    name.remove_prefix(1);
    return number(name) && name.empty();
}
std::optional<std::pair<unsigned, unsigned>> parse_device_number(std::string_view text) {
    const auto colon = text.find(':');
    if (colon == std::string_view::npos) {
        return std::nullopt;
    }
    const auto major = parse_number(text.substr(0, colon), kDeviceMajor);
    const auto minor = parse_number(text.substr(colon + 1), kDeviceMinor);
    if (!major || !minor) {
        return std::nullopt;
    }
    return std::pair{static_cast<unsigned>(*major), static_cast<unsigned>(*minor)};
}
struct FoundDisk {
    std::string name;
    std::string wwid;
    std::optional<std::uint64_t> sequence;
    Device device;
};
Result<std::wstring> path_identity(const Path &root, const Path &base) {
    std::error_code code;
    const auto real_root = std::filesystem::canonical(root, code);
    const auto real = code ? Path{} : std::filesystem::canonical(base, code);
    if (code) {
        return std::unexpected(Error{L"Resolve disk path " + wide(base.native()), code.value()});
    }
    // The identity must keep each byte of the path, so the path must be valid UTF-8.
    const auto text = "path:/" + real.lexically_relative(real_root).generic_string();
    auto identity = wide(text);
    if (utf8(identity) != text) {
        return std::unexpected(Error{L"Disk path of " + identity, 0});
    }
    return identity;
}
// The WWID of a disk, or an empty text when the disk has none. NVMe writes it in the folder of
// the block device, SCSI in the device folder. For a SCSI device without VPD page 0x83 the
// kernel answers ENXIO, and EINVAL without a usable designator. Other failures are errors, so
// a failed read cannot give the disk another identity. So is a WWID that is not valid UTF-8,
// because two such WWIDs could give one identity.
Result<std::string> read_wwid(const Path &base, const std::string &name) {
    auto wwid = read_attribute(base / "wwid");
    if (!wwid && wwid.error().code == ENOENT) {
        wwid = read_attribute(base / "device/wwid");
        const int code = wwid ? 0 : wwid.error().code;
        if (code == ENOENT || code == ENXIO || code == EINVAL) {
            return std::string{};
        }
    }
    if (!wwid) {
        return std::unexpected(wwid.error());
    }
    auto text = trim(std::move(*wwid));
    if (text.empty() || utf8(wide(text)) != text) {
        return std::unexpected(Error{L"Read the WWID of " + wide(name), 0});
    }
    return text;
}
// Returns no disk for a device that is not a whole disk of a disk driver, that is empty or that
// went away.
// The number of disks of one scan that reported each WWID.
using WwidUses = std::map<std::string, unsigned, std::less<>>;
Result<std::optional<FoundDisk>> read_disk(const Path &root, const std::string &name,
                                           DiskHistory &history, WwidUses &uses) {
    if (!disk_name(name)) {
        return std::nullopt;
    }
    const auto base = root / "sys/block" / name;
    // A hidden disk is an NVMe multipath path, or a namespace that the driver cannot use. An
    // older kernel has no hidden file.
    const auto hidden = read_attribute(base / "hidden");
    if (!hidden && hidden.error().code != ENOENT) {
        return std::unexpected(hidden.error());
    }
    if (hidden && *hidden != "0" && *hidden != "1") {
        return std::unexpected(Error{L"Read the hidden flag of " + wide(name), 0});
    }
    if (hidden && *hidden == "1") {
        return std::nullopt;
    }
    // Read the sequence number before the identity. If the disk is replaced after this read,
    // the new disk has a new number, and the collector finds the difference.
    const auto sequence = read_attribute(base / "diskseq");
    if (!sequence && sequence.error().code != ENOENT) {
        return std::unexpected(sequence.error());
    }
    // A kernel before Linux 5.15 has no diskseq file. The fact goes into the history before the
    // next read, so no later return of this disk can skip it.
    const auto sequence_number = sequence ? parse_number(*sequence, kDiskSequence) : std::nullopt;
    history.sequences = history.sequences || sequence_number.has_value();
    const auto size = read_attribute(base / "size");
    const auto number = read_attribute(base / "dev");
    if (!size || !number) {
        // A device that went away during the scan is simply not there.
        const auto &error = !size ? size.error() : number.error();
        if (error.code == ENOENT) {
            return std::nullopt;
        }
        return std::unexpected(error);
    }
    // The capacity is a sector_t (u64).
    const auto sectors = parse_number(*size, kAnyU64);
    const auto device_number = parse_device_number(*number);
    if (!sectors || !device_number || (sequence && !sequence_number)) {
        return std::unexpected(Error{L"Read disk size, number and sequence of " + wide(name), 0});
    }
    if (*sectors == 0) {
        return std::nullopt;
    }
    auto wwid = read_wwid(base, name);
    if (!wwid) {
        return std::unexpected(wwid.error());
    }
    // Some devices report the same WWID. Such disks use their sysfs paths, which differ.
    if (!wwid->empty() && ++uses[*wwid] == 2) {
        history.shared_wwids.insert(*wwid);
    }
    // Only a missing model file gives the generic label. Another failure fails the scan, so the
    // last complete inventory keeps the known label.
    const auto model_text = read_attribute(base / "device/model");
    if (!model_text && model_text.error().code != ENOENT) {
        return std::unexpected(model_text.error());
    }
    const auto model = wide(trim(model_text.value_or("")));
    FoundDisk found{name, std::move(*wwid), sequence_number, {}};
    auto &device = found.device;
    device.kind = DeviceKind::disk;
    device.label = wide(name) + L" — " + (model.empty() ? L"Storage device" : model);
    device.runtime_id = (std::uint64_t{device_number->first} << 32U) | device_number->second;
    device.device_path = wide(name);
    if (found.wwid.empty()) {
        auto identity = path_identity(root, base);
        if (!identity) {
            return std::unexpected(identity.error());
        }
        device.id = std::move(*identity);
    } else {
        device.id = wide("wwid:" + found.wwid);
    }
    return found;
}
// A name that the catalog can list: a kernel interface name (not "." or "..", no "/") that is
// also a device identity of the model (valid UTF-8). It has no control character: the model
// rejects C0, and this rule also DEL and C1.
bool listed_name(const std::string &name) {
    const auto id = wide(name);
    const auto control = [](wchar_t ch) { return ch == 0x7F || (ch >= 0x80 && ch <= 0x9F); };
    return !name.empty() && name != "." && name != ".." && !name.contains('/') &&
           utf8(id) == name && valid_device_id(id) && std::ranges::none_of(id, control);
}
struct InterfaceState {
    std::uint64_t index{};
    bool hardware{};
    LinkState state{};
};
// The state of an interface that the catalog lists. None for an entry that is not an interface
// folder, when the interface went away during the reads (a missing file), for the loopback
// interface and for a name that is not listed. Another read failure and malformed text, also an
// unknown operational state, are errors.
Result<std::optional<InterfaceState>> read_interface_state(const Path &root,
                                                           const std::string &name) {
    if (!listed_name(name)) {
        return std::nullopt;
    }
    const auto folder = interface_folder(root, name);
    if (!folder) {
        return std::unexpected(folder.error());
    }
    if (!*folder) {
        return std::nullopt;
    }
    const auto base = root / "sys/class/net" / name;
    const auto type = read_attribute(base / "type");
    const auto index = read_attribute(base / "ifindex");
    const auto state = read_attribute(base / "operstate");
    const auto hardware = path_exists(base / "device");
    const std::array reads{&type, &index, &state};
    if (std::ranges::any_of(
            reads, [](const auto *read) { return !*read && read->error().code == ENOENT; })) {
        return std::nullopt;
    }
    for (const auto *read : reads) {
        if (!*read) {
            return std::unexpected(read->error());
        }
    }
    if (!hardware) {
        return std::unexpected(hardware.error());
    }
    const auto runtime = parse_interface_index(*index);
    const auto link_type = parse_number(*type, kLinkType);
    const auto link = parse_link_state(*state);
    if (!runtime || !link_type || !link) {
        return std::unexpected(Error{L"Interface index, type and state of " + wide(name), 0});
    }
    // ARPHRD_LOOPBACK
    if (*link_type == 772) {
        return std::nullopt;
    }
    return InterfaceState{*runtime, *hardware, *link};
}
} // namespace
Result<std::vector<Processor>> discover_processors(const Path &root) {
    const auto cpu_root = root / "sys/devices/system/cpu";
    const auto online = read_cpu_list(cpu_root / "online");
    if (!online) {
        return std::unexpected(online.error());
    }
    if (online->empty()) {
        return std::unexpected(Error{L"CPU topology has no online logical processor", 0});
    }
    const auto classes = core_classes(root);
    if (!classes) {
        return std::unexpected(classes.error());
    }
    std::vector<Processor> processors;
    processors.reserve(online->size());
    std::map<unsigned, std::vector<unsigned>> cores;
    for (const auto number : *online) {
        const auto path = cpu_root / std::format("cpu{}/topology/core_cpus_list", number);
        auto siblings = read_cpu_list(path);
        if (!siblings) {
            return std::unexpected(siblings.error());
        }
        if (!std::ranges::binary_search(*siblings, number)) {
            return std::unexpected(Error{L"CPU topology of " + wide(path.native()), 0});
        }
        const auto type = classes->find(number);
        Processor processor{{number / 64, number % 64}, siblings->front(), true, {}, {}};
        if (type != classes->end()) {
            processor.efficiency_class = type->second.efficiency;
            processor.low_power = type->second.low_power;
        }
        processors.push_back(std::move(processor));
        cores.emplace(number, std::move(*siblings));
    }
    low_power_marks(cpu_root, *online, processors);
    // The lists of two online CPUs are equal or have no CPU in common, also no offline CPU.
    // Other lists describe no core, for example when the topology changes between two reads.
    std::map<unsigned, const std::vector<unsigned> *> owners;
    for (const auto &[number, siblings] : cores) {
        for (const auto sibling : siblings) {
            const auto [owner, added] = owners.try_emplace(sibling, &siblings);
            if (!added && *owner->second != siblings) {
                const auto text =
                    std::format(L"CPU topology: two core lists with CPU {} differ", sibling);
                return std::unexpected(Error{text, 0});
            }
        }
    }
    // The CPUs of one core have one class and one mark. Else the PMU lists are not reliable, as
    // when they overlap, and the topology scan fails.
    std::map<unsigned, std::pair<std::optional<unsigned>, bool>> core_type;
    for (const auto &processor : processors) {
        const std::pair type{processor.efficiency_class, processor.low_power};
        const auto entry = core_type.try_emplace(processor.core, type);
        if (entry.first->second != type) {
            return std::unexpected(Error{L"CPU core types: one core has two core types", 0});
        }
    }
    // The first logical processor identifies each core; number the cores in that order.
    std::map<unsigned, unsigned> ordered;
    for (auto &processor : processors) {
        const auto rank = static_cast<unsigned>(ordered.size());
        processor.core = ordered.try_emplace(processor.core, rank).first->second;
    }
    return processors;
}
Result<std::vector<Device>> discover_disks(const Path &root, DiskHistory &history,
                                           DiskSequences &sequences) {
    const auto names = list_directory(root / "sys/block", kMaximumEntries);
    if (!names) {
        return std::unexpected(names.error());
    }
    std::vector<FoundDisk> found;
    WwidUses uses;
    for (const auto &name : *names) {
        auto disk = read_disk(root, name, history, uses);
        if (!disk) {
            return std::unexpected(disk.error());
        }
        if (!*disk) {
            continue;
        }
        // The shared layout shows no disk when a snapshot has more than 1,024.
        if (found.size() == kMaximumDisks) {
            return std::unexpected(Error{L"List more than 1,024 disks", E2BIG});
        }
        found.push_back(std::move(**disk));
    }
    // The diskseq file is a property of the kernel. After one disk gave a number, a disk without
    // the file can be a new disk that no sample can tell from the old one. The result comes after
    // the enumeration, so the order of the disks does not change it.
    const auto numbered = [](const FoundDisk &disk) { return disk.sequence.has_value(); };
    const auto unnumbered = std::ranges::find_if_not(found, numbered);
    if (history.sequences && unnumbered != found.end()) {
        const auto name = wide(unnumbered->name);
        return std::unexpected(Error{L"Read the sequence number of " + name, ENOENT});
    }
    // The process keeps a shared WWID, so the identity does not change when one of the disks goes
    // away.
    for (auto &disk : found) {
        if (!disk.wwid.empty() && history.shared_wwids.contains(disk.wwid)) {
            auto identity = path_identity(root, root / "sys/block" / disk.name);
            if (!identity) {
                return std::unexpected(identity.error());
            }
            disk.device.id = std::move(*identity);
        }
    }
    std::ranges::sort(
        found, [](const FoundDisk &a, const FoundDisk &b) { return natural_less(a.name, b.name); });
    std::vector<Device> result;
    DiskSequences numbers;
    for (auto &disk : found) {
        const auto &id = disk.device.id;
        if (!valid_device_id(id) || std::ranges::count(result, id, &Device::id) != 0) {
            return std::unexpected(Error{L"Disk identity of " + wide(disk.name), 0});
        }
        if (disk.sequence) {
            numbers.emplace(id, *disk.sequence);
        }
        result.push_back(std::move(disk.device));
    }
    sequences = std::move(numbers);
    return result;
}
Result<bool> interface_folder(const Path &root, std::string_view name) {
    std::error_code code;
    const auto entry = root / "sys/class/net" / name;
    const auto status = std::filesystem::status(entry, code);
    if (status.type() == std::filesystem::file_type::not_found) {
        return false;
    }
    if (code) {
        return std::unexpected(Error{L"Find the interface " + wide(name), code.value()});
    }
    return std::filesystem::is_directory(status);
}
Result<std::optional<InterfaceBinding>> wanted_interface(const Path &root,
                                                         const std::string &preference,
                                                         std::optional<Error> &route_error) {
    if (!preference.empty()) {
        const auto state = read_interface_state(root, preference);
        if (!state) {
            return std::unexpected(state.error());
        }
        if (!*state) {
            return std::nullopt;
        }
        return InterfaceBinding{preference, (*state)->index};
    }
    const auto routes = read_routes(root / "proc/net/route");
    if (!routes) {
        route_error = routes.error();
        return std::nullopt;
    }
    // The kernel sends other traffic through the default route with the lowest metric. A tie
    // stays ambiguous, as on Windows.
    std::optional<InterfaceBinding> best;
    std::uint32_t best_metric{};
    bool tie = false;
    for (const auto &[name, metric] : *routes) {
        const auto state = read_interface_state(root, name);
        if (!state) {
            return std::unexpected(state.error());
        }
        const bool candidate = *state && (*state)->hardware && (*state)->state == LinkState::up;
        if (candidate && (!best || metric <= best_metric)) {
            tie = best && metric == best_metric;
            best = InterfaceBinding{name, (*state)->index};
            best_metric = metric;
        }
    }
    return tie ? std::optional<InterfaceBinding>{} : best;
}
Result<std::vector<Device>> discover_networks(const Path &root, std::optional<Error> &route_error) {
    const auto names = list_directory(root / "sys/class/net", kMaximumEntries);
    if (!names) {
        return std::unexpected(names.error());
    }
    std::vector<Device> result;
    for (const auto &name : *names) {
        const auto state = read_interface_state(root, name);
        if (!state) {
            return std::unexpected(state.error());
        }
        if (!*state) {
            continue;
        }
        Device device;
        device.kind = DeviceKind::network;
        device.id = wide(name);
        device.label = (*state)->hardware ? wide(name) : wide(name) + L" (virtual/tunnel)";
        device.runtime_id = (*state)->index;
        device.device_path = wide(name);
        result.push_back(std::move(device));
    }
    const auto choice = wanted_interface(root, {}, route_error);
    if (!choice) {
        return std::unexpected(choice.error());
    }
    for (auto &device : result) {
        device.preferred =
            *choice && device.runtime_id == (*choice)->index && utf8(device.id) == (*choice)->name;
    }
    std::ranges::sort(result, {}, &Device::runtime_id);
    return result;
}
Discovery discover_devices(const Path &root, DiskHistory &history) {
    Discovery discovery;
    auto &catalog = discovery.catalog;
    // Each family is independent, also for allocation failures at the discovery boundary.
    try {
        auto found = discover_processors(root);
        if (found) {
            catalog.processors = std::move(*found);
        } else {
            discovery.cpu_error = std::move(found.error());
        }
    } catch (...) {
        discovery.cpu_error = Error{L"CPU discovery exception", 0};
    }
    try {
        auto found = discover_disks(root, history, discovery.disk_sequences);
        if (found) {
            catalog.disks = std::move(*found);
        } else {
            discovery.disk_error = std::move(found.error());
        }
    } catch (...) {
        discovery.disk_error = Error{L"Disk discovery exception", 0};
    }
    try {
        auto found = discover_networks(root, discovery.route_error);
        if (found) {
            catalog.networks = std::move(*found);
        } else {
            discovery.network_error = std::move(found.error());
        }
    } catch (...) {
        discovery.network_error = Error{L"Network discovery exception", 0};
    }
    return discovery;
}
const Device *find_device(std::span<const Device> devices, std::wstring_view preference) noexcept {
    const Device *result = nullptr;
    for (const auto &device : devices) {
        if (preference.empty() ? device.preferred : device.id == preference) {
            if (result) {
                return nullptr;
            }
            result = &device;
        }
    }
    if (!result || result->id.empty() ||
        (preference.empty() && std::ranges::count(devices, result->id, &Device::id) != 1)) {
        return nullptr;
    }
    return result;
}
std::optional<Device> select_device(const std::vector<Device> &devices,
                                    const std::wstring &preference) {
    const auto *selected = find_device(devices, preference);
    return selected ? std::optional{*selected} : std::nullopt;
}
} // namespace loadbar::linux_os
#endif
