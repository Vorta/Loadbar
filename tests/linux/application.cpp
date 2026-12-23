// Linux only. The guard leaves an empty translation unit for the Windows clang-tidy target,
// which reads every .cpp file under src/ and tests/ with Windows flags.
#if defined(__linux__)
#include "allocation_failure.hpp"
#include "fixture.hpp"

#include "app/linux/edge_choice.hpp"
#include "app/linux/startup.hpp"
#include "app/linux/worker_link.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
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
bool contains(const std::string &text, const std::string &part) {
    return text.find(part) != std::string::npos;
}
// A delivery of `worker` and `generation` with `cores` processors and one valid RAM value.
Delivery delivery(std::uint64_t worker, std::uint64_t generation, unsigned cores,
                  Clock::time_point time = Clock::time_point(1000s)) {
    Delivery result;
    result.worker_id = worker;
    result.snapshot.generation = generation;
    result.snapshot.timestamp = time;
    for (unsigned index = 0; index < cores; ++index) {
        Processor processor;
        processor.id = {0, index};
        processor.core = index;
        processor.mapped = true;
        result.snapshot.processors.push_back(processor);
    }
    auto &ram = result.snapshot.gauges[static_cast<std::size_t>(Gauge::ram)];
    ram.status = Status::valid;
    ram.value = 42;
    ram.timestamp = time;
    return result;
}
const Metric &gauge_of(const WorkerLink &link, Gauge kind) {
    return link.snapshot().gauges[static_cast<std::size_t>(kind)];
}
Status ram_status(const WorkerLink &link) {
    return gauge_of(link, Gauge::ram).status;
}

