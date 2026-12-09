#pragma once

#include "app/desktop_retry.hpp"
#include "app/tooltip_cache.hpp"
#include "model/settings_form.hpp"
#include "platform/desktop.hpp"
#include "telemetry/collector.hpp"
#include "ui/renderer.hpp"
#include "ui/text_preferences.hpp"

#include <commctrl.h>
#include <shellapi.h>
#include <wtsapi32.h>

#include <string>
#include <vector>

namespace loadbar {
class Application {
  public:
    explicit Application(HINSTANCE instance);
    ~Application();
    int run();

  private:
    friend struct SettingsWindowTests;
    friend struct DesktopStartupTests;
    static LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam,
                                        LPARAM lparam) noexcept;
    LRESULT message(HWND window, UINT message, WPARAM wparam, LPARAM lparam);
    enum class Placement : std::uint8_t { layout, refresh, apply, apply_monitor };
    void start_desktop();
    void create_tooltip();
    void watch_session();
    static Result<bool> session_locked();
    void apply_activity(ActivityState activity);
    void place_bar(Placement reason = Placement::layout);
    void request_display_refresh();
    [[nodiscard]] bool post_layout_refresh();
    void refresh_desktop();
    bool arm_retry(DesktopRetry &retry, UINT_PTR timer, std::optional<Clock::time_point> grace = {},
                   std::span<const std::chrono::milliseconds> delays = kDesktopRetryDelays);
    void reset_retry(DesktopRetry &retry, UINT_PTR timer) noexcept;
    void restart_rendering();
    void clear_render_recovery();
    [[nodiscard]] bool render_allowed() const noexcept;
    static HRESULT paint_bar(Application &app, HWND window);
    void reset_placement_retry() noexcept;
    void queue_desktop_recovery();
    void offer_desktop_recovery();
    [[nodiscard]] bool desktop_recovery_needed() const noexcept;
    void retry_monitoring();
    static UINT track_menu(HWND window, HMENU menu, POINT point) noexcept;
    void tray_menu(POINT point);
    void menu_selection(UINT command, std::span<const MonitorIdentity> monitor_choices);
    bool add_tray();
    void remove_tray() noexcept;
    void create_settings();
    void show_settings();
    void populate_settings();
    void populate_monitors(bool committed, const MonitorIdentity *previous = nullptr);
    void rebase_placement_settings(double previous_thickness, const MonitorIdentity *previous);
    void populate_devices(bool committed);
    void populate_drives(bool committed);
    void drive_check_changed(int index);
    void update_monitors(std::vector<Monitor> monitors);
    void layout_settings();
    HWND settings_control(int id) const noexcept;
    void apply_settings();
    SettingsDraft settings_draft() const;
    void update_settings_actions();
    void cancel_settings();
    bool commit_settings(Settings settings);
    void update_details();
    void update_retry_action();
    [[nodiscard]] std::wstring status_notice() const;
    void update_settings_status();
    void update_tooltip();
    bool refresh_tooltip_text();
    void update_tooltip_activation();
    void hide_tooltip();
    void schedule_refresh();
    void reconfigure_worker(bool reset = true, DeviceRefresh refresh = DeviceRefresh::scan);
    void sampling_failed(std::optional<Delivery> update);
    void ensure_visible(HWND control);
    void shutdown() noexcept;
    // Observe resize invalidation in hidden-window tests (hidden HWNDs have no update region).
    decltype(&InvalidateRect) invalidate_bar_{&InvalidateRect};
    // Replace only in hidden-window tests to inspect requests without changing the tray.
    decltype(&Shell_NotifyIconW) notify_icon_{&Shell_NotifyIconW};
    decltype(&ShellExecuteExW) launch_task_manager_{&ShellExecuteExW};
    decltype(&enumerate_monitors) read_monitors_{&enumerate_monitors};
    decltype(&save_settings) persist_settings_{&save_settings};
    decltype(&Clock::now) desktop_now_{&Clock::now};
    decltype(&SetWindowPos) move_bar_{&SetWindowPos};
    decltype(&track_menu) track_menu_{&track_menu};
    decltype(&ShowWindow) present_settings_{&ShowWindow};
    decltype(&IsWindowVisible) readings_visible_{&IsWindowVisible};
    decltype(&TaskDialogIndirect) recovery_dialog_{&TaskDialogIndirect};
    decltype(&MessageBoxW) show_message_{&MessageBoxW};
    decltype(&WTSRegisterSessionNotification) register_session_{&WTSRegisterSessionNotification};
    decltype(&WTSUnRegisterSessionNotification) unregister_session_{
        &WTSUnRegisterSessionNotification};
    decltype(&session_locked) read_session_locked_{&session_locked};
    decltype(&IsWindowVisible) bar_visible_{&IsWindowVisible};
    decltype(&paint_bar) render_bar_{&paint_bar};
    HINSTANCE instance_{};
    HWND window_{};
    HWND settings_window_{};
    HWND settings_content_{};
    HWND recovery_window_{};
    HWND tooltip_{};
    HFONT settings_font_{};
    Handle instance_lock_;
    DeviceNotification monitor_notifications_;
    Settings settings_;
    std::vector<Monitor> monitors_;
    WindowsShell shell_;
    AppBar appbar_;
    std::optional<Monitor> active_monitor_;
    std::optional<Clock::time_point> startup_monitor_deadline_;
    DesktopRetry placement_retry_, tray_retry_, session_retry_, render_retry_;
    Latest<Delivery> delivery_;
    SessionPeaks session_peaks_; // Outlives every worker, including Retry replacements.
    DisplayContinuity continuity_;
    CpuSamples known_processors_; // Metadata, including PDH fallback identities, survives Retry.
    TemperatureCadence temperature_cadence_;
    DeviceInventory known_devices_; // Last complete inventories survive joined-worker Retry.
    std::unique_ptr<SamplingWorker> worker_;
    std::unique_ptr<TextPreferences> text_preferences_;
    Renderer renderer_;
    Snapshot snapshot_;
    std::shared_ptr<const Catalog> catalog_{std::make_shared<const Catalog>()};
    std::vector<MonitorIdentity> monitor_choices_;
    std::array<std::vector<std::wstring>, 3> choice_ids_;
    std::vector<std::pair<std::wstring, std::wstring>> drive_choices_;
    HiddenDiskIds draft_hidden_disks_;
    std::vector<std::wstring> detail_keys_, detail_values_;
    std::wstring placement_error_, settings_notice_, rendering_error_;
    std::wstring tooltip_text_buffer_;
    TooltipCache tooltip_cache_;
    decltype(&GetCursorPos) read_tooltip_cursor_{&GetCursorPos};
    bool tooltip_active_{};
    bool tooltip_shown_{};
    std::optional<Clock::time_point> refresh_deadline_;
    std::uint64_t observation_revision_{};
    std::uint64_t expected_generation_{1};
    std::uint64_t worker_id_{1};
    UINT taskbar_created_{};
    DWORD session_error_{};
    int settings_font_height_{};
    float text_scale_{1};
    int scroll_{};
    int wheel_delta_{};
    Edge effective_edge_{Edge::right};
    ActivityState activity_;
    SettingsRecovery recovery_;
    bool populating_settings_{};
    bool settings_dirty_{};
    bool settings_minimized_{};
    bool bar_minimized_{};
    bool retry_visible_{};
    bool tray_added_{};
    bool tray_version4_{};
    bool session_registered_{};
    bool session_state_known_{};
    bool desktop_started_{};
    bool placing_{};
    bool menu_open_{};
    bool display_refresh_pending_{};
    bool display_change_pending_{};
    bool device_change_pending_{};
    bool layout_message_pending_{};
    bool preferences_pending_{};
    bool shell_recovery_pending_{};
    bool recovery_dialog_pending_{};
    bool recovery_dialog_open_{};
    bool fullscreen_{};
    bool closing_{};
    bool fallback_{};
    bool settings_save_failed_{};
    bool catalog_observed_{};
    bool detail_structure_changed_{true};
    bool paused_{};
    bool hovered_{};
};
} // namespace loadbar
