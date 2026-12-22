#pragma once

#include "model/model.hpp"
#include "telemetry/linux/worker.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace loadbar::linux_os {
// The state of the bar between the main loop and the sampling worker: the snapshot that the bar
// shows, the worker ID and the generation of the deliveries that the bar accepts, and the pause
// state. The counts follow SamplingWorker: a new worker gets worker_id() and generation() in its
// constructor, and each configure() of a worker counts its generation one up. It has no GTK call,
// so the tests need no display.
class WorkerLink {
  public:
    // What a change did. `changed`: the snapshot changed, so the bar draws again. `place`: the
    // processors (identity, core, mapping, class and low-power mark) or the number of disk widgets
    // changed, so the readable thickness can change and the bar is placed again.
    struct Update {
        bool changed{};
        bool place{};
        bool operator==(const Update &) const = default;
    };
    [[nodiscard]] std::uint64_t worker_id() const noexcept {
        return worker_id_;
    }
    [[nodiscard]] std::uint64_t generation() const noexcept {
        return generation_;
    }
    [[nodiscard]] bool paused() const noexcept {
        return activity_.paused();
    }
    // True from a failure of a worker until a delivery of a later worker.
    [[nodiscard]] bool failed() const noexcept {
        return failed_;
    }
    [[nodiscard]] const Snapshot &snapshot() const noexcept {
        return snapshot_;
    }
    // The device catalog of the last accepted delivery. Empty before the first one.
    [[nodiscard]] const std::shared_ptr<const Catalog> &catalog() const noexcept {
        return catalog_;
    }
    // Counts one up at each change of the snapshot, so a frame can tell if it shows the current
    // snapshot.
    [[nodiscard]] std::uint64_t revision() const noexcept {
        return revision_;
    }
    // Takes the value of Latest::take after the descriptor of the worker became readable. An empty
    // value, or a delivery of another worker or of another generation, changes nothing. An
    // accepted delivery replaces the snapshot and the catalog and ends the failed state.
    [[nodiscard]] Update deliver(std::optional<Delivery> delivery, const Settings &settings);
    // The worker thread failed: accepts the last delivery as deliver() does, then gives the
    // snapshot the error status, as on Windows.
    [[nodiscard]] Update fail(std::optional<Delivery> delivery, const Settings &settings);
    // The PrepareForSleep signal of logind: true before a suspend and false after the resume.
    // Returns true when the pause state changes. The generation then counts one up, and the caller
    // must call configure(settings, paused()) on the current worker. While no worker failed, the
    // snapshot gets the warming-up status, as on Windows. The GPU readings and the RAM temperature
    // keep their status, because the Linux telemetry has no source that could give them later. A
    // locked screen does not pause the worker in the first Linux build.
    [[nodiscard]] bool set_suspended(bool suspended);
    // Retry: the next worker gets the next worker ID and the next generation, so the bar accepts
    // no delivery of the old worker. The failed state stays until the new worker delivers.
    void next_worker() noexcept;
    // New settings for the current worker (Apply): the generation counts one up, and the caller
    // must call configure(settings, paused()) on the current worker. The bar then accepts no
    // delivery that the worker made with the old settings.
    void reconfigure() noexcept {
        ++generation_;
    }
    // The settings select another network interface (Apply): `preference` is the new network_id.
    // The snapshot gets the device that the catalog has for it, by the rule of the worker. When
    // that is another device than before, the rates, the session peaks and the retained values of
    // the old interface go, and the new rates are warming up until the next delivery. They are
    // unavailable when the catalog has no such device, and an error after a failure of the worker.
    void select_network(const std::wstring &preference);
    // Marks the values that are too old with expire_snapshot of the model. Returns true when a
    // status changed.
    [[nodiscard]] bool expire(Clock::time_point now, const Settings &settings);
    // The next time after `now` when a text changes with no delivery, as schedule_refresh on
    // Windows: a valid value becomes stale (then call expire()), or, only while the user can read
    // the details (`details`: a tooltip or the readings of the Settings window), the age of a
    // retained value changes. The ages also change after a failure of the worker, when no value
    // can become stale. Empty when there is no such time, and in a pause.
    [[nodiscard]] std::optional<Clock::time_point>
    next_refresh(Clock::time_point now, const Settings &settings, bool details) const noexcept;

  private:
    Snapshot snapshot_;
    std::shared_ptr<const Catalog> catalog_;
    ActivityState activity_;
    std::uint64_t worker_id_{1};
    std::uint64_t generation_{1};
    std::uint64_t revision_{};
    bool failed_{};
};
// The text scale for Renderer::draw from the font resolution of the GDK screen (96 times the text
// factor of the desktop; -1 when no resolution is set). The renderer accepts 1 to 2.25, the range
// of the model, so a factor outside it is limited to it. A resolution that is not set or not a
// positive number gives 1.
[[nodiscard]] float text_scale(double resolution) noexcept;
} // namespace loadbar::linux_os