void link_tests() {
    const Settings settings;
    WorkerLink link;
    require(link.worker_id() == 1 && link.generation() == 1 && !link.paused() && !link.failed() &&
                link.revision() == 0,
            "A new link expects worker 1 and generation 1");
    require(link.deliver(std::nullopt, settings) == WorkerLink::Update{} &&
                link.deliver(delivery(2, 1, 4), settings) == WorkerLink::Update{} &&
                link.deliver(delivery(1, 2, 4), settings) == WorkerLink::Update{} &&
                link.revision() == 0,
            "No delivery, another worker and another generation change nothing");
    require(link.deliver(delivery(1, 1, 4), settings) == WorkerLink::Update{true, true} &&
                link.snapshot().processors.size() == 4 && link.revision() == 1,
            "The first delivery with processors places the bar again");
    require(link.deliver(delivery(1, 1, 4), settings) == WorkerLink::Update{true, false},
            "The same processors do not place the bar again");
    auto with_disk = delivery(1, 1, 4);
    // No disk shows one widget (the discovery state), so the second disk adds a widget.
    with_disk.snapshot.disks.push_back(DiskReading{L"wwid:eui.0200000000000001", L"Disk 0"});
    with_disk.snapshot.disks.push_back(DiskReading{L"wwid:eui.0200000000000002", L"Disk 1"});
    require(link.deliver(std::move(with_disk), settings) == WorkerLink::Update{true, true},
            "A second disk widget places the bar again");
    auto other_core = delivery(1, 1, 4);
    other_core.snapshot.disks = link.snapshot().disks;
    other_core.snapshot.processors[3].efficiency_class = 1;
    require(link.deliver(std::move(other_core), settings) == WorkerLink::Update{true, true},
            "A new class of a processor places the bar again");
    auto marked = delivery(1, 1, 4);
    marked.snapshot.disks = link.snapshot().disks;
    marked.snapshot.processors[3].efficiency_class = 1;
    marked.snapshot.processors[3].low_power = true;
    require(link.deliver(std::move(marked), settings) == WorkerLink::Update{true, true},
            "A new low-power mark of a processor places the bar again");

    // Suspend and resume, as PrepareForSleep gives them.
    const auto revision = link.revision();
    require(link.set_suspended(true) && link.paused() && link.generation() == 2 &&
                ram_status(link) == Status::warming_up && link.revision() == revision + 1,
            "A suspend pauses, counts the generation and marks the values as warming up");
    require(!link.set_suspended(true) && link.generation() == 2,
            "A second suspend signal changes nothing");
    require(link.deliver(delivery(1, 1, 4), settings) == WorkerLink::Update{},
            "A delivery of the generation before the suspend is not accepted");
    require(link.set_suspended(false) && !link.paused() && link.generation() == 3,
            "A resume counts the generation again");
    require(link.deliver(delivery(1, 3, 4), settings).changed,
            "A delivery after the resume is accepted");

    // The worker fails: the last delivery is accepted, then the values get the error status.
    const auto failed = link.fail(delivery(1, 3, 2), settings);
    require(failed == WorkerLink::Update{true, true} && link.failed() &&
                link.snapshot().processors.size() == 2 && ram_status(link) == Status::error,
            "A failure accepts the last delivery and marks the error");
    require(link.fail(std::nullopt, settings) == WorkerLink::Update{true, false} && link.failed(),
            "A failure with no delivery marks the error");
    require(link.set_suspended(true) && ram_status(link) == Status::error &&
                link.set_suspended(false) && link.generation() == 5,
            "A suspend after a failure keeps the error and counts the generation");
    link.next_worker();
    require(link.worker_id() == 2 && link.generation() == 6 && link.failed(),
            "Retry expects the next worker and generation; the failure stays until it delivers");
    require(link.deliver(delivery(1, 6, 2), settings) == WorkerLink::Update{} && link.failed(),
            "A delivery of the old worker is not accepted after Retry");
    require(link.deliver(delivery(2, 6, 2), settings).changed && !link.failed() &&
                ram_status(link) == Status::valid,
            "The first delivery of the new worker ends the failure");

    // The catalog of the last accepted delivery, and a new configuration of the worker.
    WorkerLink devices;
    require(!devices.catalog(), "A new link has no catalog");
    auto first = delivery(1, 1, 1);
    first.catalog = std::make_shared<const Catalog>();
    const auto *const catalog = first.catalog.get();
    static_cast<void>(devices.deliver(std::move(first), settings));
    static_cast<void>(devices.deliver(delivery(1, 1, 1), settings));
    require(devices.catalog().get() == catalog,
            "A delivery with no catalog keeps the catalog of the last delivery");
    auto ignored = delivery(2, 1, 1);
    ignored.catalog = std::make_shared<const Catalog>();
    static_cast<void>(devices.deliver(std::move(ignored), settings));
    require(devices.catalog().get() == catalog,
            "A delivery that is not accepted does not change the catalog");
    devices.reconfigure();
    require(devices.generation() == 2 && devices.worker_id() == 1 &&
                devices.deliver(delivery(1, 1, 1), settings) == WorkerLink::Update{} &&
                devices.deliver(delivery(1, 2, 1), settings).changed,
            "A new configuration accepts only the deliveries of the new generation");

    // Freshness: a value is stale after three intervals (at least three seconds).
    WorkerLink fresh;
    static_cast<void>(fresh.deliver(delivery(1, 1, 0, Clock::time_point(1000s)), settings));
    const auto before = fresh.revision();
    require(!fresh.expire(Clock::time_point(1002s), settings) && fresh.revision() == before,
            "A new value does not expire");
    require(fresh.expire(Clock::time_point(1004s), settings) && fresh.revision() == before + 1 &&
                ram_status(fresh) == Status::stale,
            "An old value becomes stale");
}

