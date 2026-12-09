#include "app/application.hpp"
#include "model/placement.hpp"
#include "ui/control_ids.hpp"

#include <commctrl.h>
#include <dbt.h>
#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <format>
#include <ranges>
#include <stdexcept>

namespace loadbar {
namespace {
constexpr UINT kAppbarMessage = WM_APP + 1;
constexpr UINT kTrayMessage = WM_APP + 2;
constexpr UINT kLayoutMessage = WM_APP + 3;
constexpr UINT kSampleMessage = WM_APP + 4;
constexpr UINT kPreferencesMessage = WM_APP + 5;
constexpr UINT kDesktopRecoveryMessage = WM_APP + 6;
constexpr UINT_PTR kFreshnessTimer = 1;
constexpr UINT_PTR kPlacementTimer = 2;
constexpr UINT_PTR kTrayTimer = 3;
constexpr UINT_PTR kSessionTimer = 4;
constexpr UINT_PTR kRenderTimer = 5;
constexpr std::array kRenderRetryDelays{std::chrono::milliseconds(250),
                                        std::chrono::milliseconds(1000),
                                        std::chrono::milliseconds(2000)};
constexpr UINT kTrayIconId = 1;
constexpr int kExit = 100;
constexpr UINT kLicenses = 103;
constexpr UINT kSettings = 101;
constexpr int kRetry = 102;
constexpr UINT kEdgeBase = 200;
constexpr UINT kMonitorAutomatic = 299;
constexpr UINT kMonitorBase = 300;
constexpr wchar_t kWindowClass[] = L"Loadbar.Bar";
constexpr wchar_t kSettingsClass[] = L"Loadbar.Settings";
constexpr wchar_t kContentClass[] = L"Loadbar.SettingsContent";

bool same_desktop_monitor(const Monitor &previous, const Monitor &next) noexcept {
    if (!previous.identity.stable_id.empty() && !next.identity.stable_id.empty()) {
        return previous.identity.stable_id == next.identity.stable_id;
    }
    if (!previous.identity.path.empty() && !next.identity.path.empty()) {
        return same_device_path(previous.identity.path, next.identity.path);
    }
    return previous.bounds == next.bounds;
}

struct FlagReset {
    bool &flag;
    ~FlagReset() {
        flag = false;
    }
};
} // namespace
Application::Application(HINSTANCE instance)
    : instance_(instance), settings_(load_settings()), appbar_(shell_) {}
Application::~Application() {
    shutdown();
}
int Application::run() {
    auto ownership = acquire_instance();
    if (!ownership) {
        const auto text = ownership.error().code == ERROR_ALREADY_EXISTS
                              ? L"Loadbar is already running in this user session. Use its "
                                L"notification-area icon to open Settings or Exit."
                              : L"Loadbar could not establish single-instance ownership.";
        MessageBoxW(nullptr, text, L"Loadbar", MB_OK | MB_ICONINFORMATION);
        return ownership.error().code == ERROR_ALREADY_EXISTS ? 0 : 1;
    }
    instance_lock_ = std::move(*ownership);
    for (const auto *name : {kWindowClass, kSettingsClass, kContentClass}) {
        WNDCLASSEXW cls{};
        cls.cbSize = sizeof(cls);
        cls.hInstance = instance_;
        cls.lpfnWndProc = window_proc;
        cls.lpszClassName = name;
        cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        cls.hIcon = LoadIconW(instance_, MAKEINTRESOURCEW(1));
        if (!RegisterClassExW(&cls)) {
            throw std::runtime_error("Register Loadbar window class failed");
        }
    }
    taskbar_created_ = RegisterWindowMessageW(L"TaskbarCreated");
    if (!taskbar_created_) {
        throw std::runtime_error("Register TaskbarCreated failed");
    }
    window_ = CreateWindowExW(WS_EX_TOOLWINDOW, kWindowClass, L"Loadbar", WS_POPUP, 0, 0, 1, 1,
                              nullptr, nullptr, instance_, this);
    if (!window_) {
        throw std::runtime_error("Create Loadbar window failed");
    }
    shell_.window = window_;
    shell_.callback = kAppbarMessage;
    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES};
    if (!InitCommonControlsEx(&controls)) {
        throw std::runtime_error("Initialize common controls failed");
    }
    text_preferences_ = std::make_unique<TextPreferences>(window_, kPreferencesMessage);
    text_scale_ = text_preferences_->scale();
    create_tooltip();
    watch_session();
    monitor_notifications_ = watch_monitors(window_);
    start_desktop();
    worker_ = std::make_unique<SamplingWorker>(window_, kSampleMessage, delivery_, session_peaks_,
                                               continuity_, known_devices_, known_processors_,
                                               temperature_cadence_, settings_,
                                               expected_generation_, worker_id_, paused_);
    schedule_refresh();
    MSG event{};
    for (;;) {
        const HANDLE finished = worker_ ? worker_->completion_handle() : nullptr;
        const DWORD count = finished ? 1 : 0;
        const auto ready = MsgWaitForMultipleObjectsEx(count, finished ? &finished : nullptr,
                                                       INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        if (ready == WAIT_FAILED) {
            shutdown();
            return 1;
        }
        if (finished && ready == WAIT_OBJECT_0) {
            worker_.reset();
            if (!recovery_.sampling || recovery_.restarting) {
                sampling_failed(delivery_.take());
            }
            continue;
        }
        // Drain a bounded batch before checking worker completion again. Mouse input can
        // arrive much faster than telemetry, and a busy queue must not starve terminal wakeup.
        for (unsigned index = 0; index < 32 && PeekMessageW(&event, nullptr, 0, 0, PM_REMOVE);
             ++index) {
            if (event.message == WM_QUIT) {
                shutdown();
                return static_cast<int>(event.wParam);
            }
            if (!settings_window_ || !IsWindowVisible(settings_window_) ||
                !IsDialogMessageW(settings_window_, &event)) {
                TranslateMessage(&event);
                DispatchMessageW(&event);
            }
        }
    }
}
void Application::create_tooltip() {
    tooltip_ =
        CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr,
                        WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, CW_USEDEFAULT, CW_USEDEFAULT,
                        CW_USEDEFAULT, CW_USEDEFAULT, window_, nullptr, instance_, nullptr);
    if (tooltip_) {
        TOOLINFOW tool{};
        tool.cbSize = sizeof(tool);
        tool.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
        tool.hwnd = window_;
        tool.uId = reinterpret_cast<UINT_PTR>(window_);
        tool.lpszText = LPSTR_TEXTCALLBACKW;
        SendMessageW(tooltip_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&tool));
        SendMessageW(tooltip_, TTM_SETMAXTIPWIDTH, 0, 600);
        SendMessageW(tooltip_, TTM_ACTIVATE, FALSE, 0);
        SendMessageW(tooltip_, TTM_SETDELAYTIME, TTDT_INITIAL, 800);
        SendMessageW(tooltip_, TTM_SETDELAYTIME, TTDT_RESHOW, 800);
    }
}
Result<bool> Application::session_locked() {
    LPWSTR buffer{};
    DWORD size{};
    if (!WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, WTS_CURRENT_SESSION,
                                     WTSSessionInfoEx, &buffer, &size)) {
        return std::unexpected(Error{L"Read Windows session state", GetLastError()});
    }
    const std::unique_ptr<void, decltype(&WTSFreeMemory)> owned(buffer, &WTSFreeMemory);
    if (size < sizeof(WTSINFOEXW) || !owned) {
        return std::unexpected(Error{L"Read Windows session state", ERROR_INVALID_DATA});
    }
    const auto &info = *static_cast<const WTSINFOEXW *>(owned.get());
    if (info.Level != 1) {
        return std::unexpected(Error{L"Read Windows session state", ERROR_INVALID_DATA});
    }
    switch (info.Data.WTSInfoExLevel1.SessionFlags) {
    case WTS_SESSIONSTATE_LOCK:
        return true;
    case WTS_SESSIONSTATE_UNLOCK:
        return false;
    default:
        return std::unexpected(Error{L"Read Windows session state", ERROR_NOT_READY});
    }
}
void Application::watch_session() {
    if (session_state_known_ || session_retry_.deadline) {
        return;
    }
    if (!session_registered_) {
        session_registered_ = register_session_(window_, NOTIFY_FOR_THIS_SESSION) != FALSE;
        if (!session_registered_) {
            session_error_ = GetLastError();
        }
    }
    if (session_registered_) {
        if (const auto locked = read_session_locked_()) {
            session_state_known_ = true;
            reset_retry(session_retry_, kSessionTimer);
            if (std::exchange(recovery_.session, false)) {
                tooltip_cache_ = {};
                update_settings_status();
            }
            apply_activity({.locked = *locked, .suspended = activity_.suspended});
            if (!*locked) {
                request_display_refresh();
            }
            return;
        } else {
            session_error_ = locked.error().code;
        }
    }
    if (!arm_retry(session_retry_, kSessionTimer)) {
        recovery_.session = true;
        tooltip_cache_ = {};
        update_settings_status();
    }
}
void Application::apply_activity(ActivityState activity) {
    activity_ = activity;
    if (const auto paused = activity_.paused(); paused != paused_) {
        paused_ = paused;
        if (paused_) {
            reset_retry(render_retry_, kRenderTimer);
        } else {
            restart_rendering();
        }
        reconfigure_worker();
        if (worker_) {
            set_snapshot_status(snapshot_, Status::warming_up, L"Priming after session change");
            ++observation_revision_;
        }
        update_tooltip();
        schedule_refresh();
    }
}
LRESULT CALLBACK Application::window_proc(HWND window, UINT message, WPARAM wparam,
                                          LPARAM lparam) noexcept {
    auto *app = message_pointer<Application *>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        app = static_cast<Application *>(message_pointer<CREATESTRUCTW *>(lparam)->lpCreateParams);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
        const auto *creation = message_pointer<CREATESTRUCTW *>(lparam);
        if (wcscmp(creation->lpszClass, kSettingsClass) == 0) {
            app->settings_window_ = window;
        } else if (wcscmp(creation->lpszClass, kContentClass) == 0) {
            app->settings_content_ = window;
        } else {
            app->window_ = window;
        }
    }
    if (!app) {
        return DefWindowProcW(window, message, wparam, lparam);
    }
    try {
        return app->message(window, message, wparam, lparam);
    } catch (...) {
        app->shutdown();
        MessageBoxW(
            nullptr,
            L"Loadbar encountered an unexpected failure and released its desktop reservation.",
            L"Loadbar", MB_OK | MB_ICONERROR);
        PostQuitMessage(1);
        return 0;
    }
}
void Application::start_desktop() {
    desktop_started_ = true;
    if (!settings_.monitor.empty()) {
        startup_monitor_deadline_ = desktop_now_() + kMonitorStartupGrace;
    }
    refresh_desktop();
}

