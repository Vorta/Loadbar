#include "app/application.hpp"
#include "ui/control_ids.hpp"

#include <algorithm>
#include <dbt.h>
#include <iostream>
#include <stdexcept>

namespace loadbar {
namespace {
using namespace std::chrono_literals;
constexpr UINT kLayout = WM_APP + 3;
constexpr UINT kSample = WM_APP + 4;
constexpr UINT kPreferences = WM_APP + 5;
constexpr UINT kTray = WM_APP + 2;
constexpr UINT kRecovery = WM_APP + 6;
constexpr UINT_PTR kPlacementTimer = 2;
constexpr UINT_PTR kTrayTimer = 3;
constexpr UINT_PTR kSessionTimer = 4;
constexpr UINT_PTR kRenderTimer = 5;
constexpr wchar_t kFixtureProperty[] = L"Loadbar.TestDesktop";
struct DesktopFixture {
    const Monitor primary{
        {L"primary-path", L"primary-id"}, L"Primary", {0, 0, 1920, 1080}, 96, true};
    const Monitor left{
        {L"left-path", L"left-id"}, L"Same panel (left)", {-1080, 0, 0, 1920}, 144, false};
    const Monitor right{
        {L"right-path", L"right-id"}, L"Same panel (right)", {1920, 0, 3000, 1920}, 144, false};
    std::vector<Monitor> displays{primary, left};
    std::vector<UINT> shell_requests;
    std::vector<Monitor> menu_restart_displays;
    std::optional<Settings> saved;
    Clock::time_point now{100s};
    unsigned display_reads{}, saves{}, tray_adds{}, tray_deletes{}, menus{}, presentations{},
        dialogs{}, messages{};
    unsigned session_registrations{}, session_reads{}, session_releases{}, renders{}, redraws{};
    HRESULT render_result{S_OK};
    bool shell_ready{true}, tray_ready{true}, save_succeeds{true}, dialog_retry{},
        position_ok{true}, defer_right_position{}, defer_primary_position{};
    LONG primary_edge_shortening{};
    bool dialog_valid{};
    bool nonactivating{true};
    bool session_ready{true}, session_locked{}, bar_visible{};
    UINT menu_command{};
};
thread_local DesktopFixture *desktop_fixture{};

void check(bool condition, const char *reason) {
    if (!condition) {
        throw std::runtime_error(reason);
    }
}
} // namespace

struct DesktopStartupTests {
    struct Context {
        DesktopFixture fixture;
        std::unique_ptr<Application> owner;
        Application &app;