// The time of the next text that changes with no delivery. The RAM value has the time `start`, and
// the first processor has a retained value from 200 ms later.
void refresh_tests() {
    const Settings settings;
    constexpr auto start = Clock::time_point(1000s);
    constexpr auto tick = Clock::duration{1};
    WorkerLink link;
    require(!link.next_refresh(start, settings, true),
            "Before the first delivery, no text changes");
    const auto sample = [&](std::uint64_t generation) {
        auto result = delivery(1, generation, 1, start);
        auto &ram = result.snapshot.gauges[static_cast<std::size_t>(Gauge::ram)];
        ram.retained = ObservedValue{42, start, std::nullopt};
        auto &cpu = result.snapshot.processors[0].utilization;
        cpu.status = Status::error;
        cpu.timestamp = start;
        cpu.retained = ObservedValue{7, start + 200ms, std::nullopt};
        return result;
    };
    static_cast<void>(link.deliver(sample(1), settings));
    require(link.next_refresh(start, settings, false) == start + 3s + tick,
            "With no details, the next change is a stale value");
    require(link.next_refresh(start + 250ms, settings, true) == start + 700ms + tick &&
                link.next_refresh(start + 2900ms, settings, true) == start + 3s + tick,
            "With details, the age of a retained value can change before a value is stale");
    require(link.set_suspended(true) && !link.next_refresh(start, settings, true) &&
                link.set_suspended(false),
            "In a pause, no text changes");
    require(link.deliver(sample(3), settings).changed, "A delivery after the resume");

    static_cast<void>(link.fail(std::nullopt, settings));
    require(!link.next_refresh(start + 1s, settings, false),
            "After a failure of the worker, no value becomes stale");
    // The ages go on: each time of next_refresh gives another text of the age of the RAM or of the
    // processor, and no text changes before that time.
    const auto text = [&](Clock::time_point now) {
        return retention_text(gauge_of(link, Gauge::ram), now) + L'\n' +
               retention_text(link.snapshot().processors[0].utilization, now);
    };
    auto now = start + 1s;
    require(text(now).find(L"1 s old") != std::wstring::npos, "A retained value has the age 1 s");
    for (const auto expected : {1500ms, 1700ms, 2500ms, 2700ms, 3500ms}) {
        const auto next = link.next_refresh(now, settings, true);
        require(next == start + expected + tick,
                "After a failure of the worker, the next age is the next refresh");
        if (!next) {
            return;
        }
        require(text(*next - 1ms) == text(now) && text(*next) != text(now),
                "The age is another text at the time of the refresh, and not before");
        now = *next;
    }
}

// The Linux telemetry has no GPU source and no RAM temperature. A suspend does not prime them.
void unsupported_tests() {
    const Settings settings;
    WorkerLink link;
    auto sample = delivery(1, 1, 1);
    constexpr std::array gpu{Gauge::gpu_3d, Gauge::gpu_decode, Gauge::gpu_memory};
    for (const auto kind : gpu) {
        sample.snapshot.gauges[static_cast<std::size_t>(kind)].detail = L"no GPU data";
    }
    sample.snapshot.gpu_memory_bytes.detail = L"no GPU data";
    static_cast<void>(link.deliver(std::move(sample), settings));
    for (const bool suspended : {true, false}) {
        require(link.set_suspended(suspended) && ram_status(link) == Status::warming_up &&
                    link.snapshot().cpu_temperature.metric.status == Status::warming_up,
                "A suspend and a resume mark the supported readings as warming up");
        for (const auto kind : gpu) {
            require(gauge_of(link, kind).status == Status::unavailable &&
                        gauge_of(link, kind).detail == L"no GPU data",
                    "The GPU gauges stay unavailable, with their reason");
        }
        require(link.snapshot().gpu_memory_bytes.status == Status::unavailable &&
                    link.snapshot().gpu_temperature.metric.status == Status::unavailable &&
                    link.snapshot().ram_temperature.metric.status == Status::unavailable,
                "The other readings with no source stay unavailable");
    }
}