bool Application::arm_retry(DesktopRetry &retry, UINT_PTR timer,
                            std::optional<Clock::time_point> grace,
                            std::span<const std::chrono::milliseconds> delays) {
    if (retry.deadline) {
        return true;
    }
    const auto now = desktop_now_();
    const auto deadline = retry.next(now, grace, delays);
    if (!deadline) {
        return false;
    }
    const auto delay = std::chrono::ceil<std::chrono::milliseconds>(*deadline - now).count();
    const auto milliseconds =
        static_cast<UINT>(std::clamp<std::int64_t>(delay, USER_TIMER_MINIMUM, USER_TIMER_MAXIMUM));
    if (!SetTimer(window_, timer, milliseconds, nullptr)) {
        return false;
    }
    retry.deadline = deadline;
    return true;
}
void Application::clear_render_recovery() {
    reset_retry(render_retry_, kRenderTimer);
    if (std::exchange(recovery_.rendering, false)) {
        rendering_error_.clear();
        tooltip_cache_ = {};
        update_settings_status();
    }
}
void Application::restart_rendering() {
    if (render_retry_.deadline || recovery_.rendering) {
        renderer_.discard();
    }
    clear_render_recovery();
    if (render_allowed()) {
        invalidate_bar_(window_, nullptr, FALSE);
    }
}
bool Application::render_allowed() const noexcept {
    return window_ && !paused_ && !bar_minimized_ && !render_retry_.deadline &&
           !recovery_.rendering && bar_visible_(window_);
}
HRESULT Application::paint_bar(Application &app, HWND window) {
    return app.renderer_.paint(window, app.snapshot_, app.settings_, app.effective_edge_,
                               app.fallback_, app.text_scale_, app.hovered_);
}

void Application::reset_retry(DesktopRetry &retry, UINT_PTR timer) noexcept {
    if (retry.deadline) {
        KillTimer(window_, timer);
    }
    retry = {};
}

void Application::reset_placement_retry() noexcept {
    reset_retry(placement_retry_, kPlacementTimer);
}

void Application::request_display_refresh() {
    if (desktop_started_) {
        display_refresh_pending_ = true;
        if (!post_layout_refresh()) {
            display_refresh_pending_ = false;
        }
    }
}
bool Application::post_layout_refresh() {
    if (!layout_message_pending_) {
        layout_message_pending_ = PostMessageW(window_, kLayoutMessage, 0, 0) != FALSE;
    }
    return layout_message_pending_;
}

void Application::refresh_desktop() {
    place_bar(Placement::refresh);
    if (!tray_added_ && !tray_retry_.deadline) {
        add_tray();
    }
    queue_desktop_recovery();
}

