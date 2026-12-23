#pragma once

#include "model/settings.hpp"

#include <array>

namespace loadbar {
struct SettingsDraft {
    MonitorIdentity monitor;
    std::array<std::wstring, 2> device_ids;
    int edge{}, alignment{};
    std::wstring thickness, interval;
    bool selections_valid{true};
    bool gpu_visible{true}, network_visible{true};
    bool cpu_squares{kDefaultCpuSquares};
    bool show_temperatures{true};
    bool always_show_readout{true};
    bool show_hover_info{true}, show_tooltips{true}, open_task_manager_on_click{true};
    HiddenDiskIds hidden_disks;
};
[[nodiscard]] std::optional<Settings> settings_from_draft(const SettingsDraft &draft);
[[nodiscard]] std::optional<double> parse_setting_number(const std::wstring &text);
[[nodiscard]] bool settings_dirty(const SettingsDraft &draft, const Settings &applied);

struct SettingsRecovery {
    bool sampling{}, restarting{}, desktop{}, tray{}, rendering{}, session{};
    [[nodiscard]] bool needed() const noexcept {
        return sampling || desktop || tray || rendering || session;
    }
    [[nodiscard]] bool can_retry() const noexcept {
        return desktop || tray || rendering || session || (sampling && !restarting);
    }
};
struct ControlBounds {
    int x{}, y{}, width{}, height{};
};
struct SettingsLayout {
    ControlBounds viewport;
    std::array<ControlBounds, 7> labels, fields;
    // Apply, Cancel, Retry, Exit Loadbar, Close Settings.
    std::array<ControlBounds, 5> buttons;
    std::array<ControlBounds, 6> preferences;
    ControlBounds footer_status, readings_label, readings, drives_label, drives;
    int content_height{}, scroll{}, metric_width{};
    bool scroll_footer{};
};
// All outputs are physical client pixels. Content coordinates include the scroll offset.
[[nodiscard]] SettingsLayout settings_layout(int width, int height, float scale, bool retry,
                                             int scroll, int scrollbar_width, int status_height = 0,
                                             int drive_rows = 0, int drive_row_height = 0);
} // namespace loadbar