// A delivery with the interfaces "eth-a" (the automatic one) and "eth-b", and with valid rates of
// "eth-a" that have a peak and a retained value.
Delivery network_delivery(std::uint64_t generation) {
    auto result = delivery(1, generation, 1);
    auto catalog = std::make_shared<Catalog>();
    catalog->networks = {Device{.kind = DeviceKind::network, .id = L"eth-a", .label = L"A"},
                         Device{.kind = DeviceKind::network, .id = L"eth-b", .label = L"B"}};
    catalog->networks[0].preferred = true;
    result.catalog = std::move(catalog);
    result.snapshot.network_id = L"eth-a";
    result.snapshot.network_label = L"A";
    for (const auto kind : {Gauge::download, Gauge::upload}) {
        auto &rate = result.snapshot.gauges[static_cast<std::size_t>(kind)];
        rate = Metric{.value = 700,
                      .status = Status::valid,
                      .unit = Unit::bytes_per_second,
                      .timestamp = Clock::time_point(1000s)};
        rate.identity = L"eth-a";
        rate.session_peak = 900;
        rate.retained = ObservedValue{700, Clock::time_point(1000s), 900};
    }
    return result;
}
void select_network_tests() {
    const Settings settings;
    WorkerLink link;
    link.select_network(L"eth-b");
    require(link.snapshot().network_id.empty() && link.revision() == 0,
            "Before the first catalog, a selection changes nothing");
    static_cast<void>(link.deliver(network_delivery(1), settings));
    const auto revision = link.revision();
    link.select_network(L"eth-a");
    require(link.revision() == revision && gauge_of(link, Gauge::download).value == 700,
            "The automatic interface selected by its identity keeps its rates");
    // True when the rates belong to `id` and show nothing of the old interface.
    const auto rates_of = [&](const WorkerLink &state, std::wstring_view id, Status status) {
        return std::ranges::all_of(std::array{Gauge::download, Gauge::upload}, [&](Gauge kind) {
            const auto &rate = gauge_of(state, kind);
            return rate.identity == id && rate.status == status && rate.value == 0 &&
                   !rate.session_peak && !rate.retained && rate.unit == Unit::bytes_per_second;
        });
    };
    link.select_network(L"eth-b");
    require(rates_of(link, L"eth-b", Status::warming_up) &&
                link.snapshot().network_id == L"eth-b" && link.snapshot().network_label == L"B" &&
                link.revision() == revision + 1 && ram_status(link) == Status::valid,
            "Another interface has no value of the old interface; the other readings stay");
    link.select_network(L"");
    require(rates_of(link, L"eth-a", Status::warming_up) && link.snapshot().network_label == L"A",
            "The automatic selection gives the preferred interface");
    link.select_network(L"eth-c");
    require(rates_of(link, L"", Status::unavailable) && link.snapshot().network_id.empty() &&
                link.snapshot().network_label == Snapshot{}.network_label,
            "An interface that the catalog does not have gives unavailable rates");
    link.reconfigure();
    require(link.deliver(network_delivery(1), settings) == WorkerLink::Update{} &&
                link.deliver(network_delivery(2), settings).changed &&
                gauge_of(link, Gauge::download).value == 700,
            "Only a delivery of the new configuration gives rates again");
    static_cast<void>(link.fail(std::nullopt, settings));
    link.select_network(L"eth-b");
    require(rates_of(link, L"eth-b", Status::error),
            "After a failure of the worker, the new interface has the error");
}

void text_scale_tests() {
    require(text_scale(96) == 1.0F && text_scale(120) == 1.25F && text_scale(192) == 2.0F,
            "The text scale is the resolution divided by 96");
    require(text_scale(48) == 1.0F && text_scale(288) == 2.25F,
            "The text scale is limited to 1 to 2.25");
    require(text_scale(-1) == 1.0F && text_scale(0) == 1.0F &&
                text_scale(std::numeric_limits<double>::quiet_NaN()) == 1.0F &&
                text_scale(std::numeric_limits<double>::infinity()) == 1.0F,
            "No resolution gives the text scale 1");
}

void lock_step_tests() {
    const auto path_error = lock_path_step(Error{L"Find the lock file", 0});
    require(path_error.exit == 1 && contains(path_error.message, "Cannot start") &&
                contains(path_error.message, "Find the lock file"),
            "No lock path is a start error");
    const Tree tree("start-lock");
    const auto path = tree.root() / "loadbar.lock";
    const auto first = acquire_instance(path);
    require(first && first->has_value(), "The test gets the lock");
    const auto mine = lock_step(first, path);
    require(!mine.exit && mine.message.empty(), "The lock of this process continues the start");
    const auto second = acquire_instance(path);
    const auto other = lock_step(second, path);
    require(other.exit == 0 && contains(other.message, "runs already") &&
                contains(other.message, path.native()),
            "A lock of another holder ends the start with exit 0 and a note");
    const Result<std::optional<InstanceLock>> error =
        std::unexpected(Error{L"Open the lock file", 13});
    const auto failed = lock_step(error, path);
    require(failed.exit == 1 && contains(failed.message, "Open the lock file"),
            "A lock error is a start error");
}