void Application::place_bar(Placement reason) {
    if (closing_ || placing_ || (reason == Placement::layout && display_refresh_pending_)) {
        return;
    }
    placing_ = true;
    const FlagReset transition{placing_};
    const auto previous_fallback = fallback_;
    const auto previous_recovery = recovery_.desktop;
    const auto previous_edge = effective_edge_;
    const bool applying = reason == Placement::apply || reason == Placement::apply_monitor;
    if (reason == Placement::refresh) {
        update_monitors(read_monitors_());
    }
    auto selected = select_monitor(monitors_, settings_.monitor);
    std::optional<MonitorSelection> preferred_alternative;
    if (((reason == Placement::layout && !previous_recovery) || reason == Placement::apply) &&
        previous_fallback && selected && !selected->fallback) {
        if (const auto primary = select_monitor(monitors_, {});
            primary && primary->index != selected->index) {
            // Until the preferred display accepts placement, keep geometry on the working
            // fallback. If that geometry fails, try the resolved preferred display.
            if (reason == Placement::apply && !placement_retry_.deadline) {
                reset_retry(placement_retry_, kPlacementTimer);
            }
            preferred_alternative = selected;
            selected = primary;
            selected->fallback = true;
        }
    }
    if (startup_monitor_deadline_) {
        const auto now = desktop_now_();
        if (!applying && now < *startup_monitor_deadline_) {
            if (reason == Placement::layout ||
                ((!selected || selected->fallback) &&
                 arm_retry(placement_retry_, kPlacementTimer, startup_monitor_deadline_))) {
                update_settings_status();
                return;
            }
        }
        startup_monitor_deadline_.reset();
        reset_retry(placement_retry_, kPlacementTimer);
    }
    fallback_ = selected && selected->fallback;

    // Keep an old percentage preference intact during fallback. Only a successful
    // placement on the intended monitor can translate it to permanent DIPs.
    std::optional<Settings> converted;
    const auto place = [&]() -> bool {
        if (!selected) {
            placement_error_ = L"No active desktop display is available.";
            return false;
        }
        const auto &monitor = monitors_[selected->index];
        if (active_monitor_ && !same_desktop_monitor(*active_monitor_, monitor)) {
            appbar_.remove();
            active_monitor_.reset();
        }
        if (settings_.legacy_percent) {
            converted = settings_;
            if (!migrate_thickness(*converted, monitor.bounds, monitor.dpi)) {
                placement_error_ = L"The display geometry or scale could not be resolved.";
                return false;
            }
        }
        const auto &placement = converted ? *converted : settings_;
        effective_edge_ = resolve_edge(placement.edge, monitor.bounds);
        const auto rectangle =
            place_readable_bar(appbar_, monitor, placement, snapshot_.processors, text_scale_,
                               disk_widget_count(snapshot_.disks, settings_));
        if (!rectangle) {
            placement_error_ = L"The AppBar could not reserve a readable desktop region.";
            return false;
        }
        RECT current{};
        GetWindowRect(window_, &current);
        if (current.left != rectangle->left || current.top != rectangle->top ||
            current.right != rectangle->right || current.bottom != rectangle->bottom ||
            !IsWindowVisible(window_)) {
            if (!move_bar_(window_, fullscreen_ ? HWND_BOTTOM : HWND_TOPMOST, rectangle->left,
                           rectangle->top, rectangle->right - rectangle->left,
                           rectangle->bottom - rectangle->top, SWP_NOACTIVATE | SWP_SHOWWINDOW)) {
                placement_error_ = error_text({L"Position AppBar", GetLastError()});
                return false;
            }
        }
        if (!active_monitor_ || *active_monitor_ != monitor) {
            active_monitor_ = monitor;
        }
        return true;
    };
    const auto release_placement = [&] {
        appbar_.remove();
        active_monitor_.reset();
        ShowWindow(window_, SW_HIDE);
    };
    bool placed = place();
    if (!placed && preferred_alternative) {
        selected = preferred_alternative;
        fallback_ = false;
        converted.reset();
        placed = place();
    }
    // Keep an already usable primary reservation if Windows can identify the preferred
    // display but the Shell cannot yet reserve its edge (for example during hotplug).
    if (!placed && reason == Placement::refresh && selected && !selected->fallback &&
        previous_fallback) {
        release_placement();
        if (const auto primary = select_monitor(monitors_, {});
            primary && primary->index != selected->index) {
            selected = primary;
            selected->fallback = true;
            fallback_ = true;
            converted.reset();
            placed = place();
        }
    }
    recovery_.desktop = !placed;
    if (placed) {
        placement_error_.clear();
        if (selected && !selected->fallback) {
            const auto previous_thickness = settings_.thickness;
            std::optional<MonitorIdentity> previous_monitor;
            if (converted) {
                settings_.thickness = converted->thickness;
                settings_.legacy_percent.reset();
            }
            reset_retry(placement_retry_, kPlacementTimer);
            const auto &identity = monitors_[selected->index].identity;
            if (!settings_.monitor.empty() && settings_.monitor.stable_id.empty() &&
                !identity.stable_id.empty() &&
                match_monitor(monitors_, identity) == selected->index) {
                previous_monitor = std::move(settings_.monitor);
                settings_.monitor = identity;
            }
            if (!applying && (converted || previous_monitor)) {
                settings_save_failed_ = !persist_settings_(settings_);
                tooltip_cache_ = {};
                rebase_placement_settings(previous_thickness,
                                          previous_monitor ? &*previous_monitor : nullptr);
            }
        }
    } else {
        // A failed attempt can change the candidate without replacing the last working
        // fallback. The next refresh should still try restoring that fallback if necessary.
        fallback_ = fallback_ || previous_fallback;
        release_placement();
    }
    const bool lost_placement = !placed && !previous_recovery;
    if (reason == Placement::layout && lost_placement && !placement_retry_.deadline) {
        // Losing a working reservation starts its own bounded recovery attempt.
        reset_retry(placement_retry_, kPlacementTimer);
    }
    if ((!placed || fallback_) && (reason != Placement::layout || lost_placement ||
                                   (!previous_recovery && !previous_fallback))) {
        arm_retry(placement_retry_, kPlacementTimer);
    }
    if (previous_edge != effective_edge_) {
        renderer_.invalidate_tooltip_layout();
        update_tooltip_activation();
    }
    if (previous_fallback != fallback_ || previous_recovery != recovery_.desktop ||
        previous_edge != effective_edge_) {
        tooltip_cache_ = {};
        if (render_allowed()) {
            InvalidateRect(window_, nullptr, FALSE);
        }
    }
    update_settings_status();
    queue_desktop_recovery();
}