        explicit Context(HINSTANCE instance)
            : owner(std::make_unique<Application>(instance)), app(*owner) {
            desktop_fixture = &fixture;
            app.settings_ = {};
            app.settings_.monitor = {L"RIGHT-PATH", L""};
            app.settings_.edge = Edge::top;
            app.window_ = CreateWindowExW(0, L"Loadbar.Bar", L"", WS_POPUP, 0, 0, 1, 1, nullptr,
                                          nullptr, instance, &app);
            if (!app.window_) {
                throw std::runtime_error("Create hidden startup test window");
            }
            check(SetPropW(app.window_, kFixtureProperty, &fixture) != FALSE,
                  "Attach desktop observations to the hidden window");
            app.shell_.window = app.window_;
            app.shell_.callback = WM_APP + 1;
            app.taskbar_created_ = RegisterWindowMessageW(L"TaskbarCreated");
            check(app.taskbar_created_ != 0, "Register taskbar recovery message");
            // Reserve before entering the noexcept Shell delete path.
            fixture.shell_requests.reserve(128);
            app.shell_.send = [](DWORD operation, PAPPBARDATA data) -> UINT_PTR {
                auto &record =
                    *static_cast<DesktopFixture *>(GetPropW(data->hWnd, kFixtureProperty));
                record.shell_requests.push_back(operation);
                if (operation == ABM_QUERYPOS && data->rc.left == record.primary.bounds.left) {
                    data->rc.right -= record.primary_edge_shortening;
                }
                return operation == ABM_NEW ? record.shell_ready : TRUE;
            };
            app.read_monitors_ = [] {
                ++desktop_fixture->display_reads;
                return desktop_fixture->displays;
            };
            app.persist_settings_ = [](const Settings &value) -> Result<void> {
                ++desktop_fixture->saves;
                desktop_fixture->saved = value;
                if (!desktop_fixture->save_succeeds) {
                    return std::unexpected(Error{L"Save settings", ERROR_ACCESS_DENIED});
                }
                return {};
            };
            app.desktop_now_ = []() noexcept { return desktop_fixture->now; };
            app.register_session_ = [](HWND, DWORD flags) -> BOOL {
                ++desktop_fixture->session_registrations;
                if (!desktop_fixture->session_ready || flags != NOTIFY_FOR_THIS_SESSION) {
                    SetLastError(RPC_S_INVALID_BINDING);
                    return FALSE;
                }
                return TRUE;
            };
            app.read_session_locked_ = []() -> Result<bool> {
                ++desktop_fixture->session_reads;
                return desktop_fixture->session_locked;
            };
            app.unregister_session_ = [](HWND) -> BOOL {
                ++desktop_fixture->session_releases;
                return TRUE;
            };
            // The test double preserves the native SetWindowPos argument order.
            // NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
            app.move_bar_ = [](HWND window, HWND, int x, int y, int width, int height,
                               UINT flags) -> BOOL {
                auto &record = *static_cast<DesktopFixture *>(GetPropW(window, kFixtureProperty));
                record.nonactivating &= (flags & SWP_NOACTIVATE) != 0;
                if (!record.position_ok ||
                    (record.defer_right_position && x == record.right.bounds.left) ||
                    (record.defer_primary_position && x == record.primary.bounds.left)) {
                    SetLastError(ERROR_INVALID_PARAMETER);
                    return FALSE;
                }
                return SetWindowPos(window, nullptr, x, y, width, height,
                                    SWP_NOACTIVATE | SWP_NOZORDER);
            };
            app.notify_icon_ = [](DWORD operation, NOTIFYICONDATAW *data) -> BOOL {
                auto &record =
                    *static_cast<DesktopFixture *>(GetPropW(data->hWnd, kFixtureProperty));
                if (operation == NIM_ADD) {
                    ++record.tray_adds;
                    return record.tray_ready;
                }
                if (operation == NIM_DELETE) {
                    ++record.tray_deletes;
                }
                return TRUE;
            };
            app.present_settings_ = [](HWND window, int) -> BOOL {
                ++desktop_fixture->presentations;
                return ShowWindow(window, SW_HIDE);
            };
            app.recovery_dialog_ = [](const TASKDIALOGCONFIG *config, int *button, int *, BOOL *) {
                ++desktop_fixture->dialogs;
                desktop_fixture->dialog_valid = config->cButtons == 2 && config->pButtons &&
                                                config->pButtons[0].nButtonID == 102 &&
                                                config->pButtons[1].nButtonID == 100 &&
                                                config->pfCallback;
                *button = desktop_fixture->dialog_retry ? 102 : 100;
                return S_OK;
            };
            app.show_message_ = [](HWND, LPCWSTR, LPCWSTR, UINT) -> int {
                ++desktop_fixture->messages;
                return IDOK;
            };
            app.track_menu_ = [](HWND window, HMENU, POINT) noexcept {
                auto &record = *static_cast<DesktopFixture *>(GetPropW(window, kFixtureProperty));
                ++record.menus;
                if (!record.menu_restart_displays.empty()) {
                    record.displays.swap(record.menu_restart_displays);
                    SendMessageW(window, WM_DISPLAYCHANGE, 0, 0);
                    SendMessageW(window, kLayout, 0, 0);
                }
                return record.menu_command;
            };
        }

        ~Context() {
            owner.reset();
            desktop_fixture = nullptr;
            MSG message{};
            while (PeekMessageW(&message, nullptr, WM_QUIT, WM_QUIT, PM_REMOVE)) {
            }
        }

        void advance(UINT_PTR timer, Clock::time_point deadline) {
            fixture.now = deadline;
            SendMessageW(app.window_, WM_TIMER, timer, 0);
        }
        void no_settings() const {
            check(!app.settings_window_ && fixture.presentations == 0,
                  "Desktop and telemetry events must not create or show Settings");
        }
        void require_monitor(const Monitor &expected) const {
            check(app.active_monitor_ && app.active_monitor_->identity == expected.identity &&
                      app.active_monitor_->bounds == expected.bounds && app.appbar_.registered(),
                  "Use the expected desktop rectangle and physical display");
        }
    };

    static void early_arrival(HINSTANCE instance) {
        Context context(instance);
        auto &app = context.app;
        auto &io = context.fixture;
        io.tray_ready = false;
        const auto start = io.now;
        app.start_desktop();
        check(app.startup_monitor_deadline_ == start + 5s &&
                  app.placement_retry_.deadline == start + 500ms &&
                  app.tray_retry_.deadline == start + 1s && io.tray_adds == 1 &&
                  io.shell_requests.empty() && io.saves == 0,
              "Give late monitors five seconds with independent tray retry");
        context.no_settings();
        const auto reads = io.display_reads;
        SendMessageW(app.window_, WM_TIMER, kPlacementTimer, 0);
        check(io.display_reads == reads, "An early or stale timer cannot run discovery");
        context.advance(kPlacementTimer, start + 500ms);
        check(app.placement_retry_.deadline == start + 1s && io.shell_requests.empty(),
              "An unresolved startup recheck does not touch the primary work area");
        io.displays = {io.left, io.right, io.primary};
        const auto pending_reads = io.display_reads;
        SendMessageW(app.window_, WM_DISPLAYCHANGE, 0, 0);
        SendMessageW(app.window_, WM_DISPLAYCHANGE, 0, 0);
        check(app.display_refresh_pending_ && io.display_reads == pending_reads,
              "Display broadcasts coalesce without inline enumeration");
        MSG message{};
        check(PeekMessageW(&message, app.window_, kLayout, kLayout, PM_REMOVE) != FALSE &&
                  message.message == kLayout,
              "The display refresh is queued");
        MSG duplicate{};
        check(PeekMessageW(&duplicate, app.window_, kLayout, kLayout, PM_NOREMOVE) == FALSE ||
                  duplicate.message != kLayout,
              "Only one display refresh is queued");
        DispatchMessageW(&message);
        context.require_monitor(io.right);
        check(!app.fallback_ && !app.placement_retry_.deadline && app.tray_retry_.deadline &&
                  io.tray_adds == 1 && io.saves == 1 && io.saved &&
                  io.saved->monitor == io.right.identity,
              "Migrate once after placement without cancelling or advancing the tray timer");
        context.no_settings();
        io.tray_ready = true;
        context.advance(kTrayTimer, start + 1s);
        check(app.tray_added_ && !app.tray_retry_.deadline && io.tray_adds == 2,
              "Tray registration retries while placement is already healthy");
        const auto shell_count = io.shell_requests.size();
        context.advance(kPlacementTimer, start + 2s);
        check(io.shell_requests.size() == shell_count && io.saves == 1 && io.nonactivating,
              "Successful placement clears retries and never activates the bar");
    }

