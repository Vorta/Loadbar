// Linux only. The guard leaves an empty translation unit for the Windows clang-tidy target,
// which reads every .cpp file under src/ and tests/ with Windows flags.
#if defined(__linux__)
#include "allocation_failure.hpp"
#include "fixture.hpp"

#include "app/linux/readings.hpp"
#include "app/linux/settings_rules.hpp"
#include "platform/linux/settings_file.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace loadbar;
using namespace loadbar::linux_os;
using loadbar::linux_test::Ending;
using loadbar::linux_test::require;
using loadbar::linux_test::sweep;
using loadbar::linux_test::Tree;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

std::string file_text(const fs::path &path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), {}};
}
Device network(std::wstring id, std::wstring label, bool preferred = false) {
    Device device;
    device.kind = DeviceKind::network;
    device.id = std::move(id);
    device.label = std::move(label);
    device.preferred = preferred;
    return device;
}
Device disk(std::wstring id, std::wstring label) {
    Device device;
    device.kind = DeviceKind::disk;
    device.id = std::move(id);
    device.label = std::move(label);
    return device;
}
std::vector<std::wstring> labels(const Choices &choices) {
    std::vector<std::wstring> result;
    for (const auto &row : choices.rows) {
        result.push_back(row.label);
    }
    return result;
}
std::vector<std::wstring> ids(const Choices &choices) {
    std::vector<std::wstring> result;
    for (const auto &row : choices.rows) {
        result.push_back(row.id);
    }
    return result;
}
const std::wstring kAutomatic = L"Automatic — only if unambiguous";
const std::wstring kAmbiguous = L"Automatic — devices with ambiguous identities are unavailable";

void device_choice_tests() {
    const auto none = device_choices({}, L"", true);
    require(labels(none) == std::vector<std::wstring>{kAutomatic, L"Hide"} && none.selected == 0,
            "No device gives Automatic and Hide, and Automatic is selected");
    require(device_choices({}, L"", false).selected == kHideRow, "A hidden family selects Hide");

    const std::vector devices{network(L"net:b", L"Wired"), network(L"net:a", L"Wireless", true)};
    const auto automatic = device_choices(devices, L"", true);
    require(labels(automatic) ==
                    std::vector<std::wstring>{kAutomatic, L"Hide", L"Wired", L"Wireless"} &&
                ids(automatic) == std::vector<std::wstring>{L"", L"", L"net:b", L"net:a"} &&
                automatic.selected == 0,
            "Each device gets a row in the order of the catalog");
    const auto chosen = device_choices(devices, L"net:a", true);
    require(chosen.selected == 3 && chosen.rows[kHideRow].id == L"net:a",
            "A saved device selects its row, and Hide keeps its identity");
    const auto hidden = device_choices(devices, L"net:a", false);
    require(hidden.selected == kHideRow && hidden.rows.size() == 4 &&
                hidden.rows[kHideRow].id == L"net:a",
            "A hidden saved device selects Hide and keeps the identity of the device");

    const std::vector same_label{network(L"net:c", L"Port"), network(L"net:a", L"Port"),
                                 network(L"net:b", L"Other")};
    require(labels(device_choices(same_label, L"", true)) ==
                std::vector<std::wstring>{kAutomatic, L"Hide", L"Port (adapter 2)",
                                          L"Port (adapter 1)", L"Other"},
            "Devices with the same label get the adapter number in the order of their identities");

    const std::vector colliding{network(L"net:a", L"One"), network(L"net:a", L"Two"),
                                network(L"", L"Three"), network(L"net:b", L"Four")};
    const auto ambiguous = device_choices(colliding, L"net:a", true);
    require(labels(ambiguous) ==
                    std::vector<std::wstring>{kAmbiguous, L"Hide", L"Four",
                                              L"Saved selection — ambiguous identity"} &&
                ambiguous.selected == 3,
            "Devices with no identity or with the same identity get no row, and a saved "
            "identity of two devices gets the ambiguous row");
    const auto gone = device_choices(devices, L"net:z", true);
    require(gone.rows.back() == Choice{L"net:z", L"Saved selection — currently disconnected"} &&
                gone.selected == gone.rows.size() - 1,
            "A saved device that is not in the catalog gets the disconnected row");
    const auto gone_hidden = device_choices(devices, L"net:z", false);
    require(gone_hidden.rows.size() == 5 && gone_hidden.selected == kHideRow,
            "A hidden saved device that is not in the catalog keeps its row and selects Hide");
}

