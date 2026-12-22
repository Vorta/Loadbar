// Linux only. The guard leaves an empty translation unit for the Windows clang-tidy target,
// which reads every .cpp file under src/ and tests/ with Windows flags.
#if defined(__linux__)
#include "fixture.hpp"

#include "app/linux/pointer.hpp"

#include <glib.h>

#include <chrono>
#include <cstdint>
#include <thread>

namespace {
using namespace loadbar;
using namespace loadbar::linux_os;
using loadbar::linux_test::require;
using namespace std::chrono_literals;

void state_tests() {
    PointerState pointer;
    require(!pointer.hover() && !pointer.spot(), "The pointer starts out of the bar");
    // An enter event has no function of PointerState: the hover waits for a motion or a button.
    require(pointer.event({10, 20}) && pointer.hover() && pointer.spot() == PointerSpot{10, 20},
            "A motion event starts the hover and gives the position");
    require(!pointer.event({11, 21}) && pointer.spot() == PointerSpot{11, 21},
            "A second motion event changes only the position");
    require(pointer.leave() && !pointer.hover() && !pointer.spot(),
            "A leave event ends the hover and clears the position");
    require(!pointer.leave() && !pointer.hover() && !pointer.spot(),
            "A second leave event changes nothing");
    pointer.moved();
    require(!pointer.hover() && !pointer.spot(), "A move of the window starts no hover");
    require(pointer.event({30, 5}) && pointer.hover(), "A button event also starts the hover");
    pointer.moved();
    require(pointer.hover() && !pointer.spot(),
            "A move of the window clears the position and keeps the hover");
    require(!pointer.event({31, 6}) && pointer.spot() == PointerSpot{31, 6},
            "The next event after a move gives the position again");
    require(pointer.leave() && !pointer.hover(), "A leave after a move ends the hover");
}

// The decision of the activity guard: the two times and the margin.
void guard_tests() {
    const auto asked = Clock::time_point{} + 1000s;
    require(last_activity(asked, 0) == asked - 1ms,
            "An idle time of 0 gives 1 ms before the question (Mutter rounds down)");
    require(last_activity(asked, 250) == asked - 251ms,
            "The last input is the time of the question less the idle time and 1 ms");
    require(last_activity(asked, 999'998) == asked - 999'999ms, "A long idle time is exact");
    require(last_activity(asked, 1'000'000) == Clock::time_point{},
            "An input before the start of the clock gives the start of the clock");
    require(last_activity(asked, UINT64_MAX) == Clock::time_point{},
            "An idle time longer than the clock gives the start of the clock, with no overflow");
    require(last_activity(Clock::time_point{}, 5) == Clock::time_point{},
            "A question at the start of the clock gives the start of the clock");

    const auto pointer = Clock::time_point{} + 50s;
    require(first_input_after(Clock::time_point{}, pointer, pointer - 2s) == pointer - 2s,
            "With no known input, the answer gives the input (here before the pointer event)");
    require(first_input_after(Clock::time_point{}, pointer, pointer + 20ms) == pointer + 20ms,
            "With no known input, the answer gives the later input");
    require(first_input_after(pointer + 20ms, pointer, pointer + 90ms) == pointer + 20ms,
            "A known later input stays while the input continues");
    require(first_input_after(pointer + 20ms, pointer, pointer - 1ms) == pointer + 20ms,
            "A known later input stays also when an answer gives an earlier input");
    require(first_input_after(pointer - 5ms, pointer, pointer + 30ms) == pointer + 30ms,
            "A pointer event after the known input ends it");
    require(first_input_after(pointer, pointer, pointer - 3ms) == pointer - 3ms,
            "A known input at the time of the pointer event ends");

    constexpr auto margin = 100ms;
    require(!activity_outside(pointer, pointer - 2s, pointer + 10s, margin),
            "An input before the last pointer event (a pointer that rests in the bar) does not "
            "hide");
    require(!activity_outside(pointer, pointer, pointer + 10s, margin),
            "An input at the time of the pointer event does not hide");
    require(!activity_outside(pointer, pointer + 1ms, pointer + 101ms, margin),
            "A later input does not hide at the end of the margin: its pointer event can come");
    require(activity_outside(pointer, pointer + 1ms, pointer + 102ms, margin),
            "A later input with no pointer event in the margin hides (no pointer in the bar, or a "
            "key)");
    require(activity_outside(pointer, pointer + 2s, pointer + 3s, margin),
            "The age of the pointer event has no function: only the age of the input");
    require(activity_outside(pointer, pointer + 1ms, pointer + 2ms, 0ms),
            "A margin of 0 hides each later input that is older than the question");
    require(!activity_outside(pointer, pointer + 1ms, pointer + 1s, 2s),
            "The margin comes from the caller");
}

// The session bus of the activity guard: GLib starts a new bus for an "autolaunch:" entry.
void bus_address_tests() {
    require(without_autolaunch("").empty() && without_autolaunch(";").empty(),
            "No entry gives no address");
    require(without_autolaunch("unix:path=/run/user/1/bus,guid=0a") ==
                "unix:path=/run/user/1/bus,guid=0a",
            "An address of a bus stays as it is");
    require(without_autolaunch("autolaunch:").empty() &&
                without_autolaunch("autolaunch:;autolaunch:scope=user;").empty(),
            "Only autolaunch entries give no address");
    require(without_autolaunch("autolaunch:;unix:path=/a;autolaunch:;tcp:host=b,port=1") ==
                "unix:path=/a;tcp:host=b,port=1",
            "The other entries stay in their order");
    require(without_autolaunch("unix:path=/autolaunch:;autolaunch:") == "unix:path=/autolaunch:",
            "Only the transport of an entry counts");
}

// The end of the open calls. A source of the main context is here the callback of a call.
void open_calls_tests() {
    const auto time_to_end = [](std::chrono::milliseconds limit, auto open) {
        Clock::time_point start;
        {
            OpenCalls calls(limit);
            open(calls);
            start = Clock::now();
        }
        return Clock::now() - start;
    };
    const auto closes = [](gpointer calls) -> gboolean {
        static_cast<OpenCalls *>(calls)->closed();
        return G_SOURCE_REMOVE;
    };
    require(time_to_end(20s, [](OpenCalls &) {}) < 10s, "With no open call, the end does not wait");
    require(time_to_end(20s,
                        [&](OpenCalls &calls) {
                            calls.opened();
                            g_idle_add(closes, &calls);
                            calls.opened();
                            g_timeout_add(20, closes, &calls);
                        }) < 10s,
            "The end does not wait after the last callback");
    require(g_main_context_iteration(nullptr, FALSE) == FALSE, "The end ran each callback");
    const auto late = time_to_end(30ms, [](OpenCalls &calls) { calls.opened(); });
    require(late >= 30ms && late < 10s, "A call with no callback stops the end at the limit");
    std::this_thread::sleep_for(40ms);
    require(g_main_context_iteration(nullptr, FALSE) == FALSE, "The timer of the limit is gone");
}
} // namespace

void run_linux_pointer_tests() {
    state_tests();
    guard_tests();
    bus_address_tests();
    open_calls_tests();
}
#endif