    static void fallback_and_late_arrival(HINSTANCE instance) {
        Context context(instance);
        auto &app = context.app;
        auto &io = context.fixture;
        const auto saved = app.settings_;
        const auto start = io.now;
        app.start_desktop();
        context.advance(kPlacementTimer, start + 5s);
        context.require_monitor(io.primary);
        check(app.fallback_ && app.settings_ == saved && io.saves == 0,
              "Primary fallback leaves the saved choice intact");
        auto deadline = start + 5s;
        for (const auto delay : {1s, 2s, 4s, 8s, 16s}) {
            deadline += delay;
            check(app.placement_retry_.deadline == deadline, "Fallback uses bounded backoff");
            context.advance(kPlacementTimer, deadline);
        }
        check(!app.placement_retry_.deadline && io.saves == 0,
              "A missing preferred display stops periodic work after five retries");
        context.no_settings();
        io.displays = {io.right, io.left, io.primary};
        const auto before = io.shell_requests.size();
        SendMessageW(app.window_, WM_POWERBROADCAST, PBT_APMRESUMEAUTOMATIC, 0);
        SendMessageW(app.window_, kLayout, 0, 0);
        context.require_monitor(io.right);
        check(io.shell_requests.size() >= before + 2 && io.shell_requests[before] == ABM_REMOVE &&
                  io.shell_requests[before + 1] == ABM_NEW && !app.fallback_ && io.saves == 1,
              "Resume returns to the saved display and removes the old reservation first");
        auto moved = io.right;
        moved.identity.path = L"different-connector-path";
        io.displays = {io.left, io.primary};
        SendMessageW(app.window_, WM_DISPLAYCHANGE, 0, 0);
        SendMessageW(app.window_, kLayout, 0, 0);
        context.require_monitor(io.primary);
        check(app.fallback_, "Disconnecting the chosen monitor uses the primary");
        io.displays = {io.left, moved, io.primary};
        io.defer_right_position = true;
        DEV_BROADCAST_DEVICEINTERFACE_W arrival{};
        arrival.dbcc_size = sizeof(arrival);
        arrival.dbcc_devicetype = DBT_DEVTYP_DEVICEINTERFACE;
        SendMessageW(app.window_, WM_DEVICECHANGE, DBT_DEVICEARRIVAL,
                     reinterpret_cast<LPARAM>(&arrival));
        check(!app.display_refresh_pending_, "Other interface arrivals do not scan displays");
        arrival.dbcc_classguid = {
            0xe6f07b5f, 0xee97, 0x4a90, {0xb0, 0x76, 0x33, 0xf5, 0x7b, 0xf4, 0xea, 0xa7}};
        SendMessageW(app.window_, WM_DEVICECHANGE, DBT_DEVICEARRIVAL,
                     reinterpret_cast<LPARAM>(&arrival));
        check(app.display_refresh_pending_, "Monitor arrival requests display reconciliation");
        SendMessageW(app.window_, kLayout, 0, 0);
        context.require_monitor(io.primary);
        const auto retry = app.placement_retry_.deadline;
        if (!app.fallback_ || !retry) {
            throw std::runtime_error(
                "Primary remains usable if the returning monitor cannot yet reserve space");
        }
        SendMessageW(app.window_, WM_APP + 1, ABN_POSCHANGED, 0);
        context.require_monitor(io.primary);
        auto desired = app.settings_;
        desired.thickness = 60;
        const auto removals = std::ranges::count(io.shell_requests, ABM_REMOVE);
        check(app.commit_settings(desired) && app.settings_.thickness == 60 && app.fallback_ &&
                  app.placement_retry_.deadline == retry && io.saves == 2 &&
                  std::ranges::count(io.shell_requests, ABM_REMOVE) == removals,
              "Applying geometry on the fallback keeps its reservation and return deadline");
        context.require_monitor(io.primary);
        auto failing_choice = io.right;
        failing_choice.identity = {L"other-path", L"other-id"};
        io.displays.push_back(failing_choice);
        desired.monitor = failing_choice.identity;
        check(!app.commit_settings(desired) && app.fallback_ && io.saves == 2 &&
                  app.settings_.monitor == io.right.identity && io.messages == 1,
              "A failed explicit monitor change rolls back to the working fallback");
        context.require_monitor(io.primary);
        const auto restored_retry = app.placement_retry_.deadline;
        if (!restored_retry) {
            throw std::runtime_error("The restored fallback must retry the saved display");
        }
        io.defer_right_position = false;
        context.advance(kPlacementTimer, *restored_retry);
        context.require_monitor(moved);
        check(app.settings_.monitor == io.right.identity && !app.fallback_ && io.saves == 2,
              "Stable identity reconnects across paths without rewriting settings");
    }

