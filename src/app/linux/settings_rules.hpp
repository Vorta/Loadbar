#pragma once

#include "app/linux/edge_choice.hpp"
#include "model/settings.hpp"
#include "model/snapshot.hpp"
#include "platform/linux/system.hpp"

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The rules of the Settings window that need no display: the rows of its fields and of its drive
// list, its status line, its message texts and Apply. They follow settings_ui.cpp and
// application.cpp of Windows.
namespace loadbar::linux_os {
// A row of a device field: the identity that the draft gets, and the text of the row.
struct Choice {
    std::wstring id;
    std::wstring label;
    bool operator==(const Choice &) const = default;
};
// The rows of a device field and the selected row.
struct Choices {
    std::vector<Choice> rows;
    std::size_t selected{};
};
// The second row of a device field is Hide. Its identity is the device that the field remembers.
inline constexpr std::size_t kHideRow = 1;
// The rows of the GPU or the network field, as populate_devices on Windows: Automatic, Hide, one
// row for each device with an identity that no other device has (a label that two of them have
// gets "(adapter N)"), and a row for a saved identity that no device row has. `preference` is the
// identity of the settings or of the draft. When `visible` is false, Hide is selected.
[[nodiscard]] Choices device_choices(std::span<const Device> devices,
                                     const std::wstring &preference, bool visible);

// A row of the drive list: a disk of the catalog, with the check box on when the disk shows.
struct DriveRow {
    std::wstring id;
    std::wstring label;
    bool shown{};
    bool operator==(const DriveRow &) const = default;
};
// The rows of the drive list. With no disk, `empty` is the text of the one disabled row.
struct DriveRows {
    std::vector<DriveRow> rows;
    std::wstring empty;
};
// `discovery` is the status of the disk discovery of the snapshot.
[[nodiscard]] DriveRows drive_rows(std::span<const Device> disks, const HiddenDiskIds &hidden,
                                   Status discovery);
// A change of a check box of the drive list in `hidden`, the hidden disks of the draft. False when
// the draft has the largest number of hidden disks: the disk then stays shown.
[[nodiscard]] bool set_drive_shown(HiddenDiskIds &hidden, const std::wstring &id, bool shown);

// The states that Retry monitoring can repair, as SettingsRecovery on Windows, for the parts that
// the Linux build has.
struct Recovery {
    // The sampling worker failed, or Retry could not start a new worker.
    bool sampling{};
    // Retry started a new worker after a failure, and that worker has not delivered yet.
    bool restarting{};
    // The bar is hidden after a failed placement.
    bool desktop{};
    [[nodiscard]] bool needed() const noexcept {
        return sampling || desktop;
    }
    [[nodiscard]] bool can_retry() const noexcept {
        return desktop || (sampling && !restarting);
    }
};
// The status line of the window, as status_notice on Windows, or an empty text. The Linux build
// has no GPU data, so only a network that is not available gives the device text. `catalog` is
// empty before the first delivery.
[[nodiscard]] std::wstring status_notice(const Recovery &recovery, bool save_failed,
                                         const Settings &settings, const Catalog *catalog);

// Settings dialogs use the same titles as the Windows application.
inline constexpr std::string_view kInvalidTitle = "Loadbar — invalid settings";
inline constexpr std::string_view kPlacementTitle = "Loadbar — placement not applied";
inline constexpr std::string_view kSaveTitle = "Loadbar — active settings could not be saved";
inline constexpr std::string_view kDriveTitle = "Loadbar — drive visibility";
inline constexpr std::string_view kDriveLimit = "The saved hidden-drive limit has been reached.";
// The text for a draft that settings_from_draft refuses.
[[nodiscard]] std::string invalid_settings_text();

// The result of Apply.
struct Commit {
    // True when the settings of the run are the new settings. False after a failed placement: the
    // settings of the run are the old settings again.
    bool applied{};
    // The placement inputs changed, so the bar was placed with the new settings.
    bool placed{};
    // After a failed placement: its error. Else empty.
    std::string placement_error;
    // After a failed placement: the error of the placement with the old settings, when that
    // failed too. The bar is then hidden. Else empty.
    std::string restore_error;
    // After a good placement: the error of the save of the settings file, or an empty text.
    std::string save_error;
    // The sampling worker needs the new settings (collection_changed).
    bool collection{};
    // network_id changed.
    bool network{};
    // show_tooltips changed.
    bool tooltips{};
};
// Applies `desired` to `settings`, the settings of the run, as commit_settings on Windows. When
// the placement inputs change (the edge, the thickness, the squares, the readout, a shown GPU or
// network, or the number of disk widgets for `disks`), `place` places the bar with the new
// settings. If that fails, `settings` gets the old settings again, `place` places the bar again,
// and the file is not written. Else the settings go into `file`. With no path (the start could not
// use the file), nothing is written, and `save_error` says so. When the thickness does not change,
// the new settings keep the legacy percentage of the old settings. A good placement can convert
// that percentage in `settings` (place_dock), and the file then gets the DIPs.
[[nodiscard]] Commit commit_settings(Settings &settings, Settings desired,
                                     std::span<const DiskReading> disks,
                                     const std::optional<Path> &file, const PlaceBar &place);
} // namespace loadbar::linux_os
