#include "platform/desktop.hpp"

#include <dbt.h>
#include <roapi.h>
#include <sddl.h>
#include <shellapi.h>
#include <shellscalingapi.h>
#include <windows.devices.display.core.h>
#include <wrl/wrappers/corewrappers.h>

#include <algorithm>
#include <array>
#include <format>
#include <limits>
#include <tuple>

namespace loadbar {
std::wstring error_text(const Error &error) {
    return std::format(L"{} (0x{:08X})", error.operation, error.code);
}
std::wstring utf16(const std::string &text) {
    if (text.empty() || text.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        return {};
    }
    const auto count = static_cast<int>(text.size());
    const int size =
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), count, nullptr, 0);
    if (size <= 0) {
        return L"Invalid UTF-8";
    }
    std::wstring result;
    result.resize_and_overwrite(static_cast<std::size_t>(size),
                                [&](wchar_t *data, std::size_t capacity) noexcept -> std::size_t {
                                    if (capacity < static_cast<std::size_t>(size)) {
                                        return 0;
                                    }
                                    const int written =
                                        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                                            text.data(), count, data, size);
                                    return written == size ? static_cast<std::size_t>(written) : 0;
                                });
    if (result.empty()) {
        return L"Invalid UTF-8";
    }
    return result;
}
namespace {
using ABI::Windows::Devices::Display::Core::IDisplayManager;
using ABI::Windows::Devices::Display::Core::IDisplayManagerStatics;
using ABI::Windows::Devices::Display::Core::IDisplayTarget;
using ABI::Windows::Foundation::IClosable;
using Microsoft::WRL::ComPtr;
using Microsoft::WRL::Wrappers::HString;
using Microsoft::WRL::Wrappers::HStringReference;

// GUID_DEVINTERFACE_MONITOR, from the Windows SDK's ntddvdeo.h.
constexpr GUID kMonitorInterface{
    0xe6f07b5f, 0xee97, 0x4a90, {0xb0, 0x76, 0x33, 0xf5, 0x7b, 0xf4, 0xea, 0xa7}};

std::wstring_view string_view(const HString &string) noexcept {
    unsigned length{};
    const auto *data = string.GetRawBuffer(&length);
    return {data, length};
}

void add_stable_monitor_ids(std::span<Monitor> monitors) {
    if (std::ranges::all_of(monitors,
                            [](const Monitor &monitor) { return monitor.identity.empty(); })) {
        return;
    }

    ComPtr<IDisplayManagerStatics> factory;
    const HStringReference name(L"Windows.Devices.Display.Core.DisplayManager");
    if (FAILED(RoGetActivationFactory(name.Get(), IID_PPV_ARGS(factory.GetAddressOf())))) {
        return;
    }
    struct DisplayManager {
        ComPtr<IDisplayManager> manager;
        ComPtr<IClosable> closable;
        ~DisplayManager() {
            if (closable) {
                closable->Close();
            }
        }
    } display;
    if (FAILED(factory->Create(ABI::Windows::Devices::Display::Core::DisplayManagerOptions_None,
                               display.manager.GetAddressOf())) ||
        !display.manager || FAILED(display.manager.As(&display.closable))) {
        return;
    }
    ComPtr<__FIVectorView_1_Windows__CDevices__CDisplay__CCore__CDisplayTarget> targets;
    unsigned count{};
    if (FAILED(display.manager->GetCurrentTargets(targets.GetAddressOf())) || !targets ||
        FAILED(targets->get_Size(&count)) || count > 1024) {
        return;
    }
    std::vector<MonitorIdentity> identities;
    for (unsigned index = 0; index < count; ++index) {
        ComPtr<IDisplayTarget> target;
        if (FAILED(targets->GetAt(index, target.GetAddressOf())) || !target) {
            continue;
        }
        boolean connected{};
        HString path;
        if (FAILED(target->get_IsConnected(&connected)) || !connected ||
            FAILED(target->get_DeviceInterfacePath(path.GetAddressOf()))) {
            continue;
        }
        const auto candidate = string_view(path);
        if (candidate.empty() || !std::ranges::any_of(monitors, [&](const Monitor &monitor) {
                return same_device_path(candidate, monitor.identity.path);
            })) {
            continue;
        }
        HString id;
        const auto status = target->get_StableMonitorId(id.GetAddressOf());
        const auto stable_id = SUCCEEDED(status) ? string_view(id) : std::wstring_view{};
        identities.push_back(
            {std::wstring(candidate), valid_device_id(stable_id) ? std::wstring(stable_id) : L""});
    }
    for (auto &monitor : monitors) {
        const auto matches = [&](const MonitorIdentity &identity) {
            return same_device_path(monitor.identity.path, identity.path);
        };
        if (std::ranges::count_if(identities, matches) == 1) {
            monitor.identity.stable_id = std::ranges::find_if(identities, matches)->stable_id;
        }
    }
}

struct DisplayPath {
    std::wstring source, path, label;
    Rect bounds;
    bool quarter_turn{};
};
std::vector<DisplayPath> active_display_paths() {
    constexpr UINT32 flags = QDC_ONLY_ACTIVE_PATHS | QDC_VIRTUAL_MODE_AWARE;
    for (int attempt = 0; attempt < 3; ++attempt) {
        UINT32 path_count{}, mode_count{};
        if (GetDisplayConfigBufferSizes(flags, &path_count, &mode_count) != ERROR_SUCCESS ||
            path_count == 0 || mode_count == 0 || path_count > 1024 || mode_count > 4096) {
            return {};
        }
        std::vector<DISPLAYCONFIG_PATH_INFO> paths(path_count);
        std::vector<DISPLAYCONFIG_MODE_INFO> modes(mode_count);
        const auto code = QueryDisplayConfig(flags, &path_count, paths.data(), &mode_count,
                                             modes.data(), nullptr);
        if (code == ERROR_INSUFFICIENT_BUFFER) {
            continue;
        }
        if (code != ERROR_SUCCESS || path_count > paths.size() || mode_count > modes.size()) {
            return {};
        }

        std::vector<DisplayPath> result;
        result.reserve(path_count);
        for (const auto &path : std::span(paths).first(path_count)) {
            if (!path.targetInfo.targetAvailable || (path.flags & DISPLAYCONFIG_PATH_ACTIVE) == 0) {
                continue;
            }
            const auto &source_path = path.sourceInfo;
            const UINT32 index = (path.flags & DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE) != 0
                                     ? source_path.sourceModeInfoIdx
                                     : source_path.modeInfoIdx;
            if (index >= mode_count ||
                modes[index].infoType != DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE ||
                modes[index].id != source_path.id ||
                modes[index].adapterId.LowPart != source_path.adapterId.LowPart ||
                modes[index].adapterId.HighPart != source_path.adapterId.HighPart) {
                continue;
            }
            const auto &mode = modes[index].sourceMode;
            const auto right = static_cast<std::int64_t>(mode.position.x) + mode.width;
            const auto bottom = static_cast<std::int64_t>(mode.position.y) + mode.height;
            if (!std::in_range<int>(right) || !std::in_range<int>(bottom)) {
                continue;
            }
            DISPLAYCONFIG_SOURCE_DEVICE_NAME source{{DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME,
                                                     sizeof(DISPLAYCONFIG_SOURCE_DEVICE_NAME),
                                                     source_path.adapterId, source_path.id}};
            DISPLAYCONFIG_TARGET_DEVICE_NAME target{{DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME,
                                                     sizeof(DISPLAYCONFIG_TARGET_DEVICE_NAME),
                                                     path.targetInfo.adapterId,
                                                     path.targetInfo.id}};
            if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS ||
                !source.viewGdiDeviceName[0]) {
                continue;
            }
            const auto target_status = DisplayConfigGetDeviceInfo(&target.header);
            result.push_back(
                {source.viewGdiDeviceName,
                 target_status == ERROR_SUCCESS ? target.monitorDevicePath : L"",
                 target_status == ERROR_SUCCESS ? target.monitorFriendlyDeviceName : L"",
                 {mode.position.x, mode.position.y, static_cast<int>(right),
                  static_cast<int>(bottom)},
                 path.targetInfo.rotation == DISPLAYCONFIG_ROTATION_ROTATE90 ||
                     path.targetInfo.rotation == DISPLAYCONFIG_ROTATION_ROTATE270});
        }
        return result;
    }
    return {};
}

