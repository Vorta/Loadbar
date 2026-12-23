// Linux only. The guard leaves an empty translation unit for the Windows clang-tidy target,
// which reads every .cpp file under src/ and tests/ with Windows flags.
#if defined(__linux__)
#include "app/linux/bus_start.hpp"

#include "app/linux/pointer.hpp"

#include <utility>

namespace loadbar::linux_os {
// The open call. GIO runs its callback also after a cancel, so the callback reads the cancellable
// first and uses the BusStart only when the call is not cancelled. The callback deletes the call.
struct BusStart::Call {
    Call(OpenCalls &calls, GCancellable *cancellable, BusStart &owner) noexcept
        : open(calls), cancel(G_CANCELLABLE(g_object_ref(cancellable))), start(owner) {
        open.opened();
    }
    ~Call() {
        g_object_unref(cancel);
        open.closed();
    }
    Call(const Call &) = delete;
    Call &operator=(const Call &) = delete;
    OpenCalls &open;
    GCancellable *cancel;
    BusStart &start;
};

BusStart::BusStart(OpenCalls &open, const char *address, std::chrono::milliseconds limit, Done done,
                   gpointer data)
    : cancel_(g_cancellable_new(), g_object_unref), done_(done), data_(data) {
    auto call = std::make_unique<Call>(open, cancel_.get(), *this);
    timer_ = g_timeout_add(static_cast<guint>(limit.count()), on_limit, this);
    g_dbus_connection_new_for_address(
        address,
        static_cast<GDBusConnectionFlags>(G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT |
                                          G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION),
        nullptr, cancel_.get(), on_connection, call.release());
}
BusStart::~BusStart() {
    if (timer_ != 0) {
        g_source_remove(timer_);
    }
    g_cancellable_cancel(cancel_.get());
}
void BusStart::on_connection(GObject *, GAsyncResult *result, gpointer data) noexcept {
    const std::unique_ptr<Call> call(static_cast<Call *>(data));
    GError *error = nullptr;
    GDBusConnection *bus = g_dbus_connection_new_for_address_finish(result, &error);
    if (g_cancellable_is_cancelled(call->cancel) == FALSE) {
        auto &self = call->start;
        g_source_remove(std::exchange(self.timer_, 0));
        self.done_(bus, error != nullptr ? error->message : "", self.data_);
    }
    g_clear_error(&error);
    g_clear_object(&bus);
}
gboolean BusStart::on_limit(gpointer data) noexcept {
    auto &self = *static_cast<BusStart *>(data);
    self.timer_ = 0;
    g_cancellable_cancel(self.cancel_.get());
    self.done_(nullptr, "no answer in the time limit", self.data_);
    return G_SOURCE_REMOVE;
}
} // namespace loadbar::linux_os
#endif