void drive_tests() {
    const std::vector disks{disk(L"disk:a", L"Disk A"), disk(L"disk:b", L"Disk B")};
    const auto rows = drive_rows(disks, HiddenDiskIds{L"disk:b"}, Status::valid);
    const std::vector<DriveRow> expected{{L"disk:a", L"Disk A", true},
                                         {L"disk:b", L"Disk B", false}};
    require(rows.rows == expected && rows.empty.empty(),
            "Each disk gets a row, and a hidden disk is not checked");
    const auto failed = drive_rows({}, {}, Status::error);
    require(failed.rows.empty() && failed.empty == L"Drive discovery unavailable",
            "A failed discovery with no disk gives its text");
    require(drive_rows({}, {}, Status::valid).empty == L"No physical drives detected",
            "No disk gives its text");

    HiddenDiskIds hidden;
    require(set_drive_shown(hidden, L"disk:b", false) &&
                set_drive_shown(hidden, L"disk:a", false) &&
                hidden == HiddenDiskIds{L"disk:a", L"disk:b"},
            "A cleared check box hides the disk");
    require(set_drive_shown(hidden, L"disk:a", true) && hidden == HiddenDiskIds{L"disk:b"},
            "A set check box shows the disk");
    HiddenDiskIds full;
    for (std::size_t index = 0; index < kMaximumHiddenDisks; ++index) {
        full.push_back(std::format(L"disk:{:04}", index));
    }
    std::ranges::sort(full);
    const auto before = full;
    require(!set_drive_shown(full, L"disk:new", false) && full == before,
            "At the limit of hidden disks a new disk stays shown");
    require(set_drive_shown(full, L"disk:0001", false) && full == before,
            "At the limit a hidden disk can stay hidden");
    require(set_drive_shown(full, L"disk:0001", true) && full.size() == before.size() - 1,
            "At the limit a disk can show again");
}

void status_tests() {
    require(!Recovery{}.needed() && !Recovery{}.can_retry(), "No failure needs no Retry");
    require(Recovery{true, false, false}.needed() && Recovery{true, false, false}.can_retry(),
            "A stopped worker needs Retry");
    require(Recovery{true, true, false}.needed() && !Recovery{true, true, false}.can_retry(),
            "Retry waits while a new worker starts");
    require(Recovery{false, false, true}.can_retry() && Recovery{true, true, true}.can_retry(),
            "A hidden bar can always use Retry");

    Settings settings;
    settings.network_id = L"net:z";
    Catalog catalog;
    catalog.networks = {network(L"net:a", L"Wired", true)};
    const auto notice = [&](Recovery recovery, bool save_failed, const Catalog *devices) {
        return status_notice(recovery, save_failed, settings, devices);
    };
    const std::wstring placement = L"Desktop placement failed. Change monitor, edge or size and "
                                   L"Apply, or Retry monitoring.";
    const std::wstring device =
        L"A GPU or network selection is unavailable. Choose a device in Settings.";
    const std::wstring unsaved =
        L"Settings could not be saved. Current values are active for this session.";
    require(notice({true, true, true}, true, &catalog) == placement,
            "A failed placement comes first");
    require(notice({true, true, false}, true, &catalog) == L"Monitoring is restarting." &&
                notice({true, false, false}, true, &catalog) ==
                    L"Monitoring stopped. Choose Retry monitoring.",
            "The worker comes second");
    require(notice({}, true, &catalog) == unsaved, "A failed save comes third");
    require(notice({}, false, &catalog) == device, "A network that is not available comes last");
    require(notice({}, false, nullptr).empty(), "No catalog gives no device text");
    settings.network_visible = false;
    require(notice({}, false, &catalog).empty(), "A hidden network gives no device text");
    settings.network_visible = true;
    settings.network_id.clear();
    require(notice({}, false, &catalog).empty(), "The automatic network is available");
    settings.network_id = L"net:a";
    settings.gpu_visible = true;
    settings.gpu_id = L"gpu:z";
    require(notice({}, false, &catalog).empty(),
            "The GPU gives no device text, because the Linux build has no GPU data");

    require(invalid_settings_text() ==
                "Choose a monitor, GPU, network, edge and alignment. Enter a whole-number "
                "thickness from 40–640 DIPs and a whole-number sampling interval from 250–5000 "
                "ms.",
            "The text for invalid settings is the text of Windows");
}