bool Application::add_tray() {
    if (tray_added_) {
        return true;
    }
    NOTIFYICONDATAW data{};
    data.cbSize = sizeof(data);
    data.hWnd = window_;
    data.uID = kTrayIconId;
    // Version 4 suppresses the standard tooltip unless explicitly requested.
    data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    data.uCallbackMessage = kTrayMessage;
    data.hIcon = LoadIconW(instance_, MAKEINTRESOURCEW(1));
    wcscpy_s(data.szTip, L"Loadbar — Settings and Exit");
    tray_added_ = notify_icon_(NIM_ADD, &data) != FALSE;
    tray_version4_ = false;
    if (tray_added_) {
        data.uVersion = NOTIFYICON_VERSION_4;
        tray_version4_ = notify_icon_(NIM_SETVERSION, &data) != FALSE;
        reset_retry(tray_retry_, kTrayTimer);
    } else {
        arm_retry(tray_retry_, kTrayTimer);
    }
    if (recovery_.tray == tray_added_) {
        tooltip_cache_ = {};
    }
    recovery_.tray = !tray_added_;
    update_settings_status();
    return tray_added_;
}
void Application::remove_tray() noexcept {
    if (tray_added_) {
        NOTIFYICONDATAW data{};
        data.cbSize = sizeof(data);
        data.hWnd = window_;
        data.uID = kTrayIconId;
        notify_icon_(NIM_DELETE, &data);
        tray_added_ = false;
        tray_version4_ = false;
    }
}
void Application::update_tooltip_activation() {
    const bool active = settings_.show_tooltips && renderer_.tooltip_layout_current() && !paused_;
    if (!tooltip_ || active == tooltip_active_) {
        return;
    }
    tooltip_active_ = active;
    if (!active) {
        SendMessageW(tooltip_, TTM_POP, 0, 0);
        hide_tooltip();
    }
    SendMessageW(tooltip_, TTM_ACTIVATE, active, 0);
    tooltip_cache_ = {};
}
void Application::hide_tooltip() {
    if (std::exchange(tooltip_shown_, false)) {
        schedule_refresh();
    }
}
void Application::update_tooltip() {
    update_tooltip_activation();
    if (!tooltip_shown_ || !refresh_tooltip_text()) {
        return;
    }
    if (tooltip_text_buffer_.empty()) {
        SendMessageW(tooltip_, TTM_POP, 0, 0);
        hide_tooltip();
        return;
    }
    TOOLINFOW tool{};
    tool.cbSize = sizeof(tool);
    tool.hwnd = window_;
    tool.uId = reinterpret_cast<UINT_PTR>(window_);
    // Preserve the on-demand callback. TTM_UPDATE alone only redraws the current text.
    tool.lpszText = LPSTR_TEXTCALLBACKW;
    SendMessageW(tooltip_, TTM_UPDATETIPTEXTW, 0, reinterpret_cast<LPARAM>(&tool));
    SendMessageW(tooltip_, TTM_UPDATE, 0, 0);
}
bool Application::refresh_tooltip_text() {
    POINT point{};
    RECT client{};
    if (!tooltip_active_ || !bar_visible_(window_) || !read_tooltip_cursor_(&point) ||
        !ScreenToClient(window_, &point) || !GetClientRect(window_, &client) ||
        !PtInRect(&client, point)) {
        tooltip_cache_ = {};
        const bool changed = !tooltip_text_buffer_.empty();
        tooltip_text_buffer_.clear();
        return changed;
    }
    const float scale = static_cast<float>(GetDpiForWindow(window_)) / 96;
    const auto x = static_cast<float>(point.x) / scale;
    const auto y = static_cast<float>(point.y) / scale;
    const auto now = Clock::now();
    const TooltipKey key{renderer_.tooltip_target(x, y), renderer_.layout_revision(),
                         observation_revision_, fallback_};
    if (tooltip_cache_.fresh(key, now)) {
        return false;
    }
    auto text = renderer_.tooltip(x, y, snapshot_, settings_);
    if (fallback_) {
        text += L"\nPreferred monitor unavailable — using primary monitor";
    }
    if (auto notice = status_notice();
        !notice.empty() && (!fallback_ || recovery_.needed() || settings_save_failed_)) {
        text += L"\n" + notice;
    }
    auto expiry = next_retention_deadline(snapshot_, now, settings_.interval_ms, settings_);
    const auto stale = next_stale_deadline(snapshot_, settings_.interval_ms, settings_);
    if (stale && *stale > now && (!expiry || *stale < *expiry)) {
        expiry = stale;
    }
    tooltip_cache_.remember(key, expiry);
    if (text == tooltip_text_buffer_) {
        return false;
    }
    tooltip_text_buffer_ = std::move(text);
    return true;
}
void Application::schedule_refresh() {
    if (!window_ || closing_) {
        return;
    }
    std::optional<Clock::time_point> deadline;
    const bool visible_bar = !paused_ && !bar_minimized_ && bar_visible_(window_);
    const bool visible_readings =
        !paused_ && settings_window_ && readings_visible_(settings_window_) && !settings_minimized_;
    if (visible_bar || visible_readings) {
        deadline = next_stale_deadline(snapshot_, settings_.interval_ms, settings_);
    }
    // Age text needs ticks only while it can be read. Valid sampling needs no independent
    // periodic UI wakeups; each accepted sample moves the stale deadline forward.
    if ((visible_bar && tooltip_shown_) || visible_readings) {
        const auto age =
            next_retention_deadline(snapshot_, Clock::now(), settings_.interval_ms, settings_);
        if (age && (!deadline || *age < *deadline)) {
            deadline = age;
        }
    }
    if (deadline == refresh_deadline_) {
        return;
    }
    if (deadline) {
        const auto delay =
            std::chrono::ceil<std::chrono::milliseconds>(*deadline - Clock::now()).count();
        const auto milliseconds = static_cast<UINT>(
            std::clamp<std::int64_t>(delay, USER_TIMER_MINIMUM, USER_TIMER_MAXIMUM));
        if (!SetTimer(window_, kFreshnessTimer, milliseconds, nullptr)) {
            const auto error = GetLastError();
            throw std::runtime_error(
                std::format("Schedule metric freshness update failed: {}", error));
        }
    } else {
        KillTimer(window_, kFreshnessTimer);
    }
    refresh_deadline_ = deadline;
}
UINT Application::track_menu(HWND window, HMENU menu, POINT point) noexcept {
    SetForegroundWindow(window);
    const auto command =
        static_cast<UINT>(TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
                                         point.x, point.y, 0, window, nullptr));
    PostMessageW(window, WM_NULL, 0, 0);
    return command;
}

void Application::tray_menu(POINT point) {
    if (menu_open_) {
        return;
    }
    menu_open_ = true;
    const FlagReset tracking{menu_open_};
    const HMENU menu = CreatePopupMenu();
    if (!menu) {
        return;
    }
    struct MenuOwner {
        HMENU handle;
        ~MenuOwner() {
            DestroyMenu(handle);
        }
    } owner{menu};
    const auto notice = status_notice();
    if (!notice.empty()) {
        AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, notice.c_str());
    }
    AppendMenuW(menu, MF_STRING, kSettings, L"&Settings / metric details…");
    if (recovery_.needed()) {
        AppendMenuW(menu, MF_STRING | (recovery_.can_retry() ? 0 : MF_GRAYED), kRetry,
                    L"&Retry monitoring");
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    constexpr const wchar_t *edges[]{L"&Automatic edge", L"&Left", L"&Top", L"&Right", L"&Bottom"};
    for (const auto &[index, label] : std::views::enumerate(edges)) {
        AppendMenuW(menu,
                    MF_STRING | (std::to_underlying(settings_.edge) == index ? MF_CHECKED : 0),
                    kEdgeBase + static_cast<UINT>(index), label);
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (settings_.monitor.empty() ? MF_CHECKED : 0), kMonitorAutomatic,
                L"Automatic — primary monitor");
    const auto preferred = match_monitor(monitors_, settings_.monitor);
    std::vector<MonitorIdentity> choices;
    choices.reserve(monitors_.size());
    for (const auto &[index, monitor] : std::views::enumerate(monitors_)) {
        const auto row = static_cast<std::size_t>(index);
        const bool selectable = match_monitor(monitors_, monitor.identity) == row;
        if (!selectable) {
            AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, monitor.label.c_str());
            continue;
        }
        if (AppendMenuW(menu, MF_STRING | (preferred == row ? MF_CHECKED : 0),
                        kMonitorBase + choices.size(), monitor.label.c_str())) {
            choices.push_back(monitor.identity);
        }
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kExit, L"E&xit");
    AppendMenuW(menu, MF_STRING, kLicenses, L"&Licenses…");
    const auto command = track_menu_(window_, menu, point);
    if (!closing_) {
        menu_selection(command, choices);
        menu_open_ = false;
        queue_desktop_recovery();
    }
}

void Application::menu_selection(UINT command, std::span<const MonitorIdentity> monitor_choices) {
    if (command == kSettings) {
        show_settings();
    } else if (command == kExit) {
        shutdown();
    } else if (command == kLicenses) {
        show_licenses(window_);
    } else if (command == kRetry) {
        retry_monitoring();
    } else if (command >= kEdgeBase && command < kEdgeBase + 5) {
        auto desired = settings_;
        desired.edge = static_cast<Edge>(command - kEdgeBase);
        commit_settings(std::move(desired));
    } else if (command == kMonitorAutomatic ||
               (command >= kMonitorBase && command - kMonitorBase < monitor_choices.size())) {
        auto desired = settings_;
        desired.monitor = command == kMonitorAutomatic ? MonitorIdentity{}
                                                       : monitor_choices[command - kMonitorBase];
        if (desired.monitor != settings_.monitor) {
            commit_settings(std::move(desired));
        }
    }
}

void Application::retry_monitoring() {
    if (!recovery_.can_retry()) {
        return;
    }
    if (recovery_.sampling && !recovery_.restarting) {
        if (worker_) {
            worker_->stop();
            worker_.reset();
        }
        worker_ = std::make_unique<SamplingWorker>(
            window_, kSampleMessage, delivery_, session_peaks_, continuity_, known_devices_,
            known_processors_, temperature_cadence_, settings_, ++expected_generation_,
            ++worker_id_, paused_);
        recovery_.restarting = true;
    }
    if (recovery_.desktop) {
        reset_retry(placement_retry_, kPlacementTimer);
        place_bar(Placement::refresh);
    }
    if (recovery_.tray) {
        reset_retry(tray_retry_, kTrayTimer);
        add_tray();
    }
    if (recovery_.rendering) {
        restart_rendering();
    }
    if (recovery_.session) {
        reset_retry(session_retry_, kSessionTimer);
        watch_session();
    }
    update_settings_status();
    queue_desktop_recovery();
}

