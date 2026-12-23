// Linux only. The guard leaves an empty translation unit for the Windows clang-tidy target,
// which reads every .cpp file under src/ and tests/ with Windows flags.
#if defined(__linux__)
#include "telemetry/linux/worker.hpp"
#include "fixture.hpp"

#include <atomic>
#include <chrono>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>

#include <poll.h>

namespace {
using loadbar::linux_test::require;
using loadbar::linux_test::Tree;
using namespace std::chrono_literals;
namespace os = loadbar::linux_os;

constexpr int kWaitMilliseconds = 5000;
bool readable(int descriptor, int milliseconds) {
    pollfd entry{descriptor, POLLIN, 0};
    return ::poll(&entry, 1, milliseconds) == 1 && (entry.revents & POLLIN) != 0;
}
// The next delivery of `generation`. Older deliveries can still arrive after a change.
std::optional<os::Delivery> next_delivery(os::SamplingWorker &worker,
                                          loadbar::Latest<os::Delivery> &latest,
                                          std::uint64_t worker_id, std::uint64_t generation) {
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    while (std::chrono::steady_clock::now() < deadline) {
        if (!readable(worker.notification_fd(), kWaitMilliseconds)) {
            return std::nullopt;
        }
        worker.acknowledge();
        auto delivery = latest.take();
        if (delivery && os::accept_delivery(*delivery, worker_id, generation)) {
            return delivery;
        }
    }
    return std::nullopt;
}
struct Owner {
    loadbar::Latest<os::Delivery> latest;
    loadbar::SessionPeaks peaks;
    loadbar::DisplayContinuity continuity;
    os::Inventory inventory;
    os::TemperatureCadence cadence;
};
void delivery_tests() {
    const Tree tree("worker-delivery");
    loadbar::linux_test::write_machine(tree);
    Owner owner;
    loadbar::Settings settings;
    settings.interval_ms = 250;
    os::SamplingWorker worker(owner.latest, owner.peaks, owner.continuity, owner.inventory,
                              owner.cadence, settings, 7, 3, false, {tree.root()});
    const auto first = next_delivery(worker, owner.latest, 3, 7);
    require(first && first->catalog && first->catalog->processors.size() == 4 &&
                first->snapshot.processors.size() == 4 && first->snapshot.disks.size() == 1,
            "The worker delivers a snapshot and its catalog");
    require(first->snapshot.cpu_temperature.metric.status == loadbar::Status::valid,
            "The worker samples temperatures");
    require(owner.inventory.processors.size() == 4, "The worker keeps the inventory");

    settings.interval_ms = 300;
    worker.configure(settings, false);
    const auto second = next_delivery(worker, owner.latest, 3, 8);
    require(second && second->catalog == first->catalog, "A new generation keeps the catalog");

    worker.configure(settings, true);
    worker.acknowledge();
    static_cast<void>(owner.latest.take());
    std::this_thread::sleep_for(600ms);
    if (readable(worker.notification_fd(), 0)) {
        worker.acknowledge();
        const auto late = owner.latest.take();
        require(!late || late->snapshot.generation < 9, "A paused worker delivers nothing new");
    }
    require(!readable(worker.notification_fd(), 0), "Nothing waits after a pause");
    worker.configure(settings, false);
    const auto resumed = next_delivery(worker, owner.latest, 3, 10);
    require(resumed.has_value(), "The worker resumes");
    require(resumed->snapshot.processors[0].utilization.status == loadbar::Status::warming_up &&
                resumed->snapshot.disks[0].read.status == loadbar::Status::warming_up,
            "A resume restarts the measurement, so no rate spans the paused time");
    worker.stop();
    require(!worker.failed(), "A stopped worker did not fail");
}
void failure_tests() {
    const Tree tree("worker-failure");
    loadbar::linux_test::write_machine(tree);
    Owner owner;
    os::CollectorIo io{tree.root()};
    io.discover = []() -> os::Discovery { throw std::runtime_error("Discovery failed"); };
    os::SamplingWorker worker(owner.latest, owner.peaks, owner.continuity, owner.inventory,
                              owner.cadence, {}, 1, 1, false, io);
    require(readable(worker.notification_fd(), kWaitMilliseconds) && worker.failed(),
            "A worker that fails makes its descriptor readable");
    worker.acknowledge();
    require(!owner.latest.take() && !readable(worker.notification_fd(), 0),
            "A failed worker delivers nothing");
}
void replacement_tests() {
    const Tree tree("worker-replacement");
    loadbar::linux_test::write_machine(tree);
    Owner owner;
    loadbar::Settings settings;
    settings.interval_ms = 250;
    {
        os::SamplingWorker first(owner.latest, owner.peaks, owner.continuity, owner.inventory,
                                 owner.cadence, settings, 1, 1, false, {tree.root()});
        require(readable(first.notification_fd(), kWaitMilliseconds), "The first worker delivers");
        // The owner replaces the worker before it takes the delivery.
        first.stop();
    }
    os::SamplingWorker second(owner.latest, owner.peaks, owner.continuity, owner.inventory,
                              owner.cadence, settings, 2, 2, false, {tree.root()});
    require(next_delivery(second, owner.latest, 2, 2).has_value(),
            "A replacement worker notifies also when the old delivery was not taken");
}
// A second disk with its sysfs entry and its /proc/diskstats record.
void add_disk(const Tree &tree) {
    const std::string disk = "sys/block/nvme1n1/";
    tree.write(disk + "size", "1000\n");
    tree.write(disk + "dev", "259:5\n");
    tree.write(disk + "wwid", "eui.0200000000000003\n");
    tree.write(disk + "diskseq", "2\n");
    tree.folder(disk + "device");
    auto stats = loadbar::linux_test::diskstats(0, 0, 0);
    stats += " 259 5 nvme1n1 1 0 8 1 0 0 0 0 0 1 1 0 0 0 0 0 0\n";
    tree.write("proc/diskstats", stats);
}
void catalog_tests() {
    const Tree tree("worker-catalog");
    loadbar::linux_test::write_machine(tree);
    Owner owner;
    loadbar::Settings settings;
    settings.interval_ms = 250;
    std::atomic<os::SamplingWorker *> active{};
    std::atomic<unsigned> scans{};
    os::CollectorIo io{tree.root()};
    // A settings change arrives during the second scan, which is the early scan for the new disk.
    io.discover = [&] {
        auto discovery = os::discover_devices(tree.root(), owner.inventory.disk_history);
        auto *worker = active.load();
        if (++scans == 2 && worker != nullptr) {
            worker->configure(settings, false);
        }
        return discovery;
    };
    os::SamplingWorker worker(owner.latest, owner.peaks, owner.continuity, owner.inventory,
                              owner.cadence, settings, 1, 1, false, io);
    active.store(&worker);
    require(next_delivery(worker, owner.latest, 1, 1).has_value(), "The first delivery");
    add_disk(tree);
    const auto delivery = next_delivery(worker, owner.latest, 1, 2);
    require(delivery && delivery->catalog && scans.load() >= 2, "A delivery after the early scan");
    require(delivery->catalog->disks.size() == 2 && delivery->snapshot.disks.size() == 2,
            "The catalog and the snapshot of one delivery agree");
    worker.stop();
}
} // namespace

void run_linux_worker_tests() {
    delivery_tests();
    failure_tests();
    replacement_tests();
    catalog_tests();
}
#endif