// A placement for commit_settings: it records the settings of each call and gives the next text
// of `errors` (an empty text is a good placement, and a good placement after the list).
struct FakePlace {
    const Settings &settings;
    std::vector<std::string> errors;
    std::vector<Settings> calls;

    std::string operator()() {
        calls.push_back(settings);
        return calls.size() <= errors.size() ? errors[calls.size() - 1] : std::string{};
    }
};

void commit_tests() {
    const Tree tree("commit-settings");
    const auto path = tree.root() / "config" / "loadbar" / "settings";
    const auto stored = [&] { return read_settings(path).value_or(Settings{}); };
    const std::vector disks{DiskReading{L"disk:a", L"Disk A"}, DiskReading{L"disk:b", L"Disk B"}};
    auto settings = first_settings();
    const auto commit = [&](const Settings &desired, const std::optional<Path> &file,
                            FakePlace &place) {
        return commit_settings(settings, desired, disks, file, [&] { return place(); });
    };

    auto thicker = settings;
    thicker.thickness = 48;
    FakePlace good{settings, {}, {}};
    const auto placed = commit(thicker, path, good);
    require(placed.applied && placed.placed && placed.placement_error.empty() &&
                placed.save_error.empty() && !placed.collection && !placed.tooltips &&
                settings == thicker && good.calls == std::vector{thicker} && stored() == thicker,
            "A new thickness places the bar with the new settings and writes the file");

    for (const auto change : {+[](Settings &value) { value.edge = Edge::left; },
                              +[](Settings &value) { value.cpu_squares = !value.cpu_squares; },
                              +[](Settings &value) { value.always_show_readout = false; },
                              +[](Settings &value) { value.gpu_visible = true; },
                              +[](Settings &value) { value.network_visible = false; },
                              +[](Settings &value) { value.hidden_disks = {L"disk:a"}; }}) {
        auto desired = settings;
        change(desired);
        FakePlace place{settings, {}, {}};
        require(commit(desired, path, place).placed && place.calls.size() == 1 &&
                    settings == desired,
                "Each placement input places the bar");
    }
    settings = thicker;
    for (const auto change : {+[](Settings &value) { value.alignment = Alignment::end; },
                              +[](Settings &value) { value.show_temperatures = false; },
                              +[](Settings &value) { value.show_hover_info = false; },
                              +[](Settings &value) { value.hidden_disks = {L"disk:z"}; }}) {
        auto desired = settings;
        change(desired);
        FakePlace place{settings, {}, {}};
        const auto result = commit(desired, path, place);
        require(result.applied && !result.placed && place.calls.empty() && settings == desired &&
                    stored() == desired,
                "A change that is not a placement input writes the file and does not place the "
                "bar");
    }
    auto slower = settings;
    slower.interval_ms = 2000;
    slower.show_tooltips = false;
    FakePlace flags_place{settings, {}, {}};
    const auto flags = commit(slower, path, flags_place);
    require(flags.collection && flags.tooltips && !flags.placed && !flags.network,
            "A new interval needs a new worker configuration, and the tooltip switch changes");
    auto network = settings;
    network.network_id = L"eth-b";
    require(commit(network, path, flags_place).network &&
                !commit(network, path, flags_place).network,
            "Only a new network interface sets the network mark");

    // A failed placement: the old settings come back and are placed again.
    tree.remove("config/loadbar/settings");
    const auto before = settings;
    auto left = settings;
    left.edge = Edge::left;
    FakePlace no_space{settings, {"Place the bar: no space"}, {}};
    const auto restored = commit(left, path, no_space);
    require(!restored.applied && restored.placement_error == "Place the bar: no space" &&
                restored.restore_error.empty() && settings == before &&
                no_space.calls == std::vector{left, before} && !fs::exists(path),
            "After a failed placement the old settings are placed again and the file is not "
            "written");
    FakePlace neither{settings, {"first error", "second error"}, {}};
    const auto hidden = commit(left, path, neither);
    require(!hidden.applied && hidden.placement_error == "first error" &&
                hidden.restore_error == "second error" && settings == before && !fs::exists(path),
            "When the old settings fail too, the result has the second error");

    // The legacy percentage stays only with the same thickness, as on Windows.
    settings.legacy_percent = 3.5;
    auto same_thickness = settings;
    same_thickness.legacy_percent.reset();
    same_thickness.alignment = Alignment::center;
    FakePlace legacy_place{settings, {}, {}};
    static_cast<void>(commit(same_thickness, path, legacy_place));
    require(settings.legacy_percent == 3.5, "The same thickness keeps the legacy percentage");
    auto new_thickness = settings;
    new_thickness.legacy_percent.reset();
    new_thickness.thickness = 56;
    static_cast<void>(commit(new_thickness, path, legacy_place));
    require(!settings.legacy_percent, "A new thickness ends the legacy percentage");
    // place_dock converts the percentage in the settings of the run.
    settings.legacy_percent = 5;
    auto moved = settings;
    moved.edge = Edge::bottom;
    const auto converted = commit_settings(settings, moved, disks, path, [&] {
        settings.thickness = 64;
        settings.legacy_percent.reset();
        return std::string{};
    });
    moved.thickness = 64;
    moved.legacy_percent.reset();
    require(converted.applied && settings == moved && stored() == moved,
            "The file gets the DIPs of a percentage that the placement converts");

    auto other = settings;
    other.alignment = Alignment::start;
    FakePlace no_file_place{settings, {}, {}};
    tree.write("config/loadbar/settings", "not settings");
    const auto no_file = commit(other, std::nullopt, no_file_place);
    require(no_file.applied && settings == other &&
                no_file.save_error ==
                    "The settings file is not written, because the start could not use it." &&
                file_text(path) == "not settings",
            "With no path the settings apply, the file keeps its text, and the result says so");
    tree.write("blocked", "a file");
    auto blocked_settings = settings;
    blocked_settings.alignment = Alignment::end;
    FakePlace blocked_place{settings, {}, {}};
    const auto blocked =
        commit(blocked_settings, tree.root() / "blocked" / "settings", blocked_place);
    require(blocked.applied && settings == blocked_settings && !blocked.save_error.empty() &&
                file_text(tree.root() / "blocked") == "a file",
            "A failed write applies the settings and gives the error");
}