    static void fallback_apply_after_retries(HINSTANCE instance) {
        Context context(instance);
        auto &app = context.app;
        auto &io = context.fixture;
        app.start_desktop();
        context.advance(kPlacementTimer, io.now + 5s);
        io.displays.push_back(io.right);
        io.defer_right_position = true;
        SendMessageW(app.window_, WM_DISPLAYCHANGE, 0, 0);
        SendMessageW(app.window_, kLayout, 0, 0);
        for (const auto delay : {1s, 2s, 4s, 8s, 16s}) {
            context.advance(kPlacementTimer, io.now + delay);
        }
        context.require_monitor(io.primary);
        check(app.fallback_ && !app.placement_retry_.deadline,
              "Failed placement on the returning monitor exhausts its retries");
        auto desired = app.settings_;
        desired.thickness = 60;
        check(app.commit_settings(desired) && app.fallback_ &&
                  app.placement_retry_.deadline == io.now + 1s,
              "Changing geometry re-arms a probe for the resolved preferred monitor");
        context.require_monitor(io.primary);
        io.defer_right_position = false;
        context.advance(kPlacementTimer, io.now + 1s);
        context.require_monitor(io.right);
        check(!app.fallback_ && app.settings_.thickness == 60,
              "The preferred monitor returns without another display broadcast");
    }

    static void fallback_apply_on_preferred(HINSTANCE instance) {
        Context context(instance);
        auto &app = context.app;
        auto &io = context.fixture;
        app.start_desktop();
        context.advance(kPlacementTimer, io.now + 5s);
        io.displays.push_back(io.right);
        io.defer_right_position = true;
        SendMessageW(app.window_, WM_DISPLAYCHANGE, 0, 0);
        SendMessageW(app.window_, kLayout, 0, 0);
        context.require_monitor(io.primary);
        io.defer_primary_position = true;
        io.defer_right_position = false;
        auto desired = app.settings_;
        desired.thickness = 60;
        check(app.commit_settings(desired) && !app.fallback_ && !app.placement_retry_.deadline &&
                  app.settings_.thickness == 60 && app.settings_.monitor == io.right.identity &&
                  io.saves == 1,
              "A layout that cannot apply on the fallback can apply on the preferred display");
        context.require_monitor(io.right);
    }

    static void fallback_layout_after_retries(HINSTANCE instance, bool preferred_ready,
                                              bool primary_recovers_first = false) {
        Context context(instance);
        auto &app = context.app;
        auto &io = context.fixture;
        app.start_desktop();
        context.advance(kPlacementTimer, io.now + 5s);
        io.displays.push_back(io.right);
        io.defer_right_position = true;
        SendMessageW(app.window_, WM_DISPLAYCHANGE, 0, 0);
        SendMessageW(app.window_, kLayout, 0, 0);
        for (const auto delay : {1s, 2s, 4s, 8s, 16s}) {
            context.advance(kPlacementTimer, io.now + delay);
        }
        context.require_monitor(io.primary);
        check(app.fallback_ && !app.placement_retry_.deadline,
              "A still-working fallback may be waiting without a timer");
        io.defer_right_position = !preferred_ready;
        io.primary_edge_shortening = 10;
        io.defer_primary_position = true;
        app.appbar_.invalidate_position();
        SendMessageW(app.window_, WM_APP + 1, ABN_POSCHANGED, 0);
        if (!preferred_ready) {
            check(app.recovery_.desktop && app.placement_retry_.deadline == io.now + 1s,
                  "Losing both reservations starts bounded recovery after exhaustion");
            if (primary_recovers_first) {
                io.defer_primary_position = false;
                context.advance(kPlacementTimer, io.now + 1s);
                context.require_monitor(io.primary);
                check(app.fallback_ && !app.recovery_.desktop &&
                          app.placement_retry_.deadline == io.now + 2s,
                      "When only the original fallback recovers it restores a usable bar");
            }
            io.defer_right_position = false;
            const auto retry_delay = primary_recovers_first ? 2s : 1s;
            context.advance(kPlacementTimer, io.now + retry_delay);
        }
        context.require_monitor(io.right);
        check(!app.fallback_ && !app.placement_retry_.deadline,
              "Layout loss recovers to the preferred display without further broadcasts");
    }

