#pragma once

#include "model/geometry.hpp"
#include "platform/windows.hpp"

#include <shellapi.h>

#include <vector>

namespace loadbar {
[[nodiscard]] std::vector<Monitor> enumerate_monitors();
struct DeviceNotificationDeleter {
    void operator()(HDEVNOTIFY notification) const noexcept {
        UnregisterDeviceNotification(notification);
    }
};
using DeviceNotification =
    std::unique_ptr<std::remove_pointer_t<HDEVNOTIFY>, DeviceNotificationDeleter>;
[[nodiscard]] DeviceNotification watch_monitors(HWND window) noexcept;
[[nodiscard]] bool monitor_device_change(WPARAM event, LPARAM parameter) noexcept;
[[nodiscard]] Settings load_settings();
[[nodiscard]] Result<void> save_settings(const Settings &settings);
[[nodiscard]] Result<Handle> acquire_instance();
class WindowsShell final : public ShellPort {
  public:
    HWND window{};
    UINT callback{};
    decltype(&SHAppBarMessage) send{&SHAppBarMessage};
    bool add() override;
    void remove() noexcept override;
    Rect query(Rect rectangle, Edge edge) override;
    Rect set(Rect rectangle, Edge edge) override;
    void notify(DWORD message) const;

  private:
    Rect position(DWORD message, Rect rectangle, Edge edge) const;
};
} // namespace loadbar
