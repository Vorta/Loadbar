#pragma once

#include <gio/gio.h>

#include <chrono>
#include <memory>

// The start of a connection to a message bus, without a display.
namespace loadbar::linux_os {
class OpenCalls;

// Connects to a message bus and does not block. A bus can accept the connection of the socket and
// then not answer, so the start has a time limit.
class BusStart {
  public:
    // The result: the connection and an empty text, or null and the reason (UTF-8). The receiver
    // takes its own reference of `bus`.
    using Done = void (*)(GDBusConnection *bus, const char *error, gpointer data) noexcept;
    // `address` is a D-Bus address. `done` runs one time in the default main context of GLib, after
    // the constructor. `open` counts the call until GIO runs its callback, which can be later than
    // the limit.
    BusStart(OpenCalls &open, const char *address, std::chrono::milliseconds limit, Done done,
             gpointer data);
    // Cancels a start that has no result. `done` does not run after that.
    ~BusStart();
    BusStart(const BusStart &) = delete;
    BusStart &operator=(const BusStart &) = delete;

  private:
    struct Call;
    static void on_connection(GObject *source, GAsyncResult *result, gpointer data) noexcept;
    static gboolean on_limit(gpointer data) noexcept;

    std::unique_ptr<GCancellable, decltype(&g_object_unref)> cancel_;
    // The timer of the limit. 0 after the result.
    guint timer_{};
    Done done_;
    gpointer data_;
};
} // namespace loadbar::linux_os
