#pragma once

#include "model/model.hpp"

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

// The pointer in the bar, from the events of the drawing area, without a display.
namespace loadbar::linux_os {
// A position in the drawing area, in logical pixels.
struct PointerSpot {
    float x{}, y{};
    bool operator==(const PointerSpot &) const = default;
};

// The hover state of the bar and the position of the last pointer event in it.
//
// An enter event alone does not show that the pointer is in the bar. On GNOME with Wayland the
// bar is an XWayland window, and the X server can send an enter event while the pointer is on a
// Wayland window (a record of such a desktop shows it). A position that the program asks from the
// X server is then also wrong. So only a motion or a button event in the bar starts the hover,
// and only such an event gives the position of the tooltip. A leave event ends both. The Windows
// bar also starts the hover with a mouse move (WM_MOUSEMOVE), not with an enter.
class PointerState {
  public:
    // A motion or a button event at `spot`. True when the hover starts.
    bool event(PointerSpot spot) noexcept;
    // A leave event, or the bar hides. True when the hover ends.
    bool leave() noexcept;
    // The window has a new origin or a new scale: the last position is no longer the position of
    // the pointer in the area. A new size with the same origin and scale needs no call, because the
    // position stays correct. The hover stays until a leave event.
    void moved() noexcept;
    [[nodiscard]] bool hover() const noexcept {
        return hover_;
    }
    // The position of the last motion or button event after the last leave() and the last moved().
    // Empty when there is no such event.
    [[nodiscard]] const std::optional<PointerSpot> &spot() const noexcept {
        return spot_;
    }

  private:
    bool hover_{};
    std::optional<PointerSpot> spot_;
};

// The activity guard of the tooltip. On GNOME with Wayland, XWayland can send no leave event when
// the pointer goes from the bar to a Wayland window, and a query of the X server then also gives
// the bar. While a tooltip shows, the bar asks Mutter for the time of the last input of the user.
// The bar gets each input in the bar as a pointer event, a short time after Mutter gets it. If the
// bar gets no pointer event in a margin after an input, the input was not in the bar: the pointer
// is not in the bar, or the input came from another device (for example the keyboard). A pointer
// event is here a motion, button or scroll event. An enter event is not, because it can come while
// the pointer is on a Wayland window (PointerState).

// The earliest time that the last input of the user can have. `asked` is the time when the bar
// sent the question, and `idle_ms` is the idle time of the answer. Mutter measures the idle time
// after `asked` and gives whole milliseconds, so the result is 1 ms earlier than `asked` less the
// idle time.
[[nodiscard]] Clock::time_point last_activity(Clock::time_point asked,
                                              std::uint64_t idle_ms) noexcept;
// The first input after the last pointer event of the bar that the guard knows. `known` is the
// result of the previous answer (the start of the clock before the first answer), and `last_input`
// is the input of the current answer. When no input is later than the last pointer event, the
// result is also not later.
[[nodiscard]] Clock::time_point first_input_after(Clock::time_point known,
                                                  Clock::time_point last_pointer_event,
                                                  Clock::time_point last_input) noexcept;
// True when `input` is later than the last pointer event of the bar and `asked` is later than
// `input` by more than `margin`: the bar got no pointer event for the input in the margin.
[[nodiscard]] bool activity_outside(Clock::time_point last_pointer_event, Clock::time_point input,
                                    Clock::time_point asked, Clock::duration margin) noexcept;
// The D-Bus address list `address` without its "autolaunch:" entries. GLib starts a new session bus
// (dbus-launch) for such an entry, and the guard must start no bus. Empty when no other entry is
// there.
[[nodiscard]] std::string without_autolaunch(std::string_view address);
// The number of the open asynchronous D-Bus calls: the calls of the guard and the connection to the
// system bus (BusStart in bus_start.hpp). GIO runs the callback of a call in the default main
// context of GLib, also after a cancel, and the callback frees the data of the call. Nothing runs
// that context after the main loop, so the destructor runs it until no call is open.
// Cancel the calls before. The destructor waits at most `limit`: GDBus does not cancel the first
// message of a connection (Hello), so a bus with no answer can keep a call open for a longer time.
// The data of such a call stays until the process ends, and no code can run the context after that.
class OpenCalls {
  public:
    explicit OpenCalls(std::chrono::milliseconds limit) noexcept : limit_(limit) {}
    ~OpenCalls();
    OpenCalls(const OpenCalls &) = delete;
    OpenCalls &operator=(const OpenCalls &) = delete;
    void opened() noexcept {
        ++count_;
    }
    void closed() noexcept {
        --count_;
    }

  private:
    std::chrono::milliseconds limit_;
    int count_{};
};
} // namespace loadbar::linux_os
