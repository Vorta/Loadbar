// Linux only. The guard leaves an empty translation unit for the Windows clang-tidy target,
// which reads every .cpp file under src/ and tests/ with Windows flags.
#if defined(__linux__)
#include "telemetry/linux/worker.hpp"

#include <cerrno>
#include <chrono>
#include <cstdint>
#include <optional>
#include <system_error>
#include <utility>

#include <sys/eventfd.h>
#include <unistd.h>

namespace loadbar::linux_os {
namespace {
FileDescriptor create_event() {
    FileDescriptor event(::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK));
    if (!event) {
        const int event_error = errno;
        throw std::system_error(event_error, std::generic_category(), "eventfd");
    }
    return event;
}
// The collector asks for an early scan when a disk or a temperature sensor changes, or when the
// wanted network binding differs from the bound one. Thus a device that comes and goes causes at
// most one scan in this time.
constexpr auto kEarlyScanSpacing = std::chrono::seconds(2);
constexpr auto kDiscoveryPeriod = std::chrono::seconds(30);
} // namespace

SamplingWorker::SamplingWorker(Latest<Delivery> &destination, SessionPeaks &peaks,
                               DisplayContinuity &continuity, Inventory &inventory,
                               TemperatureCadence &cadence, Settings settings,
                               std::uint64_t generation, std::uint64_t worker_id,
                               bool initially_paused, CollectorIo io)
    : destination_(destination), peaks_(peaks), continuity_(continuity), inventory_(inventory),
      cadence_(cadence), io_(std::move(io)), event_(create_event()), settings_(std::move(settings)),
      paused_(initially_paused), generation_(generation), worker_id_(worker_id) {
    // The last delivery of the previous worker can still wait in the mailbox. Its pending state
    // stops each later publish from a notification, and the descriptor of that worker is closed.
    // The take clears both before the thread starts; the delivery has another worker ID.
    static_cast<void>(destination_.take());
    thread_ = std::jthread([this](const std::stop_token &token) { run(token); });
}
SamplingWorker::~SamplingWorker() {
    stop();
}
void SamplingWorker::configure(Settings settings, bool paused) {
    {
        std::lock_guard lock(mutex_);
        settings_ = std::move(settings);
        paused_ = paused;
        ++generation_;
    }
    changed_.notify_all();
}
void SamplingWorker::stop() {
    if (thread_.joinable()) {
        thread_.request_stop();
        changed_.notify_all();
        thread_.join();
    }
}
void SamplingWorker::acknowledge() noexcept {
    // EAGAIN means that nothing was pending. A read of an eventfd sets its counter to zero.
    for (;;) {
        std::uint64_t count{};
        if (::read(event_.get(), &count, sizeof count) >= 0 || errno != EINTR) {
            return;
        }
    }
}
bool SamplingWorker::current(std::uint64_t generation, const std::stop_token &token) {
    std::lock_guard lock(mutex_);
    return generation == generation_ && !paused_ && !token.stop_requested();
}
bool SamplingWorker::notify() const noexcept {
    const std::uint64_t one = 1;
    for (;;) {
        const auto written = ::write(event_.get(), &one, sizeof one);
        if (written == static_cast<ssize_t>(sizeof one)) {
            return true;
        }
        if (written < 0 && errno == EINTR) {
            continue;
        }
        return false;
    }
}
void SamplingWorker::run(const std::stop_token &token) noexcept {
    bool failed{};
    try {
        Collector collector(inventory_, cadence_, std::move(io_));
        std::optional<std::uint64_t> applied;
        std::shared_ptr<const Catalog> catalog;
        auto next_discovery = Clock::time_point{};
        auto next_early_scan = Clock::time_point{};
        Settings settings;
        std::uint64_t generation{};
        bool copied_settings{};
        while (!token.stop_requested()) {
            {
                std::unique_lock lock(mutex_);
                // Linux sources hold no handle or request between samples, so a pause has
                // nothing to release. The resume is a configure call, which restarts the
                // measurement, so no rate spans the paused time.
                changed_.wait(lock, token, [&] { return !paused_; });
                if (token.stop_requested()) {
                    break;
                }
                if (!copied_settings || generation != generation_) {
                    settings = settings_;
                    generation = generation_;
                    copied_settings = true;
                }
            }
            const auto begin = Clock::now();
            const bool restart = applied != generation;
            const bool early = collector.rescan_wanted() && begin >= next_early_scan;
            if (restart || begin >= next_discovery || early) {
                if (!current(generation, token)) {
                    continue;
                }
                if (restart) {
                    collector.configure(settings);
                    applied = generation;
                } else {
                    collector.rescan();
                }
                next_discovery = begin + kDiscoveryPeriod;
                next_early_scan = begin + kEarlyScanSpacing;
                // The scan changed the collector. Keep the shared catalog equal to it before
                // the next check, also when that check discards this sample.
                if (!catalog || !same_catalog(*catalog, collector.catalog())) {
                    catalog = std::make_shared<const Catalog>(collector.catalog());
                }
            }
            if (!current(generation, token)) {
                continue;
            }
            auto snapshot = collector.sample_counters();
            if (!current(generation, token)) {
                continue;
            }
            collector.sample_temperatures(snapshot);
            // This check commits the sample to the generation active at this instant. Later
            // UI changes cannot relabel it, and can reject delivery without losing valid peaks.
            if (!current(generation, token)) {
                continue;
            }
            peaks_.observe(snapshot, settings);
            continuity_.observe(snapshot, settings);
            snapshot.generation = generation;
            destination_.publish(Delivery{std::move(snapshot), catalog, worker_id_},
                                 [&] { return notify(); });
            const auto finished = Clock::now();
            const auto period = std::chrono::milliseconds(settings.interval_ms);
            const auto deadline = begin + period > finished ? begin + period : finished + period;
            std::unique_lock lock(mutex_);
            changed_.wait_until(lock, token, deadline, [&] { return generation_ != generation; });
        }
    } catch (...) {
        failed = true;
    }
    if (failed) {
        failed_.store(true);
        if (!token.stop_requested()) {
            static_cast<void>(notify());
        }
    }
}
} // namespace loadbar::linux_os

#endif
