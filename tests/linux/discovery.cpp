// Linux only. The guard leaves an empty translation unit for the Windows clang-tidy target,
// which reads every .cpp file under src/ and tests/ with Windows flags.
#if defined(__linux__)
#include "telemetry/linux/discovery.hpp"
#include "fixture.hpp"

#include "model/layout.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <format>
#include <optional>
#include <string>
#include <vector>

namespace {
using loadbar::linux_test::kNvmeId;
using loadbar::linux_test::kRouteHeader;
using loadbar::linux_test::require;
using loadbar::linux_test::Tree;
namespace os = loadbar::linux_os;

void machine_tests() {
    const Tree tree("discovery-machine");
    loadbar::linux_test::write_machine(tree);
    os::DiskHistory history;
    const auto discovery = os::discover_devices(tree.root(), history);
    require(!discovery.cpu_error && !discovery.disk_error && !discovery.network_error &&
                !discovery.route_error,
            "The machine has no discovery error");
    const auto &catalog = discovery.catalog;
    require(catalog.detail.empty() && catalog.processors.size() == 4, "Four logical processors");
    const std::vector<unsigned> cores{0, 0, 1, 2}, classes{1, 1, 0, 0};
    for (unsigned number = 0; number < 4; ++number) {
        const auto &processor = catalog.processors[number];
        require(processor.id == loadbar::ProcessorId{0, number} && processor.mapped,
                "Logical processor identity");
        require(processor.core == cores[number], "Cores in the order of their first CPU");
        require(processor.efficiency_class == classes[number] && !processor.low_power,
                "Core class from the PMU lists, and no low-power mark");
    }
    require(catalog.disks.size() == 1, "Only the physical disk; no loop device");
    const auto &disk = catalog.disks.front();
    require(disk.id == kNvmeId && disk.label == L"nvme0n1 — Example SSD 1TB",
            "Disk identity and label");
    require(disk.runtime_id == (259ULL << 32U) && disk.device_path == L"nvme0n1",
            "Disk device number and name");
    require(discovery.disk_sequences.size() == 1 && discovery.disk_sequences.at(kNvmeId) == 1,
            "The disk sequence number of each disk");
    require(catalog.networks.size() == 1, "No loopback interface");
    const auto &network = catalog.networks.front();
    require(network.id == L"wlan0" && network.label == L"wlan0" && network.runtime_id == 3 &&
                network.preferred,
            "The interface of the default route is preferred");
}
bool has_class(const loadbar::Processor &processor) {
    return processor.efficiency_class.has_value() || processor.low_power;
}
// One letter for each processor: P for class 1, E for class 0, L for class 0 with the low-power
// mark, and ? for each other value.
std::string types(const std::vector<loadbar::Processor> &processors) {
    std::string result;
    for (const auto &processor : processors) {
        if (processor.efficiency_class == 1U && !processor.low_power) {
            result += 'P';
        } else if (processor.efficiency_class == 0U) {
            result += processor.low_power ? 'L' : 'E';
        } else {
            result += '?';
        }
    }
    return result;
}
void processor_tests() {
    const Tree tree("discovery-processors");
    loadbar::linux_test::write_machine(tree);
    tree.remove("sys/devices/cpu_core");
    tree.remove("sys/devices/cpu_atom");
    auto processors = os::discover_processors(tree.root());
    require(processors && std::ranges::none_of(*processors, has_class),
            "No core class and no mark without the PMU lists");
    // A list that cannot be read, a malformed list and a CPU in two lists fail the scan, so the
    // last complete topology stays.
    tree.write("sys/devices/cpu_core/cpus", "0-1\n");
    tree.folder("sys/devices/cpu_atom/cpus");
    require(!os::discover_processors(tree.root()), "A PMU list that cannot be read");
    tree.remove("sys/devices/cpu_atom/cpus");
    for (const auto *atom : {"x\n", "1-3\n"}) {
        tree.write("sys/devices/cpu_atom/cpus", atom);
        require(!os::discover_processors(tree.root()), "A malformed or overlapping PMU list");
    }
    // The two CPUs of core 0 are in different PMU lists.
    tree.write("sys/devices/cpu_core/cpus", "0,2\n");
    tree.write("sys/devices/cpu_atom/cpus", "1,3\n");
    require(!os::discover_processors(tree.root()), "Two classes in one core");
    tree.write("sys/devices/cpu_core/cpus", "0-1\n");
    tree.write("sys/devices/cpu_atom/cpus", "2-3\n");
    require(os::discover_processors(tree.root()).has_value(), "Valid PMU lists again");
    // No class check can fail the core list checks below.
    tree.remove("sys/devices/cpu_core");
    tree.remove("sys/devices/cpu_atom");
    // CPU 2 names CPU 0 as a sibling, but CPU 0 does not name CPU 2.
    tree.write("sys/devices/system/cpu/cpu2/topology/core_cpus_list", "0,2\n");
    require(!os::discover_processors(tree.root()), "Siblings that list other cores");
    tree.write("sys/devices/system/cpu/cpu2/topology/core_cpus_list", "2\n");
    tree.write("sys/devices/system/cpu/cpu3/topology/core_cpus_list", "2\n");
    require(!os::discover_processors(tree.root()), "A CPU missing in its own core");
    tree.remove("sys/devices/system/cpu/cpu3/topology");
    require(!os::discover_processors(tree.root()), "A CPU without a core list");
    tree.write("sys/devices/system/cpu/online", "\n");
    require(!os::discover_processors(tree.root()), "No online CPU");
}
// Arrow Lake-H on Linux 6.13 and later: the low-power E-cores are in a third PMU list.
void low_power_tests() {
    const Tree tree("discovery-low-power");
    loadbar::linux_test::write_machine(tree);
    tree.write("sys/devices/cpu_atom/cpus", "2\n");
    tree.write("sys/devices/cpu_lowpower/cpus", "3\n");
    const auto processors = os::discover_processors(tree.root());
    require(processors && types(*processors) == "PPEL",
            "A low-power E-core has the class of the E-cores and the mark, with no cache data");
    // The cache rule reads only the CPUs of cpu_atom: a cpu_lowpower CPU with a cache of level 3
    // gives no mark to a cpu_atom CPU with none.
    tree.write("sys/devices/system/cpu/cpu2/cache/index0/level", "2\n");
    tree.write("sys/devices/system/cpu/cpu3/cache/index0/level", "3\n");
    const auto cached = os::discover_processors(tree.root());
    require(cached && types(*cached) == "PPEL", "The cache rule reads only the cpu_atom CPUs");
    tree.write("sys/devices/cpu_lowpower/cpus", "2-3\n");
    require(!os::discover_processors(tree.root()), "A CPU in the atom and low-power lists");
    // The two CPUs of core 0 have one class, but only one of them has the mark.
    tree.write("sys/devices/cpu_core/cpus", "2-3\n");
    tree.write("sys/devices/cpu_atom/cpus", "0\n");
    tree.write("sys/devices/cpu_lowpower/cpus", "1\n");
    require(!os::discover_processors(tree.root()), "One core with and without the mark");
}
// Meteor Lake: the low-power E-cores are in the cpu_atom list, and they have no cache of level 3.
void cache_class_tests() {
    const Tree tree("discovery-cache-classes");
    loadbar::linux_test::write_machine(tree);
    const std::string cpu = "sys/devices/system/cpu/";
    tree.write(cpu + "online", "0-5\n");
    tree.write(cpu + "cpu4/topology/core_cpus_list", "4\n");
    tree.write(cpu + "cpu5/topology/core_cpus_list", "5\n");
    tree.write("sys/devices/cpu_atom/cpus", "2-5\n");
    // The caches of levels 1, 1 and 2, and of level 3 when `level3` is true.
    const auto write_cache = [&](unsigned number, bool level3) {
        const auto cache = std::format("{}cpu{}/cache/", cpu, number);
        tree.remove(cache);
        tree.write(cache + "index0/level", "1\n");
        tree.write(cache + "index1/level", "1\n");
        tree.write(cache + "index2/level", "2\n");
        if (level3) {
            tree.write(cache + "index3/level", "3\n");
        }
    };
    const auto classes = [&] {
        const auto processors = os::discover_processors(tree.root());
        require(processors.has_value(), "Cache data gives no topology error");
        return types(processors.value_or(std::vector<loadbar::Processor>{}));
    };
    const std::string marked = "PPEELL", plain = "PPEEEE";
    for (unsigned number = 2; number <= 5; ++number) {
        write_cache(number, number < 4);
    }
    require(classes() == marked, "A cpu_atom CPU with no level 3 cache gets the low-power mark "
                                 "when another one has that cache");

    // The model shows two groups: the large P tiles, then one row of small tiles with the E tiles
    // at the start and the low-power tiles at the end.
    const auto processors = os::discover_processors(tree.root());
    require(processors.has_value(), "The topology with low-power marks");
    // The tiles only, as in the model tests of the CPU width.
    const auto layout = loadbar::make_layout(1400, 60, loadbar::Edge::top,
                                             processors.value_or(std::vector<loadbar::Processor>{}),
                                             1, loadbar::Settings{.always_show_readout = false}, 2);
    std::array<float, 2> height{}, top{1e9F, 1e9F}, bottom{};
    float efficient_end = 0, low_power_start = 1e9F;
    for (const auto &core : layout.cores) {
        const auto &processor = processors->at(core.processor);
        const auto group = processor.efficiency_class.value_or(0);
        height.at(group) = core.label.height;
        top.at(group) = std::min(top.at(group), core.label.y);
        bottom.at(group) = std::max(bottom.at(group), core.label.y + core.label.height);
        if (group == 0 && processor.low_power) {
            low_power_start = std::min(low_power_start, core.label.x);
        } else if (group == 0) {
            efficient_end = std::max(efficient_end, core.label.x + core.label.width);
        }
    }
    require(layout.fits && layout.cores.size() == 6 && height[1] > height[0] &&
                bottom[1] <= top[0] && top[0] + height[0] == bottom[0] &&
                efficient_end < low_power_start,
            "Two groups: the large tiles, then one row of E tiles and low-power tiles after them");

    // Cache data that is not complete gives no low-power mark.
    const std::string cache = cpu + "cpu5/cache/";
    const std::array<void (*)(const Tree &, const std::string &), 4> incomplete{
        [](const Tree &files, const std::string &folder) { files.remove(folder); },
        [](const Tree &files, const std::string &folder) {
            files.remove(folder);
            files.write(folder + "uevent", "\n");
        },
        [](const Tree &files, const std::string &folder) {
            files.remove(folder + "index2/level");
            files.folder(folder + "index2/level");
        },
        [](const Tree &files, const std::string &folder) {
            files.write(folder + "index2/level", "x\n");
        }};
    for (const auto change : incomplete) {
        change(tree, cache);
        require(classes() == plain, "Cache data that is not complete gives no mark");
        write_cache(5, false);
    }
    // No cpu_atom CPU, or each one, with a level 3 cache: no change.
    for (const bool level3 : {false, true}) {
        for (unsigned number = 2; number <= 5; ++number) {
            write_cache(number, level3);
        }
        require(classes() == plain, "Only a mix of cpu_atom CPUs with and without a level 3 "
                                    "cache gives the mark");
    }
    // CPUs 4 and 5 are the two threads of one core.
    tree.write(cpu + "cpu4/topology/core_cpus_list", "4-5\n");
    tree.write(cpu + "cpu5/topology/core_cpus_list", "4-5\n");
    for (unsigned number = 2; number <= 5; ++number) {
        write_cache(number, number < 4);
    }
    require(classes() == marked, "Two threads of one core with no level 3 cache get the mark");
    write_cache(5, true);
    require(classes() == plain, "Cache data that differs between the threads of one core gives "
                                "no mark");
}
// CPU 2 and CPU 3 both list the offline CPU 1, so their lists describe no core.
void processor_overlap_tests() {
    const Tree tree("discovery-processor-overlap");
    loadbar::linux_test::write_machine(tree);
    const std::string cpu = "sys/devices/system/cpu/";
    tree.write(cpu + "online", "0,2-3\n");
    tree.write(cpu + "cpu0/topology/core_cpus_list", "0\n");
    tree.write(cpu + "cpu2/topology/core_cpus_list", "1-2\n");
    tree.write(cpu + "cpu3/topology/core_cpus_list", "1,3\n");
    require(!os::discover_processors(tree.root()),
            "Two core lists that overlap through an offline CPU");
    tree.write(cpu + "cpu2/topology/core_cpus_list", "1-3\n");
    tree.write(cpu + "cpu3/topology/core_cpus_list", "1-3\n");
    const auto processors = os::discover_processors(tree.root());
    require(processors && (*processors)[1].core == (*processors)[2].core,
            "Equal lists with an offline CPU are one core");
}
void write_disk(const Tree &tree, const std::string &path, const std::string &number) {
    tree.write(path + "/size", "1000\n");
    tree.write(path + "/dev", number + "\n");
    tree.folder(path + "/device");
}
void disk_tests() {
    const Tree tree("discovery-disks");
    write_disk(tree, "sys/block/nvme0n1", "259:0");
    tree.write("sys/block/nvme0n1/wwid", "eui.1\n");
    tree.write("sys/block/nvme0n1/device/model", "Fast disk\n");
    write_disk(tree, "sys/block/nvme10n1", "259:10");
    tree.write("sys/block/nvme10n1/wwid", "eui.10\n");
    write_disk(tree, "sys/block/nvme2n1", "259:2");
    tree.write("sys/block/nvme2n1/wwid", "eui.2\n");
    // A namespace that the driver cannot use, an empty card reader and a virtual device.
    write_disk(tree, "sys/block/nvme3n1", "259:5");
    tree.write("sys/block/nvme3n1/hidden", "1\n");
    write_disk(tree, "sys/block/sda", "8:0");
    tree.write("sys/block/sda/size", "0\n");
    tree.write("sys/block/loop0/size", "8\n");
    tree.write("sys/block/loop0/dev", "7:0\n");
    // A disk without a WWID, linked as in sysfs, and two disks that report the same WWID.
    const std::string real = "sys/devices/pci0000:00/0000:00:17.0/ata1/block/sdb";
    write_disk(tree, real, "8:16");
    tree.link("sys/block/sdb", "../devices/pci0000:00/0000:00:17.0/ata1/block/sdb");
    write_disk(tree, "sys/block/sdc", "8:32");
    tree.write("sys/block/sdc/device/wwid", "naa.1\n");
    write_disk(tree, "sys/block/sdd", "8:48");
    tree.write("sys/block/sdd/device/wwid", "naa.1\n");

    os::DiskHistory history;
    os::DiskSequences sequences;
    const auto disks = os::discover_disks(tree.root(), history, sequences);
    require(disks && disks->size() == 6, "Only whole physical disks");
    require(sequences.empty(), "A kernel without diskseq gives no sequence number");
    std::vector<std::wstring> ids{L"wwid:eui.1", L"wwid:eui.2", L"wwid:eui.10"};
    ids.push_back(L"path:/" + os::wide(real));
    ids.push_back(L"path:/sys/block/sdc");
    ids.push_back(L"path:/sys/block/sdd");
    for (std::size_t index = 0; index < ids.size(); ++index) {
        require((*disks)[index].id == ids[index], "Disk order and identity");
    }
    require((*disks)[0].label == L"nvme0n1 — Fast disk", "Disk label with the model");
    require((*disks)[3].label == L"sdb — Storage device", "Disk label without a model");
    tree.write("sys/block/nvme3n1/hidden", "yes\n");
    require(!os::discover_disks(tree.root(), history, sequences),
            "A hidden flag other than 0 or 1 is an error");
    tree.write("sys/block/nvme3n1/hidden", "1\n");
    // A model over one page cannot be read, so the scan fails and the known label stays.
    tree.write("sys/block/nvme0n1/device/model", std::string(4097, 'M') + "\n");
    require(!os::discover_disks(tree.root(), history, sequences),
            "A model that cannot be read is an error");
    tree.write("sys/block/nvme0n1/device/model", "Fast disk\n");

    // A WWID that two disks reported stays a path identity in this process, also when a later
    // disk failed that scan.
    write_disk(tree, "sys/block/sde", "8:64");
    tree.write("sys/block/sde/hidden", "x\n");
    os::DiskHistory observed;
    static_cast<void>(os::discover_disks(tree.root(), observed, sequences));
    tree.remove("sys/block/sde");
    tree.remove("sys/block/sdd");
    auto again = os::discover_disks(tree.root(), observed, sequences);
    require(again && again->size() == 5 && (*again)[4].id == L"path:/sys/block/sdc",
            "One disk of a shared WWID keeps its path identity");
    os::DiskHistory fresh;
    again = os::discover_disks(tree.root(), fresh, sequences);
    require(again && (*again)[4].id == L"wwid:naa.1", "A new process uses the WWID");

    // dev_t has a 12-bit major and a 20-bit minor.
    for (const auto *number : {"8\n", "4096:0\n", "8:1048576\n"}) {
        tree.write("sys/block/sdc/dev", number);
        require(!os::discover_disks(tree.root(), history, sequences),
                "A malformed device number is an error");
    }
    tree.remove("sys/block");
    require(!os::discover_disks(tree.root(), history, sequences),
            "No block folder is an error, not zero disks");
}
// The diskseq file is a property of the kernel. After one disk gave a number, each disk must
// give one.
void sequence_tests() {
    const Tree tree("discovery-sequence");
    write_disk(tree, "sys/block/nvme0n1", "259:0");
    tree.write("sys/block/nvme0n1/wwid", "eui.1\n");
    write_disk(tree, "sys/block/sda", "8:0");
    tree.write("sys/block/sda/device/wwid", "naa.1\n");
    tree.write("sys/block/nvme0n1/diskseq", "9\n");
    os::DiskSequences sequences;
    // Two disks give a number, and a later disk fails the scan. The fact stays, so a scan with
    // only a disk without a number fails too.
    write_disk(tree, "sys/block/nvme1n1", "259:1");
    tree.write("sys/block/nvme1n1/wwid", "eui.2\n");
    tree.write("sys/block/nvme1n1/diskseq", "11\n");
    tree.write("sys/block/sda/hidden", "x\n");
    os::DiskHistory failed;
    static_cast<void>(os::discover_disks(tree.root(), failed, sequences));
    tree.remove("sys/block/nvme1n1");
    tree.remove("sys/block/nvme0n1/diskseq");
    tree.write("sys/block/sda/hidden", "0\n");
    require(!os::discover_disks(tree.root(), failed, sequences),
            "A sequence number counts also when a later disk fails the scan");
    tree.write("sys/block/nvme0n1/diskseq", "9\n");
    // The disk gives a number, and then its dev read fails. The fact stays.
    tree.remove("sys/block/nvme0n1/dev");
    tree.folder("sys/block/nvme0n1/dev");
    os::DiskHistory early;
    static_cast<void>(os::discover_disks(tree.root(), early, sequences));
    tree.remove("sys/block/nvme0n1/dev");
    tree.write("sys/block/nvme0n1/dev", "259:0\n");
    tree.remove("sys/block/nvme0n1/diskseq");
    require(!os::discover_disks(tree.root(), early, sequences),
            "A sequence number counts also when a later read of its disk fails");
    tree.write("sys/block/nvme0n1/diskseq", "9\n");
    os::DiskHistory history;
    require(!os::discover_disks(tree.root(), history, sequences) && history.sequences,
            "After one disk gave a sequence number, a disk without one is an error");
    tree.write("sys/block/sda/diskseq", "10\n");
    require(os::discover_disks(tree.root(), history, sequences) && sequences.size() == 2 &&
                sequences.at(L"wwid:eui.1") == 9,
            "The sequence number of each disk");
    // The fact stays also when no disk gives a number in a later scan.
    tree.remove("sys/block/nvme0n1/diskseq");
    tree.remove("sys/block/sda/diskseq");
    require(!os::discover_disks(tree.root(), history, sequences) && sequences.size() == 2,
            "A kernel that gave a sequence number gives one for each disk");
    tree.write("sys/block/nvme0n1/diskseq", "x\n");
    tree.write("sys/block/sda/diskseq", "10\n");
    require(!os::discover_disks(tree.root(), history, sequences),
            "A malformed sequence number is an error");
}
// One block device of each kernel name class. Partitions are not in /sys/block, but their names
// are not whole disks either.
// The shared layout shows no disk for more than 1,024, so more is a disk scan error.
void disk_count_tests() {
    const Tree tree("discovery-disk-count");
    for (unsigned number = 0; number < 1024; ++number) {
        const auto path = std::format("sys/block/nvme{}n1/", number);
        tree.write(path + "size", "1000\n");
        tree.write(path + "dev", std::format("259:{}\n", number));
        tree.write(path + "wwid", std::format("eui.{}\n", number));
    }
    os::DiskHistory history;
    os::DiskSequences sequences;
    const auto most = os::discover_disks(tree.root(), history, sequences);
    require(most && most->size() == 1024, "1,024 disks");
    tree.write("sys/block/sda/size", "1000\n");
    tree.write("sys/block/sda/dev", "8:0\n");
    const auto more = os::discover_disks(tree.root(), history, sequences);
    require(!more && more.error().code == E2BIG, "More than 1,024 disks is an error");
}
void disk_class_tests() {
    const Tree tree("discovery-disk-classes");
    const std::vector<std::string> shown{"mmcblk0", "nvme0n1", "sda", "vda", "xvda"};
    const std::vector<std::string> other{
        "nvme0c0n1", "mmcblk0boot0", "mmcblk0boot1", "mmcblk0gp0", "mmcblk0rpmb", "sr0",  "fd0",
        "loop0",     "ram0",         "zram0",        "dm-0",       "md0",         "nbd0", "zd0",
        "pmem0",     "sda1",         "nvme0n1p1",    "mmcblk0p1",  "nvme0n",      "sd",   "mmcblk"};
    unsigned minor = 0;
    for (const auto *names : {&shown, &other}) {
        for (const auto &name : *names) {
            write_disk(tree, "sys/block/" + name, std::format("8:{}", minor++));
        }
    }
    os::DiskHistory history;
    os::DiskSequences sequences;
    const auto disks = os::discover_disks(tree.root(), history, sequences);
    require(disks && disks->size() == shown.size(), "Only the whole disks of the disk drivers");
    for (std::size_t index = 0; index < shown.size(); ++index) {
        require((*disks)[index].device_path == os::wide(shown[index]), "A whole disk is shown");
    }
}
// A disk without a WWID has a path identity. A failed read is an error, not another identity.
void wwid_tests() {
    const Tree tree("discovery-wwid");
    write_disk(tree, "sys/block/nvme0n1", "259:0");
    tree.write("sys/block/nvme0n1/wwid", "eui.1\n");
    // The kernel answers ENXIO for a SCSI device without VPD page 0x83, as for most USB disks.
    write_disk(tree, "sys/block/sda", "8:0");
    tree.socket("sys/block/sda/device/wwid");
    os::DiskHistory history;
    os::DiskSequences sequences;
    const auto disks = os::discover_disks(tree.root(), history, sequences);
    require(disks && disks->size() == 2 && (*disks)[0].id == L"wwid:eui.1" &&
                (*disks)[1].id == L"path:/sys/block/sda",
            "A SCSI disk without an identification page has a path identity");
    tree.write("sys/block/nvme0n1/wwid", std::string(5000, 'e'));
    require(!os::discover_disks(tree.root(), history, sequences),
            "A WWID over the size limit is an error");
    tree.remove("sys/block/nvme0n1/wwid");
    tree.folder("sys/block/nvme0n1/wwid");
    require(!os::discover_disks(tree.root(), history, sequences),
            "A WWID that cannot be read is an error");
    tree.remove("sys/block/nvme0n1/wwid");
    tree.write("sys/block/nvme0n1/wwid", " \n");
    require(!os::discover_disks(tree.root(), history, sequences), "An empty WWID is an error");
    // Two WWIDs that differ in a byte that is not valid UTF-8 would give one identity.
    tree.write("sys/block/nvme0n1/wwid", std::string("eui.1") + '\xff' + "\n");
    require(!os::discover_disks(tree.root(), history, sequences),
            "A WWID that is not valid UTF-8 is an error");
    tree.remove("sys/block/nvme0n1/wwid");
    tree.folder("sys/block/nvme0n1/device/wwid");
    require(!os::discover_disks(tree.root(), history, sequences),
            "A device WWID that cannot be read is an error");
    tree.remove("sys/block/nvme0n1");
    const auto host = std::string("host") + '\xfe';
    write_disk(tree, "sys/devices/" + host + "/block/sdb", "8:16");
    tree.link("sys/block/sdb", "../devices/" + host + "/block/sdb");
    require(!os::discover_disks(tree.root(), history, sequences),
            "A disk path that is not valid UTF-8 is an error");
}
void write_interface(const Tree &tree, const std::string &name, const std::string &index,
                     const std::string &state, bool hardware) {
    const auto base = "sys/class/net/" + name + "/";
    tree.write(base + "type", hardware ? "1\n" : "65534\n");
    tree.write(base + "ifindex", index + "\n");
    tree.write(base + "operstate", state + "\n");
    if (hardware) {
        tree.folder(base + "device");
    }
}
std::wstring preferred(const std::vector<loadbar::Device> &devices) {
    std::wstring result;
    for (const auto &device : devices) {
        if (device.preferred) {
            result += device.id + L";";
        }
    }
    return result;
}
void network_tests() {
    const Tree tree("discovery-networks");
    tree.write("sys/class/net/lo/type", "772\n");
    tree.write("sys/class/net/lo/ifindex", "1\n");
    write_interface(tree, "wlan0", "3", "up", true);
    write_interface(tree, "eth0", "2", "down", true);
    write_interface(tree, "tun0", "5", "unknown", false);
    std::string routes = kRouteHeader;
    routes += "wlan0\t00000000\t0100A8C0\t0003\t0\t0\t600\t00000000\t0\t0\t0\n";
    routes += "tun0\t00000000\t00000000\t0001\t0\t0\t50\t00000000\t0\t0\t0\n";
    tree.write("proc/net/route", routes);

    std::optional<os::Error> route_error;
    auto networks = os::discover_networks(tree.root(), route_error);
    require(networks && !route_error && networks->size() == 3, "Interfaces other than loopback");
    require((*networks)[0].id == L"eth0" && (*networks)[1].id == L"wlan0" &&
                (*networks)[2].id == L"tun0",
            "Interfaces in the order of their index");
    require((*networks)[2].label == L"tun0 (virtual/tunnel)", "A virtual interface label");
    require(preferred(*networks) == L"wlan0;", "A virtual interface is never preferred");

    write_interface(tree, "eth0", "2", "up", true);
    routes += "eth0\t00000000\t0100A8C0\t0003\t0\t0\t600\t00000000\t0\t0\t0\n";
    tree.write("proc/net/route", routes);
    networks = os::discover_networks(tree.root(), route_error);
    require(networks && preferred(*networks).empty() && !os::find_device(*networks, L""),
            "Equal metrics are ambiguous");

    // /proc/net/ipv6_route lists all routing tables, so an IPv6 default route decides nothing.
    const std::string zero(32, '0');
    tree.write("proc/net/route", kRouteHeader);
    auto ipv6 = zero + " 00 " + zero + " 00 " + zero;
    ipv6 += " 00000400 00000001 00000000 00000003 eth0\n";
    tree.write("proc/net/ipv6_route", ipv6);
    networks = os::discover_networks(tree.root(), route_error);
    require(networks && !route_error && preferred(*networks).empty() &&
                !os::find_device(*networks, L""),
            "Without an IPv4 default route, no interface is preferred");

    tree.remove("proc/net/route");
    networks = os::discover_networks(tree.root(), route_error);
    require(networks && route_error && networks->size() == 3 && preferred(*networks).empty(),
            "A missing route table keeps the interfaces and reports the routes");
    // The kernel type of the link type is an unsigned short, and of the index an int above zero.
    for (const auto *type : {"none\n", "65536\n"}) {
        tree.write("sys/class/net/tun0/type", type);
        require(!os::discover_networks(tree.root(), route_error),
                "An interface type that is no unsigned short");
    }
    tree.write("sys/class/net/tun0/type", "65534\n");
    for (const auto *index : {"0\n", "2147483648\n"}) {
        tree.write("sys/class/net/tun0/ifindex", index);
        require(!os::discover_networks(tree.root(), route_error),
                "An interface index outside 1 to 2147483647");
    }
}
// A failed read of an interface is an error, not an interface that looks virtual or down.
void network_read_tests() {
    const Tree tree("discovery-network-reads");
    write_interface(tree, "wlan0", "3", "up", true);
    write_interface(tree, "eth0", "2", "up", true);
    std::optional<os::Error> route_error;
    tree.remove("sys/class/net/eth0/operstate");
    auto networks = os::discover_networks(tree.root(), route_error);
    require(networks && networks->size() == 1 && networks->front().id == L"wlan0",
            "An interface that went away during the scan is not there");
    tree.folder("sys/class/net/eth0/operstate");
    require(!os::discover_networks(tree.root(), route_error),
            "An operational state that cannot be read is an error");
    tree.remove("sys/class/net/eth0/operstate");
    // Two default routes. An unknown state of the better one is not "down": the scan fails.
    std::string routes = kRouteHeader;
    routes += "wlan0\t00000000\t0100A8C0\t0003\t0\t0\t600\t00000000\t0\t0\t0\n";
    routes += "eth0\t00000000\t0100A8C0\t0003\t0\t0\t100\t00000000\t0\t0\t0\n";
    tree.write("proc/net/route", routes);
    for (const std::string state : {"bad\n", "\n"}) {
        tree.write("sys/class/net/eth0/operstate", state);
        require(!os::discover_networks(tree.root(), route_error),
                "An unknown operational state is an error");
    }
    tree.write("sys/class/net/eth0/operstate", "up\n");
    tree.remove("sys/class/net/eth0/device");
    tree.link("sys/class/net/eth0/device", "device");
    require(!os::discover_networks(tree.root(), route_error),
            "A device link that cannot be checked is an error");
}
// The kernel lists each interface as a link to its folder. With the bonding driver, it also puts
// the file bonding_masters there. Only an entry that is a folder after the link is an interface.
void network_entry_tests() {
    const Tree tree("discovery-network-entries");
    write_interface(tree, "wlan0", "3", "up", true);
    tree.write("sys/class/net/bonding_masters", "bond0\n");
    const std::string veth = "sys/devices/virtual/net/veth0/";
    tree.write(veth + "type", "1\n");
    tree.write(veth + "ifindex", "4\n");
    tree.write(veth + "operstate", "up\n");
    tree.link("sys/class/net/veth0", "../../devices/virtual/net/veth0");
    tree.link("sys/class/net/file0", "bonding_masters");
    std::optional<os::Error> route_error;
    const auto networks = os::discover_networks(tree.root(), route_error);
    require(networks && networks->size() == 2 && (*networks)[0].id == L"wlan0" &&
                (*networks)[1].id == L"veth0",
            "Only folders, also behind a link, are interfaces");
    const auto missing = os::wanted_interface(tree.root(), "eth9", route_error);
    const auto file = os::wanted_interface(tree.root(), "bonding_masters", route_error);
    require(missing && !*missing && file && !*file,
            "A selected name that is missing or a file is not present");
}
// Names that the model cannot keep as an identity are not listed and are never the choice.
void network_name_tests() {
    const Tree tree("discovery-network-names");
    write_interface(tree, "eth0", "2", "up", true);
    write_interface(tree, "eth\x01", "4", "up", true);
    write_interface(tree, "eth\xff", "5", "up", true);
    // DEL and a C1 control (U+0085) are control characters too.
    write_interface(tree, "eth\x7f", "6", "up", true);
    write_interface(tree, "eth\xc2\x85", "7", "up", true);
    std::string routes = kRouteHeader;
    for (const std::string name : {"eth\x01", "eth\xff", "eth\x7f", "eth\xc2\x85"}) {
        routes += name + "\t00000000\t0100A8C0\t0003\t0\t0\t50\t00000000\t0\t0\t0\n";
    }
    routes += "eth0\t00000000\t0100A8C0\t0003\t0\t0\t100\t00000000\t0\t0\t0\n";
    tree.write("proc/net/route", routes);
    std::optional<os::Error> route_error;
    const auto networks = os::discover_networks(tree.root(), route_error);
    require(networks && networks->size() == 1 && preferred(*networks) == L"eth0;",
            "A name with a control character or invalid UTF-8 is not listed");
    const auto wanted = os::wanted_interface(tree.root(), {}, route_error);
    require(wanted && *wanted == os::InterfaceBinding{"eth0", 2}, "The choice of each sample");
}
void selection_tests() {
    std::vector<loadbar::Device> devices(2);
    devices[0].id = L"a";
    devices[1].id = L"b";
    require(!os::find_device(devices, L""), "No preferred device");
    devices[1].preferred = true;
    require(os::find_device(devices, L"") == &devices[1], "The one preferred device");
    devices[0].preferred = true;
    require(!os::find_device(devices, L""), "Two preferred devices are ambiguous");
    require(os::select_device(devices, L"a")->id == L"a", "An explicit device");
    require(!os::select_device(devices, L"c"), "An explicit device that is not there");
}
} // namespace

void run_linux_discovery_tests() {
    machine_tests();
    processor_tests();
    low_power_tests();
    cache_class_tests();
    processor_overlap_tests();
    disk_tests();
    sequence_tests();
    disk_class_tests();
    disk_count_tests();
    wwid_tests();
    network_tests();
    network_read_tests();
    network_entry_tests();
    network_name_tests();
    selection_tests();
}
#endif