struct MonitorContext {
    std::vector<Monitor> monitors;
    std::span<const DisplayPath> paths;
    bool failed{};
};
BOOL CALLBACK monitor_callback(HMONITOR handle, HDC, LPRECT, LPARAM parameter) noexcept {
    auto &context = *message_pointer<MonitorContext *>(parameter);
    try {
        MONITORINFOEXW info{};
        info.cbSize = sizeof(info);
        if (!GetMonitorInfoW(handle, &info)) {
            return TRUE;
        }
        Monitor monitor;
        monitor.bounds = {info.rcMonitor.left, info.rcMonitor.top, info.rcMonitor.right,
                          info.rcMonitor.bottom};
        if (!valid_rect(monitor.bounds)) {
            return TRUE;
        }
        monitor.primary = (info.dwFlags & MONITORINFOF_PRIMARY) != 0;
        monitor.label = L"Display";
        unsigned dpi_y{};
        if (FAILED(GetDpiForMonitor(handle, MDT_EFFECTIVE_DPI, &monitor.dpi, &dpi_y))) {
            monitor.dpi = 96;
        }
        // CCD can report unrotated dimensions with a desktop origin. A monitor's AppBar
        // bounds must always come from GDI. Clones sharing those bounds are ambiguous.
        const auto has_bounds = [&](const DisplayPath &path) {
            return matches_display_source(monitor.bounds, path.bounds, path.quarter_turn);
        };
        const auto has_source = [&](const DisplayPath &path) {
            return same_device_path(path.source, info.szDevice);
        };
        const auto relates = [&](const DisplayPath &path) {
            return has_source(path) || has_bounds(path);
        };
        const auto path = std::ranges::find_if(context.paths, relates);
        if (path != context.paths.end() && has_source(*path) && has_bounds(*path) &&
            std::ranges::none_of(path + 1, context.paths.end(), relates)) {
            if (valid_device_id(path->path)) {
                monitor.identity.path = path->path;
            }
            if (!path->label.empty()) {
                monitor.label = path->label;
            }
        }
        // An unresolved identity is intentionally not persisted as DISPLAYn or HMONITOR.
        monitor.label +=
            std::format(L" ({} x {}, at {}, {}{})", monitor.bounds.right - monitor.bounds.left,
                        monitor.bounds.bottom - monitor.bounds.top, monitor.bounds.left,
                        monitor.bounds.top, monitor.primary ? L", primary" : L"");
        context.monitors.push_back(std::move(monitor));
        return TRUE;
    } catch (...) {
        context.failed = true;
        return FALSE;
    }
}
unsigned shell_edge(Edge edge) {
    switch (edge) {
    case Edge::left:
        return ABE_LEFT;
    case Edge::top:
        return ABE_TOP;
    case Edge::right:
        return ABE_RIGHT;
    default:
        return ABE_BOTTOM;
    }
}
} // namespace
std::vector<Monitor> enumerate_monitors() {
    const auto paths = active_display_paths();
    MonitorContext context{.paths = paths};
    if (!EnumDisplayMonitors(nullptr, nullptr, monitor_callback,
                             reinterpret_cast<LPARAM>(&context)) ||
        context.failed) {
        return {};
    }
    add_stable_monitor_ids(context.monitors);
    std::ranges::sort(context.monitors, [](const Monitor &a, const Monitor &b) {
        if (a.primary != b.primary) {
            return a.primary;
        }
        return std::tie(a.bounds.left, a.bounds.top, a.identity.path) <
               std::tie(b.bounds.left, b.bounds.top, b.identity.path);
    });
    return context.monitors;
}
DeviceNotification watch_monitors(HWND window) noexcept {
    DEV_BROADCAST_DEVICEINTERFACE_W filter{};
    filter.dbcc_size = sizeof(filter);
    filter.dbcc_devicetype = DBT_DEVTYP_DEVICEINTERFACE;
    filter.dbcc_classguid = kMonitorInterface;
    return DeviceNotification(
        RegisterDeviceNotificationW(window, &filter, DEVICE_NOTIFY_WINDOW_HANDLE));
}
bool monitor_device_change(WPARAM event, LPARAM parameter) noexcept {
    if ((event != DBT_DEVICEARRIVAL && event != DBT_DEVICEREMOVECOMPLETE) || !parameter) {
        return false;
    }
    const auto *header = message_pointer<const DEV_BROADCAST_HDR *>(parameter);
    if (header->dbch_size < offsetof(DEV_BROADCAST_DEVICEINTERFACE_W, dbcc_name) ||
        header->dbch_devicetype != DBT_DEVTYP_DEVICEINTERFACE) {
        return false;
    }
    const auto *device = message_pointer<const DEV_BROADCAST_DEVICEINTERFACE_W *>(parameter);
    return device->dbcc_classguid == kMonitorInterface;
}
Settings load_settings() {
    DWORD bytes{}, type{};
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Loadbar", L"Settings", RRF_RT_REG_SZ, &type,
                     nullptr, &bytes) != ERROR_SUCCESS ||
        bytes < sizeof(wchar_t) || bytes > (kMaximumSettingsCharacters + 1) * sizeof(wchar_t) ||
        bytes % sizeof(wchar_t) != 0) {
        return {};
    }
    std::wstring buffer(bytes / sizeof(wchar_t), L'\0');
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Loadbar", L"Settings", RRF_RT_REG_SZ, &type,
                     buffer.data(), &bytes) != ERROR_SUCCESS) {
        return {};
    }
    buffer.resize(bytes / sizeof(wchar_t));
    if (buffer.empty() || buffer.back() != L'\0') {
        return {};
    }
    buffer.pop_back();
    return decode_settings(buffer).value_or(Settings{});
}
Result<void> save_settings(const Settings &settings) {
    if (!valid_settings(settings)) {
        return std::unexpected(Error{L"Validate settings", ERROR_INVALID_DATA});
    }
    RegistryKey key;
    auto code = RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Loadbar", 0, nullptr, 0,
                                KEY_SET_VALUE, nullptr, &key.value, nullptr);
    if (code != ERROR_SUCCESS) {
        return std::unexpected(Error{L"Open settings", static_cast<DWORD>(code)});
    }
    const auto text = encode_settings(settings);
    if (text.size() > kMaximumSettingsCharacters) {
        return std::unexpected(Error{L"Settings size", ERROR_INVALID_DATA});
    }
    code = RegSetValueExW(key.value, L"Settings", 0, REG_SZ,
                          reinterpret_cast<const BYTE *>(text.c_str()),
                          static_cast<DWORD>((text.size() + 1) * sizeof(wchar_t)));
    if (code != ERROR_SUCCESS) {
        return std::unexpected(Error{L"Save settings", static_cast<DWORD>(code)});
    }
    return {};
}
Result<Handle> acquire_instance() {
    HANDLE raw_token{};
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw_token)) {
        return std::unexpected(Error{L"Open user token", GetLastError()});
    }
    Handle token(raw_token);
    DWORD size{};
    GetTokenInformation(token.get(), TokenUser, nullptr, 0, &size);
    if (size == 0 || size > 65536) {
        return std::unexpected(Error{L"Size user token", ERROR_INVALID_DATA});
    }
    std::vector<std::byte> storage(size);
    if (!GetTokenInformation(token.get(), TokenUser, storage.data(), size, &size)) {
        return std::unexpected(Error{L"Read user token", GetLastError()});
    }
    auto *user = reinterpret_cast<TOKEN_USER *>(storage.data());
    LPWSTR sid{};
    if (!ConvertSidToStringSidW(user->User.Sid, &sid)) {
        return std::unexpected(Error{L"User SID", GetLastError()});
    }
    const LocalAllocation sid_owner(sid);
    const std::wstring sid_text(sid);
    const std::wstring name = L"Local\\Loadbar.Instance." + sid_text;
    const auto descriptor_text = L"D:P(A;;GA;;;" + sid_text + L")";
    PSECURITY_DESCRIPTOR descriptor{};
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            descriptor_text.c_str(), SDDL_REVISION_1, &descriptor, nullptr)) {
        return std::unexpected(Error{L"Instance security", GetLastError()});
    }
    SECURITY_ATTRIBUTES attributes{sizeof(attributes), descriptor, FALSE};
    const LocalAllocation descriptor_owner(descriptor);
    Handle mutex(CreateMutexW(&attributes, FALSE, name.c_str()));
    const DWORD code = GetLastError();
    if (!mutex || code == ERROR_ALREADY_EXISTS) {
        return std::unexpected(Error{L"Loadbar instance", code});
    }
    return mutex;
}
bool WindowsShell::add() {
    APPBARDATA data{};
    data.cbSize = sizeof(data);
    data.hWnd = window;
    data.uCallbackMessage = callback;
    return send(ABM_NEW, &data) != 0;
}
void WindowsShell::remove() noexcept {
    APPBARDATA data{};
    data.cbSize = sizeof(data);
    data.hWnd = window;
    send(ABM_REMOVE, &data);
}
Rect WindowsShell::position(DWORD message, Rect rectangle, Edge edge) const {
    APPBARDATA data{};
    data.cbSize = sizeof(data);
    data.hWnd = window;
    data.uEdge = shell_edge(edge);
    data.rc = {rectangle.left, rectangle.top, rectangle.right, rectangle.bottom};
    send(message, &data);
    return {data.rc.left, data.rc.top, data.rc.right, data.rc.bottom};
}
Rect WindowsShell::query(Rect rectangle, Edge edge) {
    return position(ABM_QUERYPOS, rectangle, edge);
}
Rect WindowsShell::set(Rect rectangle, Edge edge) {
    return position(ABM_SETPOS, rectangle, edge);
}
void WindowsShell::notify(DWORD message) const {
    APPBARDATA data{};
    data.cbSize = sizeof(data);
    data.hWnd = window;
    send(message, &data);
}
} // namespace loadbar