bool Application::desktop_recovery_needed() const noexcept {
    return !closing_ && desktop_started_ && recovery_.desktop && !tray_added_ &&
           !placement_retry_.deadline && !tray_retry_.deadline &&
           (!settings_window_ || !IsWindowVisible(settings_window_));
}

void Application::queue_desktop_recovery() {
    if (recovery_window_ && (!recovery_.desktop || tray_added_)) {
        SendMessageW(recovery_window_, TDM_CLICK_BUTTON, kRetry, 0);
    }
    if (desktop_recovery_needed() && !recovery_dialog_pending_ && !recovery_dialog_open_ &&
        !menu_open_) {
        recovery_dialog_pending_ = PostMessageW(window_, kDesktopRecoveryMessage, 0, 0) != FALSE;
    }
}

void Application::offer_desktop_recovery() {
    recovery_dialog_pending_ = false;
    if (!desktop_recovery_needed() || recovery_dialog_open_ || menu_open_) {
        return;
    }
    recovery_dialog_open_ = true;
    const FlagReset prompting{recovery_dialog_open_};
    constexpr TASKDIALOG_BUTTON buttons[]{{kRetry, L"Retry"}, {kExit, L"Exit"}};
    TASKDIALOGCONFIG dialog{};
    dialog.cbSize = sizeof(dialog);
    // Keep recovery on the taskbar when the bar owner and tray are both inaccessible.
    dialog.pszWindowTitle = L"Loadbar";
    dialog.pszMainInstruction = L"Loadbar could not start desktop monitoring";
    const auto detail = placement_error_;
    dialog.pszContent = detail.c_str();
    dialog.pszMainIcon = TD_WARNING_ICON;
    dialog.cButtons = static_cast<UINT>(std::size(buttons));
    dialog.pButtons = buttons;
    dialog.nDefaultButton = kRetry;
    dialog.lpCallbackData = reinterpret_cast<LONG_PTR>(this);
    dialog.pfCallback = [](HWND window, UINT message, WPARAM, LPARAM, LONG_PTR owner) noexcept {
        auto &app = *message_pointer<Application *>(owner);
        if (message == TDN_CREATED) {
            app.recovery_window_ = window;
        } else if (message == TDN_DESTROYED) {
            app.recovery_window_ = nullptr;
        }
        return S_OK;
    };
    int choice{};
    const auto result = recovery_dialog_(&dialog, &choice, nullptr, nullptr);
    if (closing_) {
        return;
    }
    if (FAILED(result)) {
        choice = show_message_(nullptr, L"The bar and notification-area icon are unavailable.",
                               L"Loadbar", MB_RETRYCANCEL | MB_ICONWARNING) == IDRETRY
                     ? kRetry
                     : kExit;
    }
    if (choice == kRetry) {
        if (desktop_recovery_needed()) {
            retry_monitoring();
        }
        recovery_dialog_open_ = false;
        queue_desktop_recovery();
    } else {
        shutdown();
    }
}
void Application::shutdown() noexcept {
    if (closing_) {
        return;
    }
    closing_ = true;
    if (recovery_window_) {
        SendMessageW(recovery_window_, TDM_CLICK_BUTTON, kExit, 0);
    }
    delivery_.close();
    appbar_.remove();
    remove_tray();
    if (window_) {
        KillTimer(window_, kFreshnessTimer);
        reset_retry(placement_retry_, kPlacementTimer);
        reset_retry(tray_retry_, kTrayTimer);
        reset_retry(session_retry_, kSessionTimer);
        reset_retry(render_retry_, kRenderTimer);
    }
    if (worker_) {
        worker_->stop();
        worker_.reset();
    }
    text_preferences_.reset();
    renderer_.discard();
    monitor_notifications_.reset();
    if (tooltip_) {
        DestroyWindow(tooltip_);
        tooltip_ = nullptr;
    }
    if (window_ && session_registered_) {
        unregister_session_(window_);
        session_registered_ = false;
    }
    if (settings_window_) {
        DestroyWindow(settings_window_);
        settings_window_ = nullptr;
        settings_content_ = nullptr;
    }
    if (settings_font_) {
        DeleteObject(settings_font_);
        settings_font_ = nullptr;
    }
    if (window_) {
        DestroyWindow(window_);
        window_ = nullptr;
    }
    PostQuitMessage(0);
}
void Application::sampling_failed(std::optional<Delivery> update) {
    recovery_.sampling = true;
    recovery_.restarting = false;
    if (update && accept_delivery(*update, worker_id_, expected_generation_)) {
        renderer_.invalidate_tooltip_layout();
        update_tooltip_activation();
        snapshot_ = std::move(update->snapshot);
        detail_structure_changed_ = true;
        if (update->catalog) {
            catalog_ = std::move(update->catalog);
            catalog_observed_ = true;
            if (settings_window_) {
                populate_devices(false);
            }
        }
        place_bar();
    }
    set_snapshot_status(snapshot_, Status::error, L"Sampling worker stopped");
    ++observation_revision_;
    update_settings_status();
    update_details();
    if (render_allowed()) {
        InvalidateRect(window_, nullptr, FALSE);
    }
    update_tooltip();
    schedule_refresh();
}
LRESULT Application::message(HWND window, UINT message_id, WPARAM wparam, LPARAM lparam) {
    if (message_id == WM_NCDESTROY) {
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
    }
    if (closing_) {
        return DefWindowProcW(window, message_id, wparam, lparam);
    }
    if (window == settings_content_ || window == settings_window_) {
        if (message_id == WM_CTLCOLORSTATIC || message_id == WM_CTLCOLORBTN) {
            const int id = GetDlgCtrlID(message_pointer<HWND>(lparam));
            if ((id >= kFirstLabel && id <= kFirstLabel + 7) || id == kFooterStatus ||
                id == kDrivesLabel || id == kCpuSquares || id == kHoverInfo ||
                id == kTaskManagerClick || id == kTooltips || id == kTemperatures ||
                id == kAlwaysReadout) {
                const auto dc = message_pointer<HDC>(wparam);
                const auto color = IsWindowEnabled(message_pointer<HWND>(lparam)) ? COLOR_WINDOWTEXT
                                                                                  : COLOR_GRAYTEXT;
                if (SetTextColor(dc, GetSysColor(color)) != CLR_INVALID &&
                    SetBkColor(dc, GetSysColor(COLOR_WINDOW)) != CLR_INVALID &&
                    SetBkMode(dc, TRANSPARENT) != 0) {
                    return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_WINDOW));
                }
            }
        }
        if (message_id == WM_SYSCOLORCHANGE || message_id == WM_THEMECHANGED) {
            RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
        }
    }
    if (window == settings_content_) {
        if (message_id == WM_COMMAND || message_id == WM_NOTIFY || message_id == WM_VSCROLL ||
            message_id == WM_MOUSEWHEEL) {
            return SendMessageW(settings_window_, message_id, wparam, lparam);
        }
        if (message_id == WM_ERASEBKGND) {
            RECT bounds{};
            GetClientRect(window, &bounds);
            FillRect(message_pointer<HDC>(wparam), &bounds, GetSysColorBrush(COLOR_WINDOW));
            return 1;
        }
        return DefWindowProcW(window, message_id, wparam, lparam);
    }
    if (window == settings_window_ && message_id == WM_COMMAND) {
        const UINT command = LOWORD(wparam);
        const UINT notification = HIWORD(wparam);
        if (notification == EN_SETFOCUS || notification == CBN_SETFOCUS ||
            notification == BN_SETFOCUS) {
            ensure_visible(message_pointer<HWND>(lparam));
        }
        if (command >= kFirstField && command < kFirstField + 7 &&
            (notification == EN_CHANGE || notification == CBN_SELCHANGE)) {
            update_settings_actions();
            return 0;
        }
        if (!command_activates(notification, lparam != 0)) {
            return 0;
        }
        if (lparam != 0 && command >= kCpuSquares && command <= kAlwaysReadout) {
            update_settings_actions();
            return 0;
        }
        if (command == kApplySettings || command == IDOK) {
            if (settings_dirty_) {
                apply_settings();
            }
            return 0;
        }
        if (command == kCloseSettings) {
            cancel_settings();
            ShowWindow(settings_window_, SW_HIDE);
            schedule_refresh();
            queue_desktop_recovery();
            return 0;
        }
        if (command == IDCANCEL) {
            SendMessageW(settings_window_, WM_CLOSE, 0, 0);
            return 0;
        }
        if (command == kCancelSettings) {
            if (settings_dirty_) {
                cancel_settings();
            }
            return 0;
        }
        if (command == kExit) {
            shutdown();
            return 0;
        }
        if (command == kRetry) {
            retry_monitoring();
            return 0;
        }
    }
    if (message_id == WM_CLOSE) {
        if (window == settings_window_) {
            cancel_settings();
            ShowWindow(window, SW_HIDE);
            schedule_refresh();
            queue_desktop_recovery();
        } else {
            shutdown();
        }
        return 0;
    }
    if (window == settings_window_) {
        if (message_id == DM_GETDEFID) {
            return settings_dirty_ ? MAKELRESULT(kApplySettings, DC_HASDEFID) : 0;
        }
        if (message_id == WM_GETMINMAXINFO) {
            const auto dpi = GetDpiForWindow(window);
            const auto scale = static_cast<float>(dpi) / 96 * text_scale_;
            RECT minimum{0, 0, static_cast<LONG>(320 * scale), static_cast<LONG>(240 * scale)};
            if (!AdjustWindowRectExForDpi(&minimum, WS_OVERLAPPEDWINDOW, FALSE, WS_EX_CONTROLPARENT,
                                          dpi)) {
                return DefWindowProcW(window, message_id, wparam, lparam);
            }
            MONITORINFO monitor{};
            monitor.cbSize = sizeof(monitor);
            if (GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor)) {
                auto &info = *message_pointer<MINMAXINFO *>(lparam);
                info.ptMinTrackSize = {std::min(minimum.right - minimum.left,
                                                monitor.rcWork.right - monitor.rcWork.left),
                                       std::min(minimum.bottom - minimum.top,
                                                monitor.rcWork.bottom - monitor.rcWork.top)};
            }
            return 0;
        }
        if (message_id == WM_DPICHANGED) {
            const auto &suggested = *message_pointer<RECT *>(lparam);
            MONITORINFO info{};
            info.cbSize = sizeof(info);
            if (!GetMonitorInfoW(MonitorFromRect(&suggested, MONITOR_DEFAULTTONEAREST), &info)) {
                throw std::runtime_error(
                    std::format("Settings DPI monitor failed: {}", GetLastError()));
            }
            const auto bounds = fit_window(
                {suggested.left, suggested.top, suggested.right, suggested.bottom},
                {info.rcWork.left, info.rcWork.top, info.rcWork.right, info.rcWork.bottom});
            if (!bounds) {
                throw std::runtime_error("Invalid Settings DPI bounds");
            }
            if (!SetWindowPos(window, nullptr, bounds->left, bounds->top,
                              bounds->right - bounds->left, bounds->bottom - bounds->top,
                              SWP_NOZORDER | SWP_NOACTIVATE)) {
                throw std::runtime_error(
                    std::format("Settings DPI position failed: {}", GetLastError()));
            }
            layout_settings();
            return 0;
        }
        if (message_id == WM_SIZE) {
            const bool restoring = settings_minimized_ && wparam != SIZE_MINIMIZED;
            settings_minimized_ = wparam == SIZE_MINIMIZED;
            if (!settings_minimized_) {
                layout_settings();
                // Resize changes geometry only. Show/sample/freshness events update text;
                // restore catches observations skipped while the window was minimized.
                if (restoring) {
                    update_details();
                }
            }
            if (settings_minimized_ || restoring) {
                schedule_refresh();
            }
            return 0;
        }
        if (message_id == WM_ERASEBKGND) {
            RECT bounds{};
            GetClientRect(window, &bounds);
            FillRect(message_pointer<HDC>(wparam), &bounds, GetSysColorBrush(COLOR_WINDOW));
            return 1;
        }
        if (message_id == WM_VSCROLL || message_id == WM_MOUSEWHEEL) {
            SCROLLINFO info{sizeof(info), SIF_ALL};
            if (!GetScrollInfo(settings_content_, SB_VERT, &info)) {
                return 0;
            }
            const auto previous = scroll_;
            if (message_id == WM_MOUSEWHEEL) {
                wheel_delta_ += GET_WHEEL_DELTA_WPARAM(wparam);
                const auto detents = wheel_delta_ / WHEEL_DELTA;
                wheel_delta_ %= WHEEL_DELTA;
                if (detents == 0) {
                    return 0;
                }
                UINT lines = 3;
                SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
                const auto page = static_cast<std::int64_t>(info.nPage);
                constexpr auto kPixelsPerLine = 20;
                const auto step = std::min(page, static_cast<std::int64_t>(lines) * kPixelsPerLine);
                const auto maximum =
                    std::max<std::int64_t>(info.nMin, static_cast<std::int64_t>(info.nMax) -
                                                          std::max<std::int64_t>(0, page - 1));
                scroll_ = static_cast<int>(std::clamp(
                    previous - detents * step, static_cast<std::int64_t>(info.nMin), maximum));
            } else {
                switch (LOWORD(wparam)) {
                case SB_LINEUP:
                    scroll_ -= 30;
                    break;
                case SB_LINEDOWN:
                    scroll_ += 30;
                    break;
                case SB_PAGEUP:
                    scroll_ -= static_cast<int>(info.nPage);
                    break;
                case SB_PAGEDOWN:
                    scroll_ += static_cast<int>(info.nPage);
                    break;
                case SB_TOP:
                    scroll_ = info.nMin;
                    break;
                case SB_BOTTOM:
                    scroll_ = info.nMax;
                    break;
                case SB_THUMBPOSITION:
                case SB_THUMBTRACK:
                    scroll_ = info.nTrackPos;
                    break;
                default:
                    break;
                }
            }
            if (scroll_ != previous) {
                layout_settings();
            }
            return 0;
        }
        if (message_id == WM_NOTIFY && message_pointer<NMHDR *>(lparam)->idFrom == kDrivesControl &&
            message_pointer<NMHDR *>(lparam)->code == LVN_ITEMCHANGED) {
            const auto *change = message_pointer<NMLISTVIEW *>(lparam);
            if ((change->uChanged & LVIF_STATE) != 0 &&
                ((change->uOldState ^ change->uNewState) & LVIS_STATEIMAGEMASK) != 0) {
                drive_check_changed(change->iItem);
            }
        }
        if (message_id == WM_NOTIFY && message_pointer<NMHDR *>(lparam)->code == NM_SETFOCUS) {
            ensure_visible(message_pointer<NMHDR *>(lparam)->hwndFrom);
        }
        return DefWindowProcW(window, message_id, wparam, lparam);
    }
    if (taskbar_created_ && message_id == taskbar_created_) {
        shell_recovery_pending_ = true;
        request_display_refresh();
        return 0;
    }
    switch (message_id) {
    case WM_NOTIFY:
        if (const auto *notice = message_pointer<const NMHDR *>(lparam);
            tooltip_ && notice && notice->hwndFrom == tooltip_ &&
            notice->idFrom == reinterpret_cast<UINT_PTR>(window_)) {
            switch (notice->code) {
            case static_cast<UINT>(TTN_GETDISPINFOW): {
                static_cast<void>(refresh_tooltip_text());
                auto *information = message_pointer<NMTTDISPINFOW *>(lparam);
                information->lpszText = tooltip_text_buffer_.data();
                information->hinst = nullptr;
                return 0;
            }
            case static_cast<UINT>(TTN_SHOW):
                if (tooltip_active_ && !std::exchange(tooltip_shown_, true)) {
                    schedule_refresh();
                }
                return 0;
            case static_cast<UINT>(TTN_POP):
                hide_tooltip();
                return 0;
            default:
                break;
            }
        }
        break;
    case WM_QUERYENDSESSION:
        return TRUE;
    case WM_ENDSESSION:
        if (wparam) {
            shutdown();
        }
        return 0;
    case kSampleMessage:
        if (wparam != 0) {
            if (static_cast<std::uint64_t>(wparam) == worker_id_ &&
                (!recovery_.sampling || recovery_.restarting)) {
                sampling_failed(delivery_.take());
            }
            return 0;
        }
        if (auto update = delivery_.take();
            update && accept_delivery(*update, worker_id_, expected_generation_)) {
            if (recovery_.sampling) {
                recovery_.sampling = false;
                recovery_.restarting = false;
                update_settings_status();
            }
            const bool changed_topology =
                disk_widget_count(snapshot_.disks, settings_) !=
                    disk_widget_count(update->snapshot.disks, settings_) ||
                !std::ranges::equal(snapshot_.processors, update->snapshot.processors,
                                    [](const Processor &a, const Processor &b) {
                                        return a.id == b.id && a.core == b.core &&
                                               a.mapped == b.mapped &&
                                               a.efficiency_class == b.efficiency_class;
                                    });
            detail_structure_changed_ =
                detail_structure_changed_ || changed_topology ||
                snapshot_.gpu_memory_label != update->snapshot.gpu_memory_label ||
                !std::ranges::equal(snapshot_.disks, update->snapshot.disks,
                                    [](const DiskReading &a, const DiskReading &b) {
                                        return a.id == b.id && a.label == b.label;
                                    });
            if (render_allowed()) {
                renderer_.invalidate_changes(window_, snapshot_, update->snapshot, settings_,
                                             hovered_);
            } else {
                renderer_.invalidate_tooltip_layout();
            }
            update_tooltip_activation();
            snapshot_ = std::move(update->snapshot);
            ++observation_revision_;
            if (update->catalog && update->catalog != catalog_) {
                detail_structure_changed_ = true;
                catalog_ = std::move(update->catalog);
                catalog_observed_ = true;
                if (settings_window_) {
                    populate_devices(false);
                }
                update_settings_status();
            }
            if (changed_topology) {
                place_bar();
            }
            update_details();
            update_tooltip();
            schedule_refresh();
        }
        return 0;
    case kPreferencesMessage: {
        preferences_pending_ = false;
        const auto scale = text_preferences_ ? text_preferences_->scale() : 1;
        const bool scale_changed = scale != text_scale_;
        if (scale_changed) {
            renderer_.invalidate_tooltip_layout();
            update_tooltip_activation();
            text_scale_ = scale;
            place_bar();
            layout_settings();
        }
        if (renderer_.refresh_system_theme() || scale_changed) {
            restart_rendering();
        }
        return 0;
    }
    case WM_TIMER:
        if (wparam == kPlacementTimer) {
            if (placement_retry_.due(desktop_now_())) {
                KillTimer(window_, kPlacementTimer);
                placement_retry_.deadline.reset();
                place_bar(Placement::refresh);
            }
        } else if (wparam == kTrayTimer) {
            if (tray_retry_.due(desktop_now_())) {
                KillTimer(window_, kTrayTimer);
                tray_retry_.deadline.reset();
                add_tray();
                queue_desktop_recovery();
            }
        } else if (wparam == kSessionTimer) {
            if (session_retry_.due(desktop_now_())) {
                KillTimer(window_, kSessionTimer);
                session_retry_.deadline.reset();
                watch_session();
            }
        } else if (wparam == kRenderTimer) {
            if (render_retry_.due(desktop_now_())) {
                KillTimer(window_, kRenderTimer);
                render_retry_.deadline.reset();
                if (render_allowed()) {
                    invalidate_bar_(window_, nullptr, FALSE);
                }
            }
        } else if (wparam == kFreshnessTimer) {
            if (!refresh_deadline_) {
                return 0;
            }
            KillTimer(window_, kFreshnessTimer);
            refresh_deadline_.reset();
            if (expire_snapshot(snapshot_, Clock::now(), settings_.interval_ms, settings_)) {
                ++observation_revision_;
                if (render_allowed()) {
                    InvalidateRect(window_, nullptr, FALSE);
                }
            }
            update_details();
            update_tooltip();
            schedule_refresh();
        }
        return 0;
    case WM_POWERBROADCAST:
        if (wparam == PBT_APMSUSPEND) {
            apply_activity({.locked = activity_.locked, .suspended = true});
        } else if (wparam == PBT_APMRESUMEAUTOMATIC || wparam == PBT_APMRESUMESUSPEND) {
            if (!session_state_known_ && !session_retry_.deadline) {
                reset_retry(session_retry_, kSessionTimer);
                watch_session();
            }
            apply_activity({.locked = activity_.locked});
            if (!placement_retry_.deadline) {
                reset_placement_retry();
            }
            request_display_refresh();
        }
        return TRUE;
    case WM_WTSSESSION_CHANGE:
        if (session_registered_ && (wparam == WTS_SESSION_LOCK || wparam == WTS_SESSION_UNLOCK)) {
            session_state_known_ = true;
            reset_retry(session_retry_, kSessionTimer);
            if (std::exchange(recovery_.session, false)) {
                tooltip_cache_ = {};
                update_settings_status();
            }
            apply_activity(
                {.locked = wparam == WTS_SESSION_LOCK, .suspended = activity_.suspended});
            if (wparam == WTS_SESSION_UNLOCK) {
                if (!placement_retry_.deadline) {
                    reset_placement_retry();
                }
                request_display_refresh();
            }
        }
        return 0;
    case WM_DEVICECHANGE:
        if (monitor_device_change(wparam, lparam)) {
            if (!placement_retry_.deadline) {
                reset_placement_retry();
            }
            request_display_refresh();
        } else if (wparam == DBT_DEVNODES_CHANGED || wparam == DBT_CONFIGCHANGED ||
                   wparam == DBT_DEVICEARRIVAL || wparam == DBT_DEVICEREMOVECOMPLETE) {
            device_change_pending_ = true;
            if (!post_layout_refresh()) {
                device_change_pending_ = false;
                reconfigure_worker(false, DeviceRefresh::scan);
            }
        }
        return TRUE;
    case WM_MOUSEMOVE:
        if (!(settings_.show_tooltips ||
              (settings_.show_hover_info && !settings_.always_show_readout))) {
            return 0;
        }
        if (!hovered_) {
            TRACKMOUSEEVENT tracking{sizeof(tracking), TME_LEAVE, window_, 0};
            if (TrackMouseEvent(&tracking)) {
                hovered_ = true;
                if (render_allowed() && settings_.show_hover_info &&
                    !settings_.always_show_readout) {
                    InvalidateRect(window_, nullptr, FALSE);
                }
            }
        }
        update_tooltip();
        return 0;
    case WM_MOUSELEAVE:
        hovered_ = false;
        hide_tooltip();
        if (render_allowed() && settings_.show_hover_info && !settings_.always_show_readout) {
            InvalidateRect(window_, nullptr, FALSE);
        }
        if (tooltip_) {
            SendMessageW(tooltip_, TTM_POP, 0, 0);
        }
        return 0;
    case kAppbarMessage:
        if (wparam == ABN_POSCHANGED && !placing_) {
            place_bar();
        } else if (wparam == ABN_FULLSCREENAPP) {
            if (const bool fullscreen = lparam != 0; fullscreen_ != fullscreen) {
                fullscreen_ = fullscreen;
                SetWindowPos(window_, fullscreen ? HWND_BOTTOM : HWND_TOPMOST, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            }
        }
        return 0;
    case WM_ACTIVATE:
        if (appbar_.registered()) {
            shell_.notify(ABM_ACTIVATE);
        }
        break;
    case WM_SIZE:
        renderer_.invalidate_tooltip_layout();
        update_tooltip_activation();
        if (wparam == SIZE_MINIMIZED) {
            bar_minimized_ = true;
            hovered_ = false;
            reset_retry(render_retry_, kRenderTimer);
            schedule_refresh();
        } else if (std::exchange(bar_minimized_, false)) {
            restart_rendering();
            schedule_refresh();
        } else if (!render_retry_.deadline && !recovery_.rendering) {
            // Shell placement can preserve old pixels while changing the readable layout.
            // Request paint even when telemetry is unchanged; hidden windows paint on exposure.
            invalidate_bar_(window, nullptr, FALSE);
        }
        return 0;
    case WM_SHOWWINDOW:
        if (!wparam) {
            hide_tooltip();
            reset_retry(render_retry_, kRenderTimer);
        }
        break;
    case WM_WINDOWPOSCHANGED:
        if (lparam) {
            const auto flags = message_pointer<const WINDOWPOS *>(lparam)->flags;
            if ((flags & SWP_HIDEWINDOW) != 0) {
                hovered_ = false;
                hide_tooltip();
                reset_retry(render_retry_, kRenderTimer);
                schedule_refresh();
            } else if ((flags & SWP_SHOWWINDOW) != 0) {
                restart_rendering();
                schedule_refresh();
            }
        }
        if (appbar_.registered()) {
            shell_.notify(ABM_WINDOWPOSCHANGED);
        }
        break;
    case WM_DISPLAYCHANGE:
        display_change_pending_ = true;
        request_display_refresh();
        return 0;
    case WM_DPICHANGED:
        appbar_.invalidate_position();
        renderer_.discard();
        update_tooltip_activation();
        request_display_refresh();
        restart_rendering();
        return 0;
    case WM_SETTINGCHANGE:
    case WM_SYSCOLORCHANGE:
    case WM_THEMECHANGED:
        if (!preferences_pending_) {
            preferences_pending_ = PostMessageW(window_, kPreferencesMessage, 0, 0) != FALSE;
        }
        return 0;
    case kLayoutMessage: {
        layout_message_pending_ = false;
        const bool display_refresh = std::exchange(display_refresh_pending_, false);
        if (std::exchange(shell_recovery_pending_, false)) {
            appbar_.remove();
            remove_tray();
            reset_retry(placement_retry_, kPlacementTimer);
            reset_retry(tray_retry_, kTrayTimer);
        }
        const bool display_changed = std::exchange(display_change_pending_, false);
        if (display_changed) {
            appbar_.invalidate_position();
            restart_rendering();
            if (!placement_retry_.deadline) {
                reset_placement_retry();
            }
        }
        const bool device_changed = std::exchange(device_change_pending_, false);
        if (display_changed || device_changed) {
            reconfigure_worker(false, DeviceRefresh::scan);
        }
        if (display_refresh) {
            refresh_desktop();
        }
        return 0;
    }
    case kDesktopRecoveryMessage:
        offer_desktop_recovery();
        return 0;
    case WM_LBUTTONUP: {
        if (!settings_.open_task_manager_on_click) {
            return 0;
        }
        constexpr UINT capacity = 32768;
        std::wstring path;
        path.resize_and_overwrite(capacity, [](wchar_t *data, std::size_t) noexcept {
            const auto length = GetSystemDirectoryW(data, capacity);
            return length < capacity ? static_cast<std::size_t>(length) : std::size_t{};
        });
        if (path.empty()) {
            MessageBoxW(window_, L"Task Manager path could not be resolved.", L"Loadbar",
                        MB_OK | MB_ICONWARNING);
            return 0;
        }
        path += L"\\Taskmgr.exe";
        SHELLEXECUTEINFOW launch{};
        launch.cbSize = sizeof(launch);
        launch.fMask = SEE_MASK_FLAG_NO_UI;
        launch.hwnd = window_;
        launch.lpFile = path.c_str();
        launch.nShow = SW_SHOWNORMAL;
        if (!launch_task_manager_(&launch)) {
            const auto code = GetLastError();
            MessageBoxW(window_, error_text({L"Open Task Manager", code}).c_str(), L"Loadbar",
                        MB_OK | MB_ICONWARNING);
        }
        return 0;
    }
    case kTrayMessage:
        if (tray_added_ &&
            (tray_version4_ ? HIWORD(lparam) == kTrayIconId : wparam == kTrayIconId)) {
            const auto event = LOWORD(lparam);
            if (event == NIN_KEYSELECT && tray_version4_) {
                tray_menu({GET_X_LPARAM(wparam), GET_Y_LPARAM(wparam)});
            } else if (event == WM_CONTEXTMENU || (!tray_version4_ && event == WM_RBUTTONUP)) {
                POINT point{};
                NOTIFYICONIDENTIFIER icon{};
                icon.cbSize = sizeof(icon);
                icon.hWnd = window_;
                icon.uID = kTrayIconId;
                RECT bounds{};
                if (SUCCEEDED(Shell_NotifyIconGetRect(&icon, &bounds))) {
                    point = {bounds.left, bounds.bottom};
                } else {
                    GetCursorPos(&point);
                }
                tray_menu(point);
            }
        }
        return 0;
    case WM_CONTEXTMENU: {
        POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
        if (point.x == -1 && point.y == -1) {
            RECT bounds{};
            if (!GetWindowRect(window_, &bounds)) {
                return 0;
            }
            point = {bounds.left, bounds.top};
        }
        tray_menu(point);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        std::optional<HRESULT> rendered;
        if (BeginPaint(window, &paint)) {
            rendered = render_allowed() ? std::optional{render_bar_(*this, window)} : std::nullopt;
            EndPaint(window, &paint);
        }
        if (rendered) {
            if (SUCCEEDED(*rendered)) {
                clear_render_recovery();
            } else if (!arm_retry(render_retry_, kRenderTimer, std::nullopt, kRenderRetryDelays)) {
                recovery_.rendering = true;
                tooltip_cache_ = {};
                rendering_error_ =
                    std::format(L"Rendering failed (0x{:08X}). Choose Retry monitoring.",
                                static_cast<unsigned long>(*rendered));
                update_settings_status();
            }
        }
        update_tooltip();
        return 0;
    }
    default:
        break;
    }
    return DefWindowProcW(window, message_id, wparam, lparam);
}
} // namespace loadbar
