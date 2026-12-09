#include "app/tooltip_cache.hpp"
#include "telemetry/collector.hpp"

#include <atomic>
#include <chrono>
#include <stdexcept>

namespace {
void check(bool condition) {
    if (!condition) {
        throw std::runtime_error("Tooltip cache freshness regression");
    }
}
} // namespace

namespace loadbar {
struct SamplingWorkerTests {
    static void require_worker(bool condition, const char *description) {
        if (!condition) {
            throw std::runtime_error(description);
        }
    }

    static BOOL WINAPI reject_post(HWND, UINT, WPARAM, LPARAM) {
        return FALSE;
    }

    static Snapshot observation(double value, Clock::time_point now) {
        Snapshot snapshot;
        auto &reading = snapshot.gauges[std::to_underlying(Gauge::download)];
        reading = {value, Status::valid, Unit::bytes_per_second, now, std::chrono::seconds(1), {}};
        snapshot.network_id = reading.identity = L"worker-test-nic";
        return snapshot;
    }

    static void run() {
        // All waits are bounded. The worker starts paused, and only the fake provider may
        // block until the test advances its configuration.
        Handle discovering(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        Handle continue_discovery(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        Handle reading(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        Handle continue_reading(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        Handle committed(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        require_worker(discovering && continue_discovery && reading && continue_reading &&
                           committed,
                       "Create sampling test events");
        DeviceInventory devices;
        CpuSamples processors;
        TemperatureCadence cadence;
        SessionPeaks peaks;
        DisplayContinuity continuity;
        Latest<Delivery> deliveries;
        Settings settings;
        settings.interval_ms = 250;
        std::atomic_uint scans{};
        unsigned samples{}, temperature_reads{};
        auto io = std::make_unique<SamplingWorker::TestIo>();
        io->post = reject_post;
        io->discover = [&] {
            if (++scans == 1) {
                SetEvent(discovering.get());
                require_worker(WaitForSingleObject(continue_discovery.get(), 5000) == WAIT_OBJECT_0,
                               "First discovery timed out");
            }
            return Discovery{};
        };
        io->counters = [&](Clock::time_point now) {
            switch (++samples) {
            case 1:
                // This cycle passed its discovery checkpoint but becomes obsolete in collection.
                SetEvent(reading.get());
                require_worker(WaitForSingleObject(continue_reading.get(), 5000) == WAIT_OBJECT_0,
                               "Counter test timed out");
                return observation(9000, now);
            case 2:
                // A settings-only generation applies immediately without another scan.
                SetEvent(committed.get());
                return observation(10, now);
            default:
                throw std::runtime_error("Injected worker failure");
            }
        };
        io->temperatures = [&](Snapshot &, Clock::time_point) { ++temperature_reads; };
        SamplingWorker worker(nullptr, WM_APP, deliveries, peaks, continuity, devices, processors,
                              cadence, settings, 1, 21, true, std::move(io));
        require_worker(WaitForSingleObject(discovering.get(), 10) == WAIT_TIMEOUT && scans == 0,
                       "A paused replacement does not open a provider");
        worker.configure(settings, false);
        require_worker(WaitForSingleObject(discovering.get(), 5000) == WAIT_OBJECT_0,
                       "Worker starts the first fake discovery after resume");
        settings.show_temperatures = false;
        worker.configure(settings, false, false, DeviceRefresh::keep);
        SetEvent(continue_discovery.get());
        require_worker(WaitForSingleObject(reading.get(), 5000) == WAIT_OBJECT_0,
                       "Worker resumes after its obsolete discovery");
        require_worker(scans == 2,
                       "The old discovery result must be rejected before provider reads");
        worker.configure(settings, false, false, DeviceRefresh::keep);
        SetEvent(continue_reading.get());
        require_worker(WaitForSingleObject(committed.get(), 5000) == WAIT_OBJECT_0 && scans == 2,
                       "A settings-only generation reuses the already confirmed inventory");
        require_worker(WaitForSingleObject(worker.completion_handle(), 5000) == WAIT_OBJECT_0,
                       "A worker that cannot post still signals its exit");
        worker.stop();
        const auto latest = deliveries.take();
        require_worker(latest && accept_delivery(*latest, 21, 4),
                       "The last accepted generation survives lost sample and terminal posts");
        if (!latest) {
            throw std::runtime_error("Missing accepted worker delivery");
        }
        const auto &rate = latest->snapshot.gauges[std::to_underlying(Gauge::download)];
        require_worker(rate.value == 10 && rate.session_peak == 10 && rate.retained &&
                           rate.retained->value == 10 && temperature_reads == 1,
                       "Obsolete collection updates neither thermal reads nor display history");
    }
};
} // namespace loadbar

void run_optimization_app_tests() {
    using namespace std::chrono_literals;
    using loadbar::Clock;
    using loadbar::TooltipCache;
    using loadbar::TooltipKey;
    const auto now = Clock::time_point{} + 10s;
    const TooltipKey first{2, 3, 4, false};
    TooltipCache cache;
    check(!cache.fresh(first, now));
    cache.remember(first, now + 500ms);
    check(cache.fresh(first, now));
    check(cache.fresh(first, now + 499ms));
    check(!cache.fresh(first, now + 500ms));
    check(!cache.fresh(first, now + 2s));
    // Pointer movement inside a target does not invalidate text. A different target, layout,
    // accepted sample/status revision, or monitor fallback must do so immediately.
    check(!cache.fresh({3, 3, 4, false}, now));
    check(!cache.fresh({2, 4, 4, false}, now));
    check(!cache.fresh({2, 3, 5, false}, now));
    check(!cache.fresh({2, 3, 4, true}, now));
    cache.remember(first, std::nullopt);
    check(cache.fresh(first, now + 1h));
    check(!cache.fresh({2, 3, 5, false}, now + 1h));
    loadbar::SamplingWorkerTests::run();
}
