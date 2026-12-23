#pragma once

#include "model/snapshot.hpp"
#include "platform/linux/system.hpp"

#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Device discovery from sysfs and procfs under a root folder ("/" in production, a fake tree
// in tests). A failed family keeps its error; it never looks like an empty inventory.
namespace loadbar::linux_os {
// WWIDs that two disks reported at the same time in this process. A disk with such a WWID always
// uses its sysfs path as its identity, also when it is the only disk with that WWID again.
using SharedWwids = std::set<std::string, std::less<>>;
// What the disk scans of this process found about the kernel. It stays after a failed scan, a new
// configuration and a worker Retry. A scan records each fact when it reads it, also when the scan
// fails later.
struct DiskHistory {
    SharedWwids shared_wwids;
    // A disk gave a `diskseq` in this process, so the kernel has the file for each disk. From then
    // on, a disk without the file fails the disk scan, and a sample cannot confirm such a disk.
    bool sequences{};
};
// The kernel's disk sequence number (`diskseq`, Linux 5.15 and later) of each disk identity. A
// new disk or medium gets a new number, also when it gets the old name and device number.
using DiskSequences = std::map<std::wstring, std::uint64_t, std::less<>>;
struct Discovery {
    Catalog catalog;
    // Empty after a failed disk scan and for a kernel without `diskseq`.
    DiskSequences disk_sequences;
    std::optional<Error> cpu_error;
    std::optional<Error> disk_error;
    std::optional<Error> network_error;
    std::optional<Error> route_error;
};
// Application-owned and accessed only by the current joined worker, so the last complete
// inventory survives a failed scan and a worker Retry.
struct Inventory {
    std::vector<Processor> processors;
    std::vector<Device> disks;
    std::vector<Device> networks;
    DiskHistory disk_history;
};
// Online logical processors. Linux CPU n has the identity {group n / 64, number n % 64}. Cores
// are numbered in the order of their first logical processor. The kernel's hybrid PMU lists
// give the class: 1 for cpu_core (performance) and 0 for cpu_atom (efficient). The CPUs of
// cpu_lowpower (low-power efficient) get 0 and the low_power mark. A cpu_atom CPU with no cache
// of level 3 also gets the mark when another online cpu_atom CPU has one (the low-power E-cores
// of Meteor Lake); cache data that is not complete changes no mark and is no error. Without the
// lists no CPU has a class or a mark. Class lists that cannot be used fail the scan, as other
// topology errors do.
[[nodiscard]] Result<std::vector<Processor>> discover_processors(const Path &root);
// Whole disks of the disk drivers, by their kernel names, that are not hidden and not empty. The
// identity is the WWID, else the sysfs device path; a value that is not valid UTF-8 is an error.
// A WWID that two disks report is added to the shared WWIDs of `history`. More than 1,024 disks is
// an error: the shared layout shows no more. If a disk gives a `diskseq`, `history` keeps that
// fact, and a disk without one is an error. Both facts go into `history` at the read of the disk,
// also when the scan fails later. On success, `sequences` gets the `diskseq` of each disk.
[[nodiscard]] Result<std::vector<Device>> discover_disks(const Path &root, DiskHistory &history,
                                                         DiskSequences &sequences);
// The name and the index of a bound interface.
struct InterfaceBinding {
    std::string name;
    std::uint64_t index{};
    bool operator==(const InterfaceBinding &) const = default;
};
// The kind of the entry `name` of /sys/class/net, after a link is followed. Only a folder is an
// interface (true). A missing entry and an entry of another kind, for example the file
// bonding_masters of the bonding driver, are not interfaces (false). A failed check is an error.
// Each reader of an interface name uses it.
[[nodiscard]] Result<bool> interface_folder(const Path &root, std::string_view name);
// The binding that the network settings want now. An empty preference is the automatic choice:
// the hardware interface that is up and has the lowest-metric IPv4 default route, and none for a
// tie. Else it is the interface with that name, if the catalog can list it. A route failure goes
// to `route_error`, and the automatic choice is then none. Another read failure is an error.
// Discovery and each sample use it.
[[nodiscard]] Result<std::optional<InterfaceBinding>>
wanted_interface(const Path &root, const std::string &preference,
                 std::optional<Error> &route_error);
// The interfaces other than loopback whose names the model can keep. The device of the automatic
// choice is `preferred`. A route failure goes to `route_error`; the interfaces stay.
[[nodiscard]] Result<std::vector<Device>> discover_networks(const Path &root,
                                                            std::optional<Error> &route_error);
[[nodiscard]] Discovery discover_devices(const Path &root, DiskHistory &history);
// The view is borrowed from devices and used only while that catalog is live.
[[nodiscard]] const Device *find_device(std::span<const Device> devices,
                                        std::wstring_view preference) noexcept;
[[nodiscard]] std::optional<Device> select_device(const std::vector<Device> &devices,
                                                  const std::wstring &preference);
} // namespace loadbar::linux_os