void readings_tests() {
    const auto now = Clock::time_point(1000s);
    Snapshot snapshot;
    snapshot.timestamp = now;
    for (unsigned index = 0; index < 3; ++index) {
        Processor processor;
        processor.id = {0, index};
        processor.core = index;
        processor.mapped = index != 2;
        snapshot.processors.push_back(processor);
    }
    snapshot.disks = {DiskReading{L"disk:a", L"Disk A"}, DiskReading{L"disk:b", L"Disk B"}};
    auto settings = first_settings();
    settings.hidden_disks = {L"disk:b"};
    const auto rows = readings(snapshot, settings, nullptr, now);
    require(rows.keys.size() == rows.values.size(), "Each row has a key and a value");
    const std::vector<std::wstring> start{L"CPU temperature", L"RAM temperature",
                                          L"Core 0 · G0 LP0", L"Core 1 · G0 LP1",
                                          L"Unmapped · G0 LP2"};
    require(std::ranges::equal(start, rows.keys | std::views::take(start.size())),
            "The temperatures and the processors come first; a hidden GPU has no temperature row");
    const auto row = [&](const Readings &list, std::wstring_view key) {
        const auto found = std::ranges::find(list.keys, key);
        return found == list.keys.end()
                   ? std::wstring(L"(none)")
                   : list.values[static_cast<std::size_t>(found - list.keys.begin())];
    };
    require(row(rows, L"GPU") == L"Hidden — sampling paused" &&
                std::ranges::count(rows.keys, L"GPU") == 1,
            "A hidden GPU gives one row");
    require(row(rows, L"Disk B") == L"Hidden — sampling paused" &&
                row(rows, L"Disk A · Temperature") != L"(none)",
            "A hidden disk gives one row, and a shown disk gives its rows");
    require(std::ranges::find(rows.keys, L"Device discovery") == rows.keys.end(),
            "No catalog gives no discovery row");
    // RAM, the hidden GPU, the two network gauges, the three values and the temperature of
    // Disk A, and the hidden Disk B.
    require(rows.keys.size() == start.size() + 1 + 1 + 2 + 4 + 1,
            "The gauges and the disk rows follow the processors");

    settings.show_temperatures = false;
    settings.network_visible = false;
    settings.gpu_visible = true;
    Catalog catalog;
    catalog.detail = L"Discovery note";
    const auto other = readings(snapshot, settings, &catalog, now);
    require(row(other, L"CPU temperature") == L"Disabled — sampling paused" &&
                row(other, L"GPU temperature") == L"Disabled — sampling paused",
            "Temperatures that are off give their text");
    require(row(other, L"Network") == L"Hidden — sampling paused" &&
                other.keys.back() == L"Device discovery" &&
                other.values.back() == L"Discovery note",
            "A hidden network gives one row, and the detail of the catalog comes last");
    snapshot.disks.clear();
    const auto no_disk = readings(snapshot, first_settings(), nullptr, now);
    require(row(no_disk, std::wstring(L"Physical disk discovery · ") +
                             gauge_name(Gauge::disk_active)) != L"(none)",
            "No disk gives the rows of the disk discovery");
}