    static void recovery(HINSTANCE instance, bool retry) {
        Context context(instance);
        auto &app = context.app;
        auto &io = context.fixture;
        app.settings_.monitor = {};
        io.tray_ready = false;
        io.shell_ready = false;
        app.start_desktop();
        for (const auto delay : {1s, 2s, 4s, 8s, 16s}) {
            context.advance(kPlacementTimer, io.now + delay);
            context.advance(kTrayTimer, io.now);
            context.no_settings();
            check(io.dialogs == 0, "Recovery remains quiet while probes are pending");
        }
        check(app.recovery_dialog_pending_ && !app.placement_retry_.deadline &&
                  !app.tray_retry_.deadline && io.tray_adds == 6,
              "Only exhausted placement and tray retries offer the recovery dialog");
        io.dialog_retry = retry;
        io.shell_ready = true;
        io.tray_ready = true;
        SendMessageW(app.window_, kRecovery, 0, 0);
        context.no_settings();
        check(io.dialogs == 1 && io.dialog_valid && io.messages == 0,
              "Recovery presents distinct Retry and Exit actions");
        if (!retry) {
            check(app.closing_ && !app.window_ && !app.appbar_.registered() && !app.tray_added_,
                  "Recovery Exit shuts down and releases all desktop resources");
            return;
        }
        context.require_monitor(io.primary);
        check(app.tray_added_ && !app.recovery_.needed(),
              "The recovery dialog retries without displaying Settings");
        SendMessageW(app.window_, app.taskbar_created_, 0, 0);
        SendMessageW(app.window_, app.taskbar_created_, 0, 0);
        SendMessageW(app.window_, kLayout, 0, 0);
        context.require_monitor(io.primary);
        check(io.tray_deletes == 1 && io.tray_adds == 8,
              "Coalesced Explorer recovery restores one tray icon and one reservation");
        SendMessageW(app.window_, kTray, 0, MAKELPARAM(NIN_SELECT, 1));
        SendMessageW(app.window_, WM_KEYDOWN, VK_RETURN, 0);
        SendMessageW(app.window_, WM_COMMAND, 101, 0);
        check(io.menus == 0, "Tray left-click and keyboard input require a menu selection");
        Delivery update;
        update.worker_id = app.worker_id_;
        update.snapshot.generation = app.expected_generation_;
        update.catalog = std::make_shared<const Catalog>();
        app.delivery_.publish(std::move(update), [] { return true; });
        SendMessageW(app.window_, kSample, 0, 0);
        SendMessageW(app.window_, kSample, static_cast<WPARAM>(app.worker_id_), 0);
        check(app.recovery_.sampling && app.status_notice().starts_with(L"Monitoring stopped"),
              "Missing device choices and sampling failure are reported passively");
        context.no_settings();
        SendMessageW(app.window_, kTray, 0, MAKELPARAM(NIN_KEYSELECT, 1));
        check(io.menus == 1, "Keyboard tray activation opens the menu");
        context.no_settings();
        io.menu_command = 101;
        SendMessageW(app.window_, WM_CONTEXTMENU, 0, MAKELPARAM(-1, -1));
        check(io.presentations == 1 && app.settings_window_ &&
                  !IsWindowVisible(app.settings_window_),
              "The explicit Settings menu selection reaches the presentation boundary");
    }

    static void menu_identity(HINSTANCE instance) {
        Context context(instance);
        auto &app = context.app;
        auto &io = context.fixture;
        app.settings_.monitor = {};
        io.displays = {io.primary, io.left, io.right};
        app.start_desktop();
        io.menu_restart_displays = {io.right, io.primary, io.left};
        io.menu_command = 302;
        SendMessageW(app.window_, WM_CONTEXTMENU, 0, MAKELPARAM(100, 100));
        context.require_monitor(io.right);
        check(io.saved && io.saved->monitor == io.right.identity && io.saves == 1,
              "Menu selection uses the original identity through topology changes");
        context.no_settings();
        io.menu_restart_displays = {io.primary, io.left};
        io.menu_command = 300; // The right-hand monitor occupied the first menu row.
        SendMessageW(app.window_, WM_CONTEXTMENU, 0, MAKELPARAM(100, 100));
        check(io.saves == 1 && app.settings_.monitor == io.right.identity && app.fallback_ &&
                  io.messages == 0,
              "Selecting the saved preference again keeps it during temporary fallback");
        io.displays = {io.primary, io.left, io.right};
        SendMessageW(app.window_, WM_DISPLAYCHANGE, 0, 0);
        SendMessageW(app.window_, kLayout, 0, 0);
        io.menu_restart_displays = {io.primary, io.right};
        io.menu_command = 301; // Select the left monitor while it is being removed.
        SendMessageW(app.window_, WM_CONTEXTMENU, 0, MAKELPARAM(100, 100));
        context.require_monitor(io.right);
        check(io.saves == 1 && app.settings_.monitor == io.right.identity && io.messages == 1,
              "A vanished menu item is reported and an alternate monitor is never committed");
    }

