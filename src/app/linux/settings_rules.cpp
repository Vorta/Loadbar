// Linux only. The guard leaves an empty translation unit for the Windows clang-tidy target,
// which reads every .cpp file under src/ and tests/ with Windows flags.
#if defined(__linux__)
#include "app/linux/settings_rules.hpp"

#include "platform/linux/settings_file.hpp"
#include "telemetry/linux/discovery.hpp"

#include <algorithm>
#include <format>
#include <iterator>
#include <utility>

namespace loadbar::linux_os {
Choices device_choices(std::span<const Device> devices, const std::wstring &preference,
                       bool visible) {
    const auto colliding = [&](std::wstring_view id) {
        return std::ranges::count(devices, id, &Device::id) > 1;
    };
    const bool ambiguous = std::ranges::any_of(
        devices, [&](const Device &device) { return device.id.empty() || colliding(device.id); });
    Choices result;
    auto &rows = result.rows;
    rows.push_back({{},
                    ambiguous ? L"Automatic — devices with ambiguous identities are unavailable"
                              : L"Automatic — only if unambiguous"});
    rows.push_back({preference, L"Hide"});
    for (const auto &device : devices) {
        if (device.id.empty() || colliding(device.id)) {
            continue;
        }
        if (std::ranges::count(devices, device.label, &Device::label) > 1) {
            const auto earlier = std::ranges::count_if(devices, [&](const Device &peer) {
                return peer.label == device.label && peer.id < device.id;
            });
            rows.push_back({device.id, std::format(L"{} (adapter {})", device.label, earlier + 1)});
        } else {
            rows.push_back({device.id, device.label});
        }
    }
    // Hide is not a device row: a shown family with that identity uses its device row.
    auto found = preference.empty()
                     ? rows.begin()
                     : std::ranges::find(rows.begin() + 2, rows.end(), preference, &Choice::id);
    if (found == rows.end()) {
        rows.push_back({preference, colliding(preference)
                                        ? L"Saved selection — ambiguous identity"
                                        : L"Saved selection — currently disconnected"});
        found = std::prev(rows.end());
    }
    result.selected = visible ? static_cast<std::size_t>(found - rows.begin()) : kHideRow;
    return result;
}

DriveRows drive_rows(std::span<const Device> disks, const HiddenDiskIds &hidden, Status discovery) {
    DriveRows result;
    if (disks.empty()) {
        result.empty = discovery == Status::error ? L"Drive discovery unavailable"
                                                  : L"No physical drives detected";
        return result;
    }
    result.rows.reserve(disks.size());
    for (const auto &disk : disks) {
        result.rows.push_back({disk.id, disk.label, !disk_hidden(hidden, disk.id)});
    }
    return result;
}
bool set_drive_shown(HiddenDiskIds &hidden, const std::wstring &id, bool shown) {
    if (shown) {
        show_disk(hidden, id);
        return true;
    }
    if (hidden.size() >= kMaximumHiddenDisks && !disk_hidden(hidden, id)) {
        return false;
    }
    hide_disk(hidden, id);
    return true;
}

std::wstring status_notice(const Recovery &recovery, bool save_failed, const Settings &settings,
                           const Catalog *catalog) {
    if (recovery.desktop) {
        return L"Desktop placement failed. Change monitor, edge or size and Apply, or Retry "
               L"monitoring.";
    }
    if (recovery.sampling) {
        return recovery.restarting ? L"Monitoring is restarting."
                                   : L"Monitoring stopped. Choose Retry monitoring.";
    }
    if (save_failed) {
        return L"Settings could not be saved. Current values are active for this session.";
    }
    if (catalog != nullptr && settings.network_visible &&
        find_device(catalog->networks, settings.network_id) == nullptr) {
        return L"A GPU or network selection is unavailable. Choose a device in Settings.";
    }
    return {};
}

std::string invalid_settings_text() {
    return std::format("Choose a monitor, GPU, network, edge and alignment. Enter a whole-number "
                       "thickness from {:g}–{:g} DIPs and a whole-number sampling interval from "
                       "250–5000 ms.",
                       kMinimumThicknessDips, kMaximumThicknessDips);
}

Commit commit_settings(Settings &settings, Settings desired, std::span<const DiskReading> disks,
                       const std::optional<Path> &file, const PlaceBar &place) {
    const auto previous = settings;
    Commit result;
    result.placed = desired.edge != previous.edge || desired.thickness != previous.thickness ||
                    desired.cpu_squares != previous.cpu_squares ||
                    desired.always_show_readout != previous.always_show_readout ||
                    desired.gpu_visible != previous.gpu_visible ||
                    desired.network_visible != previous.network_visible ||
                    disk_widget_count(disks, desired) != disk_widget_count(disks, previous);
    if (desired.thickness == previous.thickness) {
        desired.legacy_percent = previous.legacy_percent;
    }
    settings = std::move(desired);
    if (result.placed) {
        if (auto error = place(); !error.empty()) {
            // The old settings come back, and the file keeps them.
            settings = previous;
            result.placement_error = std::move(error);
            result.restore_error = place();
            return result;
        }
    }
    result.applied = true;
    if (!file) {
        result.save_error = "The settings file is not written, because the start could not use it.";
    } else if (const auto written = write_settings(*file, settings); !written) {
        result.save_error = utf8(error_text(written.error()));
    }
    result.collection = collection_changed(previous, settings);
    result.network = previous.network_id != settings.network_id;
    result.tooltips = previous.show_tooltips != settings.show_tooltips;
    return result;
}
} // namespace loadbar::linux_os
#endif