void settings_step_tests() {
    const Tree tree("start-settings");
    const auto path = tree.root() / "config" / "loadbar" / "settings";
    const auto created = start_settings(path);
    require(created.settings == first_settings() && created.message.empty() &&
                fs::is_regular_file(path) && created.file == path,
            "A missing settings file gets the first settings, with no message, and the menu can "
            "write it");
    auto changed = first_settings();
    changed.edge = Edge::left;
    require(write_settings(path, changed).has_value(), "Write the settings file");
    const auto read = start_settings(path);
    require(read.settings == changed && read.message.empty() && read.file == path,
            "A settings file gives its settings, with no message, and the menu can write it");
    tree.write("config/loadbar/settings", "not settings");
    const auto damaged = start_settings(path);
    require(damaged.settings == first_settings() &&
                contains(damaged.message, "Cannot use the settings file") &&
                contains(damaged.message, path.native()) && file_text(path) == "not settings" &&
                !damaged.file,
            "A damaged file gives the first settings and a message that names the file; the "
            "file stays, and the menu never writes it");
    const auto no_path = start_settings(std::unexpected(Error{L"Find the settings folder", 0}));
    require(no_path.settings == first_settings() &&
                contains(no_path.message, "Find the settings folder") && !no_path.file,
            "No settings path gives the first settings and a message");
}

// A placement of the bar for choose_edge: it records the edge of each call and gives the next
// text of `errors` (an empty text is a good placement, and a good placement after the list).
struct FakePlace {
    const Settings &settings;
    std::vector<std::string> errors;
    std::vector<Edge> edges;

    std::string operator()() {
        edges.push_back(settings.edge);
        return edges.size() <= errors.size() ? errors[edges.size() - 1] : std::string{};
    }
};

void choose_edge_tests() {
    const Tree tree("choose-edge");
    const auto path = tree.root() / "config" / "loadbar" / "settings";
    auto settings = first_settings();
    settings.edge = Edge::right;
    require(write_settings(path, settings).has_value(), "Write the settings file");
    const auto stored = [&] { return read_settings(path).value_or(Settings{}); };
    // A new FakePlace for each choice, with the errors of its placements.
    const auto choose = [&](Edge edge, const std::optional<Path> &file, FakePlace &place) {
        return choose_edge(settings, edge, file, [&] { return place(); });
    };

    FakePlace good{settings, {}, {}};
    const auto placed = choose(Edge::top, path, good);
    require(placed.placement == EdgePlacement::placed && placed.message.empty() &&
                !placed.unsaved && settings.edge == Edge::top &&
                good.edges == std::vector{Edge::top} && stored() == settings,
            "The bar goes on the new edge, and the new edge goes into the settings file");
    tree.remove("config/loadbar/settings");
    FakePlace unused{settings, {}, {}};
    const auto same = choose(Edge::top, path, unused);
    require(same.placement == EdgePlacement::same && same.message.empty() && !same.unsaved &&
                unused.edges.empty() && stored() == settings,
            "A selection of the edge of the settings does not place the bar and writes the file "
            "again, as on Windows");

    tree.remove("config/loadbar/settings");
    FakePlace no_space{settings, {"Place the bar: no space"}, {}};
    const auto restored = choose(Edge::left, path, no_space);
    require(restored.placement == EdgePlacement::restored && !restored.unsaved &&
                settings.edge == Edge::top &&
                no_space.edges == std::vector{Edge::left, Edge::top} &&
                contains(restored.message, "Place the bar: no space") &&
                contains(restored.message, "not applied") && restored.error.empty() &&
                !fs::exists(path),
            "After a failed placement on the new edge the bar goes on the old edge again, a "
            "message says so, and the file is not written");
    FakePlace neither{settings, {"first error", "second error"}, {}};
    const auto hidden = choose(Edge::bottom, path, neither);
    require(hidden.placement == EdgePlacement::hidden && settings.edge == Edge::top &&
                neither.edges == std::vector{Edge::bottom, Edge::top} &&
                contains(hidden.message, "first error") &&
                contains(hidden.message, "not applied") && hidden.error == "second error" &&
                !fs::exists(path),
            "When the old edge fails too, the settings keep the old edge, the bar is hidden with "
            "the second error, and the file is not written");

    tree.write("config/loadbar/settings", "not settings");
    FakePlace foreign_place{settings, {}, {}};
    const auto foreign = choose(Edge::bottom, std::nullopt, foreign_place);
    require(foreign.placement == EdgePlacement::placed && foreign.unsaved &&
                contains(foreign.message, "start could not use it") &&
                contains(foreign.message, "until Loadbar stops") &&
                file_text(path) == "not settings",
            "With no path the file keeps its text, and the new edge holds until Loadbar stops");
    FakePlace foreign_same{settings, {}, {}};
    FakePlace foreign_failed{settings, {"no space"}, {}};
    const auto unwritten = choose(Edge::bottom, std::nullopt, foreign_same);
    require(unwritten.message.empty() && unwritten.unsaved &&
                choose(Edge::left, std::nullopt, foreign_failed).message ==
                    "no space. The new edge is not applied: Loadbar keeps the old edge and does "
                    "not write the settings file." &&
                settings.edge == Edge::bottom && file_text(path) == "not settings",
            "With no path a selection of the same edge gives no message and is not saved, and a "
            "failed placement gives its message");

    // A folder of the path is a file, so the write fails.
    tree.write("blocked", "a file");
    const auto blocked = tree.root() / "blocked" / "settings";
    FakePlace blocked_place{settings, {}, {}};
    const auto error = choose(Edge::left, blocked, blocked_place);
    require(error.placement == EdgePlacement::placed && error.unsaved &&
                contains(error.message, "Cannot write the settings file") &&
                contains(error.message, "until Loadbar stops") &&
                file_text(tree.root() / "blocked") == "a file",
            "A failed write gives a message with the error, and the new edge holds until Loadbar "
            "stops");
}