    static void migration_after_placement(HINSTANCE instance) {
        Context context(instance);
        auto &app = context.app;
        auto &io = context.fixture;
        io.displays = {io.primary, io.left, io.right};
        io.position_ok = false;
        app.start_desktop();
        check(!app.startup_monitor_deadline_ && app.placement_retry_.deadline == io.now + 1s &&
                  !app.appbar_.registered() && io.shell_requests.back() == ABM_REMOVE &&
                  io.saves == 0 && app.settings_.monitor.stable_id.empty(),
              "A failed first placement cleans up and cannot migrate a path-only preference");
        io.position_ok = true;
        io.save_succeeds = false;
        context.advance(kPlacementTimer, io.now + 1s);
        context.require_monitor(io.right);
        check(app.settings_save_failed_ && io.saves == 1 &&
                  app.settings_.monitor == io.right.identity,
              "Migration save failure keeps the correct live identity");
        SendMessageW(app.window_, WM_DISPLAYCHANGE, 0, 0);
        SendMessageW(app.window_, kLayout, 0, 0);
        check(io.saves == 1 && app.settings_save_failed_ && io.messages == 0,
              "A failed background migration is reported passively and attempted once");
        context.no_settings();
    }

    static void thickness_only_migration(HINSTANCE instance, bool automatic) {
        Context context(instance);
        auto &app = context.app;
        auto &io = context.fixture;
        auto right = io.right;
        right.identity.stable_id.clear();
        io.displays = {io.primary, io.left, right};
        if (automatic) {
            app.settings_.monitor = {};
        }
        app.settings_.legacy_percent = 10;
        app.start_desktop();
        context.require_monitor(automatic ? io.primary : right);
        check(io.saved && !io.saved->legacy_percent && io.saves == 1 &&
                  io.saved->thickness == (automatic ? 108 : 128),
              "Save migrated thickness once with an automatic or path-only monitor identity");
        app.refresh_desktop();
        check(io.saves == 1, "Rediscovery leaves migrated DIP settings settled");
    }

    static void rebase_thickness_and_monitor(HINSTANCE instance, bool edit_thickness) {
        Context context(instance);
        auto &app = context.app;
        auto &io = context.fixture;
        app.settings_.legacy_percent = 10;
        app.start_desktop();
        app.show_settings(); // The fixture creates the normal controls but keeps the window hidden.
        SetWindowTextW(GetDlgItem(app.settings_content_, kFirstField + 4),
                       edit_thickness ? L"95" : L"40.0");
        SetWindowTextW(GetDlgItem(app.settings_content_, kFirstField + 5), L"1500");
        context.advance(kPlacementTimer, io.now + 5s);
        check(io.saves == 0 && app.settings_.legacy_percent && app.fallback_,
              "Fallback never persists a conversion for the wrong monitor");
        io.displays = {io.primary, io.left, io.right};
        app.refresh_desktop();
        context.require_monitor(io.right);
        const auto draft = app.settings_draft();
        check(io.saved && io.saves == 1 && !io.saved->legacy_percent &&
                  io.saved->monitor == io.right.identity && io.saved->thickness == 128 &&
                  draft.thickness == (edit_thickness ? L"95" : L"128") &&
                  draft.monitor == io.right.identity && draft.interval == L"1500",
              "One save rebases untouched placement fields while preserving independent edits");
    }

    static void session_registration(HINSTANCE instance) {
        Context context(instance);
        auto &app = context.app;
        auto &io = context.fixture;
        io.session_ready = false;
        app.watch_session();
        check(io.session_registrations == 1 && io.session_reads == 0 &&
                  app.session_retry_.deadline == io.now + 1s && !app.session_registered_,
              "A failed session registration schedules independent retry");
        io.session_ready = true;
        io.session_locked = true;
        context.advance(kSessionTimer, io.now + 500ms);
        check(io.session_registrations == 1, "An old session timer cannot run before its deadline");
        context.advance(kSessionTimer, io.now + 500ms);
        check(io.session_registrations == 2 && io.session_reads == 1 && app.session_registered_ &&
                  app.paused_ && !app.session_retry_.deadline,
              "Successful registration reconciles an already-locked session");
        SendMessageW(app.window_, WM_POWERBROADCAST, PBT_APMSUSPEND, 0);
        SendMessageW(app.window_, WM_WTSSESSION_CHANGE, WTS_SESSION_UNLOCK, 0);
        check(app.paused_ && app.activity_.suspended, "Unlock leaves a suspended session paused");
        SendMessageW(app.window_, WM_POWERBROADCAST, PBT_APMRESUMEAUTOMATIC, 0);
        check(!app.paused_, "Resume unpauses an unlocked session");
        app.shutdown();
        check(io.session_releases == 1, "Only acquired session registration is released");
    }

