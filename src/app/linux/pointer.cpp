// Linux only. The guard leaves an empty translation unit for the Windows clang-tidy target,
// which reads every .cpp file under src/ and tests/ with Windows flags.
#if defined(__linux__)
#include "app/linux/pointer.hpp"

#include <glib.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <utility>

namespace loadbar::linux_os {
bool PointerState::event(PointerSpot spot) noexcept {
    spot_ = spot;
    return !std::exchange(hover_, true);
}
bool PointerState::leave() noexcept {
    spot_.reset();
    return std::exchange(hover_, false);
}
void PointerState::moved() noexcept {
    spot_.reset();
}

Clock::time_point last_activity(Clock::time_point asked, std::uint64_t idle_ms) noexcept {
    // Mutter rounds the idle time down to whole milliseconds, so 1 ms more is the longest idle
    // time. A time before the start of the clock gives the start of the clock.
    const auto limit =
        std::chrono::duration_cast<std::chrono::milliseconds>(asked.time_since_epoch());
    if (limit.count() <= 0 || idle_ms >= static_cast<std::uint64_t>(limit.count())) {
        return Clock::time_point{};
    }
    const auto idle =
        std::chrono::milliseconds(static_cast<std::chrono::milliseconds::rep>(idle_ms) + 1);
    return asked - idle;
}
Clock::time_point first_input_after(Clock::time_point known, Clock::time_point last_pointer_event,
                                    Clock::time_point last_input) noexcept {
    // A pointer event after the known input ends it: then the current answer gives the input.
    return known > last_pointer_event ? known : last_input;
}
bool activity_outside(Clock::time_point last_pointer_event, Clock::time_point input,
                      Clock::time_point asked, Clock::duration margin) noexcept {
    return input > last_pointer_event && asked - input > margin;
}
std::string without_autolaunch(std::string_view address) {
    std::string result;
    while (!address.empty()) {
        const auto entry = address.substr(0, address.find(';'));
        address.remove_prefix(std::min(entry.size() + 1, address.size()));
        if (!entry.starts_with("autolaunch:")) {
            result.append(result.empty() ? "" : ";").append(entry);
        }
    }
    return result;
}
OpenCalls::~OpenCalls() {
    gboolean late = FALSE;
    const guint timer = g_timeout_add(
        static_cast<guint>(limit_.count()),
        [](gpointer data) -> gboolean {
            *static_cast<gboolean *>(data) = TRUE;
            return G_SOURCE_CONTINUE;
        },
        &late);
    while (count_ > 0 && late == FALSE) {
        g_main_context_iteration(nullptr, TRUE);
    }
    g_source_remove(timer);
}
} // namespace loadbar::linux_os
#endif