void font_step_tests() {
    const auto none = font_step(FontStatus{false, {}, L"no monospace font"});
    require(none.exit == 1 && contains(none.message, "no monospace font"),
            "No font at all is a start error");
    const auto fallback = font_step(FontStatus{false, "DejaVu Sans Mono", L"the file is missing"});
    require(!fallback.exit && contains(fallback.message, "DejaVu Sans Mono") &&
                contains(fallback.message, "the file is missing"),
            "The fallback font gives a message, and the start continues");
    const auto application = font_step(FontStatus{true, "Geist Mono", {}});
    require(!application.exit && application.message.empty(), "The application font gives nothing");
}

void font_file_tests() {
    const Tree tree("font-file");
    const auto executable = tree.root() / "prefix" / "bin" / "loadbar";
    const auto build = tree.root() / "prefix" / "bin" / "fonts" / "GeistMono.ttf";
    const auto installed = tree.root() / "prefix" / "share" / "loadbar" / "fonts" / "GeistMono.ttf";
    require(font_file_near(executable) == build, "No font file gives the path next to the program");
    tree.write("prefix/share/loadbar/fonts/GeistMono.ttf", "font");
    require(font_file_near(executable) == installed, "The installed font is found");
    tree.folder("prefix/bin/fonts/GeistMono.ttf");
    require(font_file_near(executable) == installed, "A folder is not a font file");
    tree.remove("prefix/bin/fonts/GeistMono.ttf");
    tree.link("prefix/bin/fonts/GeistMono.ttf", "../../share/loadbar/fonts/GeistMono.ttf");
    require(font_file_near(executable) == build, "A link to a regular file counts");
    tree.remove("prefix/bin/fonts/GeistMono.ttf");
    tree.write("prefix/bin/fonts/GeistMono.ttf", "font");
    require(font_file_near(executable) == build, "The font next to the program comes first");
}