    static void exhausted_session_registration(HINSTANCE instance) {
        Context context(instance);
        auto &app = context.app;
        auto &io = context.fixture;
        io.session_ready = false;
        app.watch_session();
        for (const auto delay : {1s, 2s, 4s, 8s, 16s}) {
            const auto deadline = io.now + delay;
            check(app.session_retry_.deadline == deadline,
                  "Session registration uses bounded backoff");
            context.advance(kSessionTimer, deadline);
        }
        check(io.session_registrations == 6 && io.session_reads == 0 &&
                  !app.session_retry_.deadline && app.session_error_ == RPC_S_INVALID_BINDING &&
                  app.recovery_.session && app.recovery_.can_retry(),
              "Windows session failure preserves the native error and offers Retry");
        app.shutdown();
        check(io.session_releases == 0, "Failed registration does not release unowned state");
    }

    static void render_retries(HINSTANCE instance) {
        Context context(instance);
        auto &app = context.app;
        auto &io = context.fixture;
        app.bar_visible_ = [](HWND) -> BOOL { return desktop_fixture->bar_visible; };
        app.render_bar_ = [](Application &, HWND) {
            ++desktop_fixture->renders;
            return desktop_fixture->render_result;
        };
        app.invalidate_bar_ = [](HWND, const RECT *, BOOL) -> BOOL {
            ++desktop_fixture->redraws;
            return TRUE;
        };
        const auto paint = [&] { SendMessageW(app.window_, WM_PAINT, 0, 0); };
        paint();
        check(io.renders == 0, "A hidden bar does no renderer work");
        io.render_result = D2DERR_RECREATE_TARGET;
        io.bar_visible = true;
        paint();
        for (const auto delay : {250ms, 1000ms, 2000ms}) {
            const auto deadline = io.now + delay;
            check(app.render_retry_.deadline == deadline && !app.recovery_.rendering,
                  "Render failure uses its own bounded schedule without telemetry");
            const auto prior = io.renders;
            paint();
            check(io.renders == prior, "Incidental painting cannot rebuild before retry");
            context.advance(kRenderTimer, deadline);
            paint();
        }
        check(io.renders == 4 && io.redraws == 3 && app.recovery_.rendering &&
                  app.recovery_.can_retry() && !app.render_retry_.deadline,
              "Persistent failures surface Retry monitoring after three automatic attempts");
        paint();
        check(io.renders == 4, "Persistent failures block further automatic painting");
        io.render_result = S_OK;
        app.retry_monitoring();
        paint();
        check(io.renders == 5 && !app.recovery_.rendering && app.render_retry_.attempts == 0,
              "Explicit retry restores rendering without another sample");
        io.render_result = D2DERR_RECREATE_TARGET;
        paint();
        SendMessageW(app.window_, WM_SIZE, SIZE_MINIMIZED, 0);
        check(!app.render_retry_.deadline && !app.render_allowed(),
              "Minimizing cancels automatic rendering work");
        SendMessageW(app.window_, WM_SIZE, SIZE_RESTORED, 0);
        io.render_result = S_OK;
        paint();
        check(io.renders == 7 && app.render_allowed(), "Restoring re-enables rendering");
        io.render_result = D2DERR_RECREATE_TARGET;
        paint();
        app.shutdown();
        check(!app.render_retry_.deadline, "Shutdown cancels scheduled renderer work");
    }

