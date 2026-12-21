#pragma once

#include "model/continuity.hpp"
#include "model/session_peaks.hpp"
#include "platform/linux/system.hpp"
#include "telemetry/linux/collector.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>

namespace loadbar::linux_os {
struct Delivery {
    Snapshot snapshot;
    // Discovery metadata is immutable and shared by the worker, latest slot and UI.
    // Every normal delivery retains it, including when an earlier delivery is coalesced away.
    std::shared_ptr<const Catalog> catalog;
    std::uint64_t worker_id{};
};
[[nodiscard]] inline bool accept_delivery(const Delivery &value, std::uint64_t worker_id,
                                          std::uint64_t generation) noexcept {
    return value.worker_id == worker_id && value.snapshot.generation == generation;
}
// Samples on its own thread at the settings interval and publishes coherent snapshots to a
// one-slot mailbox. The notification descriptor is an eventfd, so a GLib main loop can watch it.
// Stop the previous worker of a mailbox before you construct its replacement: the constructor
// clears the mailbox, and a running worker could fill it again.
class SamplingWorker {
  public:
    SamplingWorker(Latest<Delivery> &destination, SessionPeaks &peaks,
                   DisplayContinuity &continuity, Inventory &inventory, TemperatureCadence &cadence,
                   Settings settings, std::uint64_t generation = 1, std::uint64_t worker_id = 1,
                   bool initially_paused = false, CollectorIo io = {});
    ~SamplingWorker();
    SamplingWorker(const SamplingWorker &) = delete;
    SamplingWorker &operator=(const SamplingWorker &) = delete;
    // Each call restarts the measurement, also a resume: the collector drops every baseline and
    // reading and scans the devices before the next delivery. Calls that come before the worker
    // takes them give one restart.
    void configure(Settings settings, bool paused);
    void stop();
    // Readable when a delivery waits in the latest slot or when the worker thread failed. The
    // descriptor belongs to this worker and closes with it.
    [[nodiscard]] int notification_fd() const noexcept {
        return event_.get();
    }
    // Clears the readable state. Call it before Latest::take: a delivery published after this
    // call makes the descriptor readable again, so no delivery waits unseen.
    void acknowledge() noexcept;
    // True when the worker thread ended because of an exception; the UI then offers Retry.
    [[nodiscard]] bool failed() const noexcept {
        return failed_.load();
    }

  private:
    [[nodiscard]] bool current(std::uint64_t generation, const std::stop_token &token);
    bool notify() const noexcept;
    void run(const std::stop_token &token) noexcept;
    Latest<Delivery> &destination_;
    SessionPeaks &peaks_;
    DisplayContinuity &continuity_;
    Inventory &inventory_;
    TemperatureCadence &cadence_;
    CollectorIo io_;
    FileDescriptor event_;
    std::atomic<bool> failed_{};
    std::mutex mutex_;
    std::condition_variable_any changed_;
    Settings settings_;
    bool paused_{};
    std::uint64_t generation_{1};
    const std::uint64_t worker_id_;
    std::jthread thread_;
};
} // namespace loadbar::linux_os