void allocation_tests() {
    const std::vector devices{network(L"net:b", L"Port"), network(L"net:a", L"Port")};
    sweep(
        "device_choices", [&] { return device_choices(devices, L"net:z", true).rows.size() == 5; },
        [](bool, Ending) {});
    const std::vector disks{disk(L"disk:a", L"Disk A")};
    sweep(
        "drive_rows", [&] { return drive_rows(disks, {}, Status::valid).rows.size() == 1; },
        [](bool, Ending) {});
    HiddenDiskIds hidden;
    sweep(
        "set_drive_shown", [&] { return set_drive_shown(hidden, L"disk:a", false); },
        [&](bool, Ending ending) {
            require(ending != Ending::success || hidden == HiddenDiskIds{L"disk:a"},
                    "A good set_drive_shown hides the disk");
            hidden.clear();
        });
    Snapshot snapshot;
    snapshot.processors.resize(2);
    sweep(
        "readings", [&] { return !readings(snapshot, first_settings(), nullptr, {}).keys.empty(); },
        [](bool, Ending) {});

    const Tree tree("commit-allocation");
    const auto path = tree.root() / "settings";
    const auto start = first_settings();
    require(write_settings(path, start).has_value(), "Write the settings file");
    auto desired = start;
    desired.thickness = 48;
    auto settings = start;
    Commit result;
    sweep(
        "commit_settings",
        [&] {
            settings = start;
            result = commit_settings(settings, desired, {}, path, [] { return std::string{}; });
            return result.save_error.empty();
        },
        [&](bool, Ending ending) {
            const auto read = read_settings(path);
            require(ending == Ending::exception ||
                        (result.applied && settings == desired &&
                         (ending == Ending::error || (read && *read == desired))),
                    "commit_settings applies the settings, and a good result writes them");
            require(read && (*read == desired || *read == start),
                    "The file has the old or the new settings");
            require(write_settings(path, start).has_value(), "Write the settings file again");
            result = {};
        });
    sweep(
        "commit_settings after a failed placement",
        [&] {
            settings = start;
            FakePlace place{settings, {"no space"}, {}};
            result = commit_settings(settings, desired, {}, path, [&] { return place(); });
            return !result.applied;
        },
        [&](bool, Ending ending) {
            require(ending == Ending::exception || settings == start,
                    "A failed placement gives the old settings back");
            require(read_settings(path).value_or(Settings{}) == start,
                    "A failed placement does not write the file");
            result = {};
        });
}
} // namespace

void run_linux_settings_rules_tests() {
    device_choice_tests();
    drive_tests();
    status_tests();
    commit_tests();
    readings_tests();
    allocation_tests();
}
#endif