    static void notification_work(HINSTANCE instance) {
        Context context(instance);
        auto &app = context.app;
        auto &io = context.fixture;
        app.settings_.monitor = {};
        app.start_desktop();
        const auto initial_reads = io.display_reads;
        const auto initial_queries = std::ranges::count(io.shell_requests, ABM_QUERYPOS);
        auto desired = app.settings_;
        desired.open_task_manager_on_click = false;
        check(app.commit_settings(desired) && io.display_reads == initial_reads &&
                  std::ranges::count(io.shell_requests, ABM_QUERYPOS) == initial_queries,
              "Changing click behavior applies without querying the Shell or displays");
        desired.thickness = 60;
        check(app.commit_settings(desired) && io.display_reads == initial_reads &&
                  std::ranges::count(io.shell_requests, ABM_QUERYPOS) > initial_queries,
              "Resizing negotiates space, using the established monitor catalog");
        const auto resized_queries = std::ranges::count(io.shell_requests, ABM_QUERYPOS);
        SendMessageW(app.window_, WM_SETTINGCHANGE, 0, 0);
        SendMessageW(app.window_, WM_THEMECHANGED, 0, 0);
        SendMessageW(app.window_, WM_SYSCOLORCHANGE, 0, 0);
        MSG notification{};
        check(
            PeekMessageW(&notification, app.window_, kPreferences, kPreferences, PM_REMOVE) &&
                !PeekMessageW(&notification, app.window_, kPreferences, kPreferences, PM_NOREMOVE),
            "Appearance broadcasts queue a single preference refresh");
        SendMessageW(app.window_, kPreferences, 0, 0);
        check(!app.preferences_pending_ &&
                  std::ranges::count(io.shell_requests, ABM_QUERYPOS) == resized_queries,
              "Unchanged text scale does not re-negotiate AppBar placement");

        SendMessageW(app.window_, WM_DEVICECHANGE, DBT_DEVICEQUERYREMOVE, 0);
        SendMessageW(app.window_, WM_DEVICECHANGE, DBT_DEVICEREMOVEPENDING, 0);
        check(!app.layout_message_pending_, "A removal query does not request rediscovery");
        SendMessageW(app.window_, WM_DEVICECHANGE, DBT_DEVNODES_CHANGED, 0);
        SendMessageW(app.window_, WM_DEVICECHANGE, DBT_DEVICEARRIVAL, 0);
        check(app.device_change_pending_ && app.layout_message_pending_ &&
                  !app.display_refresh_pending_,
              "Device changes coalesce without requesting a monitor scan");
        if (!PeekMessageW(&notification, app.window_, kLayout, kLayout, PM_REMOVE)) {
            throw std::runtime_error("Device rediscovery must have a queued notification");
        }
        DispatchMessageW(&notification);
        check(!app.device_change_pending_ && !app.layout_message_pending_ &&
                  io.display_reads == initial_reads,
              "Draining a device-only refresh does not enumerate monitors");
        app.paused_ = true;
        app.worker_ = std::make_unique<SamplingWorker>(
            app.window_, kSample, app.delivery_, app.session_peaks_, app.continuity_,
            app.known_devices_, app.known_processors_, app.temperature_cadence_, app.settings_,
            app.expected_generation_, app.worker_id_, true);
        app.snapshot_.gauges[0] = {35, Status::valid, Unit::percent, Clock::now()};
        const auto generation = app.expected_generation_;
        SendMessageW(app.window_, WM_DISPLAYCHANGE, 0, 0);
        SendMessageW(app.window_, WM_DEVICECHANGE, DBT_DEVNODES_CHANGED, 0);
        SendMessageW(app.window_, kLayout, 0, 0);
        check(app.expected_generation_ == generation + 1 &&
                  app.snapshot_.gauges[0].status == Status::valid,
              "Combined display and device scans preserve unaffected observations");
        desired = app.settings_;
        desired.interval_ms = 250;
        check(app.commit_settings(desired) && app.expected_generation_ == generation + 2 &&
                  app.snapshot_.gauges[0].status == Status::valid,
              "Changing the sampling cadence preserves elapsed-time counter observations");
    }

    static void invisible_freshness(HINSTANCE instance) {
        Context context(instance);
        auto &app = context.app;
        auto &io = context.fixture;
        app.bar_visible_ = [](HWND) -> BOOL { return desktop_fixture->bar_visible; };
        app.snapshot_.gauges[0] = {35, Status::valid, Unit::percent, Clock::now()};
        app.schedule_refresh();
        check(!app.refresh_deadline_, "Invisible readings do not schedule freshness wakeups");
        io.bar_visible = true;
        app.schedule_refresh();
        check(app.refresh_deadline_.has_value(), "Showing the bar restores freshness deadlines");
        SendMessageW(app.window_, WM_SIZE, SIZE_MINIMIZED, 0);
        check(!app.refresh_deadline_, "Minimizing the bar disarms freshness work");
        SendMessageW(app.window_, WM_SIZE, SIZE_RESTORED, 0);
        check(app.refresh_deadline_.has_value(), "Restore re-arms a visible stale deadline");
        SendMessageW(app.window_, WM_POWERBROADCAST, PBT_APMSUSPEND, 0);
        check(!app.refresh_deadline_, "Pausing disarms freshness work without a worker");
    }

    static void visibility_without_worker(HINSTANCE instance) {
        Context context(instance);
        auto &app = context.app;
        app.bar_visible_ = [](HWND) -> BOOL { return TRUE; };
        app.invalidate_bar_ = [](HWND, const RECT *, BOOL) -> BOOL {
            ++desktop_fixture->redraws;
            return TRUE;
        };
        const auto redraws = context.fixture.redraws;
        auto desired = app.settings_;
        desired.show_temperatures = false;
        check(!app.worker_ && app.commit_settings(desired) &&
                  context.fixture.redraws == redraws + 1,
              "Changing temperature visibility invalidates a bar whose worker stopped");
    }

    static void run(HINSTANCE instance) {
        early_arrival(instance);
        fallback_and_late_arrival(instance);
        fallback_apply_after_retries(instance);
        fallback_apply_on_preferred(instance);
        fallback_layout_after_retries(instance, true);
        fallback_layout_after_retries(instance, false);
        fallback_layout_after_retries(instance, false, true);
        recovery(instance, true);
        recovery(instance, false);
        menu_identity(instance);
        migration_after_placement(instance);
        thickness_only_migration(instance, true);
        thickness_only_migration(instance, false);
        rebase_thickness_and_monitor(instance, false);
        rebase_thickness_and_monitor(instance, true);
        session_registration(instance);
        exhausted_session_registration(instance);
        render_retries(instance);
        notification_work(instance);
        invisible_freshness(instance);
        visibility_without_worker(instance);
    }
};

void desktop_startup_tests(HINSTANCE instance) {
    DesktopStartupTests::run(instance);
    std::cout << "Hidden desktop startup, monitor identity and recovery passed\n";
}
} // namespace loadbar