void allocation_tests() {
    const Tree tree("start-allocation");
    const auto lock_file = tree.root() / "loadbar.lock";
    const auto lock = acquire_instance(lock_file);
    require(lock && lock->has_value(), "The test gets the lock");
    const auto held = acquire_instance(lock_file);
    sweep("lock_step", [&] { return lock_step(held, lock_file).exit == 0; }, [](bool, Ending) {});

    const auto path = tree.root() / "settings";
    auto stored = first_settings();
    stored.edge = Edge::bottom;
    require(write_settings(path, stored).has_value(), "Write the settings file");
    const auto text = file_text(path);
    std::optional<StartSettings> result;
    sweep(
        "start_settings",
        [&] {
            result.emplace(start_settings(path));
            return result->message.empty();
        },
        [&](bool, Ending ending) {
            require(ending == Ending::exception ||
                        (ending == Ending::success ? result->settings == stored
                                                   : result->settings == first_settings()),
                    "start_settings gives the file or the first settings with a message");
            require(file_text(path) == text, "start_settings does not change a good file");
            result.reset();
        });

    auto run = stored;
    EdgeChoice choice;
    sweep(
        "choose_edge",
        [&] {
            run = stored;
            choice = choose_edge(run, Edge::left, path, [] { return std::string{}; });
            return choice.message.empty();
        },
        [&](bool, Ending ending) {
            auto selected = stored;
            selected.edge = Edge::left;
            const auto read = read_settings(path);
            require(read && (*read == selected || (ending != Ending::success && *read == stored)),
                    "choose_edge writes the new edge, or the file keeps its settings");
            require(ending != Ending::error || contains(choice.message, "Cannot write"),
                    "A failed write of choose_edge gives its message");
            require(write_settings(path, stored).has_value(), "Write the settings file again");
            choice = {};
        });
    sweep(
        "choose_edge after a failed placement",
        [&] {
            run = stored;
            FakePlace place{run, {"Place the bar: no space"}, {}};
            choice = choose_edge(run, Edge::left, path, [&] { return place(); });
            return choice.placement == EdgePlacement::restored;
        },
        [&](bool, Ending ending) {
            require(ending == Ending::exception || run == stored,
                    "A failed placement gives the old edge back");
            require(file_text(path) == text, "A failed placement does not write the file");
            choice = {};
        });

    sweep(
        "font_step",
        [&] { return !font_step(FontStatus{false, "monospace", L"the file is missing"}).exit; },
        [](bool, Ending) {});

    tree.write("bin/fonts/GeistMono.ttf", "font");
    sweep(
        "font_file_near",
        [&] {
            return font_file_near(tree.root() / "bin" / "loadbar").filename() == "GeistMono.ttf";
        },
        [](bool, Ending) {});

    const Settings settings;
    std::optional<WorkerLink> link;
    std::optional<WorkerLink::Update> update;
    sweep(
        "WorkerLink::fail",
        [&] {
            link.emplace();
            update = link->fail(delivery(1, 1, 4), settings);
            return update->changed;
        },
        [&](bool, Ending ending) {
            require(ending != Ending::success ||
                        (link->failed() && ram_status(*link) == Status::error),
                    "A good fail marks the error");
            link.reset();
            update.reset();
        });
    sweep(
        "WorkerLink::select_network",
        [&] {
            link.emplace();
            static_cast<void>(link->deliver(network_delivery(1), settings));
            link->select_network(L"eth-b");
            return true;
        },
        [&](bool, Ending ending) {
            require(ending != Ending::success || link->snapshot().network_id == L"eth-b",
                    "A good selection gives the new interface");
            link.reset();
        });
    sweep(
        "WorkerLink::set_suspended",
        [&] {
            link.emplace();
            static_cast<void>(link->deliver(delivery(1, 1, 4), settings));
            return link->set_suspended(true);
        },
        [&](bool, Ending ending) {
            require(ending != Ending::success || ram_status(*link) == Status::warming_up,
                    "A good suspend marks the values as warming up");
            link.reset();
        });
}
} // namespace

void run_linux_application_tests() {
    link_tests();
    refresh_tests();
    unsupported_tests();
    select_network_tests();
    text_scale_tests();
    lock_step_tests();
    settings_step_tests();
    choose_edge_tests();
    font_step_tests();
    font_file_tests();
    allocation_tests();
}
#endif
