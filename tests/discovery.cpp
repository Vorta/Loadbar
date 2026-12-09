#include "model/layout.hpp"
#include "telemetry/collector.hpp"

#include <pdhmsg.h>
#include <stdexcept>

namespace {
using namespace loadbar;
using namespace std::chrono_literals;
void require(bool value, const char *message) {
    if (!value) {
        throw std::runtime_error(message);
    }
}
void enumeration_tests() {
    int token{};
    unsigned closes{}, reads{};
    DWORD end_error = ERROR_NO_MORE_ITEMS;
    bool open_failure{}, endless{}, read_failure{};
    std::vector<Device> devices{{DeviceKind::disk, L"disk-b", L"Disk 1", 1},
                                {DeviceKind::disk, L"disk-a", L"Disk 0", 0}};
    const DiskDiscoveryApi api{
        [&]() -> HDEVINFO {
            if (open_failure) {
                SetLastError(ERROR_ACCESS_DENIED);
                return INVALID_HANDLE_VALUE;
            }
            return &token;
        },
        [&](HDEVINFO handle, DWORD index, SP_DEVICE_INTERFACE_DATA *data) -> BOOL {
            require(handle == &token && data->cbSize == sizeof(*data), "Sized disk enumeration");
            if (!endless && index >= devices.size()) {
                SetLastError(end_error);
                return FALSE;
            }
            data->Reserved = endless ? 0 : index;
            return TRUE;
        },
        [&](HDEVINFO, SP_DEVICE_INTERFACE_DATA &data) -> Result<Device> {
            ++reads;
            if (read_failure && data.Reserved == 1) {
                return std::unexpected(Error{L"Injected identity failure", ERROR_NOT_READY});
            }
            return devices.at(data.Reserved);
        },
        [&](HDEVINFO handle) {
            require(handle == &token, "Close the owned enumeration handle");
            ++closes;
        }};
    open_failure = true;
    auto found = discover_disks(api);
    require(!found && found.error().code == ERROR_ACCESS_DENIED && closes == 0 && reads == 0,
            "Class-list failure is not successful empty enumeration");
    open_failure = false;
    found = discover_disks(api);
    require(found && found->size() == 2 && (*found)[0].id == L"disk-a" && closes == 1,
            "Completed disk discovery sorts physical numbers and releases its handle");
    end_error = ERROR_GEN_FAILURE;
    found = discover_disks(api);
    require(!found && found.error().code == ERROR_GEN_FAILURE && closes == 2,
            "Unexpected enumeration termination rejects a partial inventory");
    end_error = ERROR_NO_MORE_ITEMS;
    read_failure = true;
    found = discover_disks(api);
    require(!found && found.error().code == ERROR_NOT_READY && closes == 3,
            "Per-device identity failure rejects incomplete inventory and closes it");
    read_failure = false;
    const auto original = devices;
    devices[1] = devices[0];
    found = discover_disks(api);
    require(found && found->size() == 1, "Exact duplicate mappings are deduplicated");
    devices[1].id = L"different-disk";
    require(!discover_disks(api), "Conflicting stable identities on one physical number fail");
    devices[1] = devices[0];
    devices[1].runtime_id = 9;
    require(!discover_disks(api), "One stable identity cannot name two physical numbers");
    devices = original;
    devices[0].id.clear();
    require(!discover_disks(api), "Empty identities fail discovery");
    devices[0].id.assign(1024, L'x');
    require(!discover_disks(api), "Unbounded identities fail discovery");
    devices[0].id = std::wstring(L"bad\0identity", 12);
    require(!discover_disks(api), "Embedded identity terminators fail discovery");
    devices = original;
    endless = true;
    found = discover_disks(api);
    require(!found && found.error().code == ERROR_MORE_DATA,
            "Enumeration bound is an error, never a successfully truncated inventory");
    endless = false;
    devices.clear();
    found = discover_disks(api);
    require(found && found->empty(), "Only completed empty discovery establishes absence");
}
void topology_api_tests() {
    DWORD failure = ERROR_ACCESS_DENIED;
    bool malformed{};
    const CpuTopologyRead read = [&](LOGICAL_PROCESSOR_RELATIONSHIP relationship,
                                     PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX buffer,
                                     PDWORD size) -> BOOL {
        require(relationship == RelationProcessorCore, "Read physical-core relationships");
        if (failure == ERROR_ACCESS_DENIED || (buffer && failure != ERROR_SUCCESS)) {
            SetLastError(failure);
            return FALSE;
        }
        const auto needed = static_cast<DWORD>(sizeof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX));
        if (!buffer) {
            *size = needed;
            SetLastError(ERROR_INSUFFICIENT_BUFFER);
            return FALSE;
        }
        require(*size >= needed, "Topology output buffer was sized first");
        *buffer = {};
        buffer->Size = malformed ? 1 : needed;
        buffer->Relationship = RelationProcessorCore;
        buffer->Processor.GroupCount = 1;
        buffer->Processor.EfficiencyClass = 3;
        buffer->Processor.GroupMask[0] = {3, 2, {}};
        *size = needed;
        return TRUE;
    };
    auto found = discover_processors(read);
    require(!found && found.error().code == ERROR_ACCESS_DENIED,
            "Topology sizing failure is not successful empty discovery");
    failure = ERROR_GEN_FAILURE;
    found = discover_processors(read);
    require(!found && found.error().code == ERROR_GEN_FAILURE,
            "Topology data failure preserves its native error");
    failure = ERROR_SUCCESS;
    found = discover_processors(read);
    require(found && found->size() == 2 && (*found)[0].id == ProcessorId{2, 0} &&
                (*found)[1].id == ProcessorId{2, 1} && (*found)[0].core == (*found)[1].core,
            "Successful topology preserves group identity and physical siblings");
    malformed = true;
    require(!discover_processors(read), "Malformed topology never commits a partial inventory");
}
} // namespace

namespace loadbar {
struct CollectorDiscoveryTests {
    static PDH_STATUS WINAPI read_pdh_fixture(PDH_HCOUNTER counter, DWORD format, DWORD *size,
                                              DWORD *count, PDH_FMT_COUNTERVALUE_ITEM_W *buffer) {
        auto &fixture = *static_cast<PdhArrayFixture *>(counter);
        ++fixture.calls;
        const auto required =
            static_cast<DWORD>(sizeof(PDH_FMT_COUNTERVALUE_ITEM_W)) * fixture.rows;
        if (format != (PDH_FMT_DOUBLE | PDH_FMT_NOCAP100)) {
            return PDH_INVALID_ARGUMENT;
        }
        if (!buffer) {
            ++fixture.probes;
            *size = required;
            return PDH_MORE_DATA;
        }
        if (*size < required || fixture.always_small) {
            *size = 1; // The returned size is undefined in this error case.
            return fixture.old_api ? PDH_INVALID_ARGUMENT : PDH_MORE_DATA;
        }
        *size = fixture.invalid_size ? 1 : required;
        *count = fixture.rows;
        for (DWORD i = 0; i < fixture.rows; ++i) {
            // The test name pointer outlives the source buffer.
            buffer[i].szName = fixture.name;
            buffer[i].FmtValue.CStatus = PDH_CSTATUS_VALID_DATA;
            buffer[i].FmtValue.doubleValue = 15;
        }
        return ERROR_SUCCESS;
    }

    struct PdhArrayFixture {
        DWORD rows{1};
        unsigned calls{}, probes{};
        bool old_api{}, always_small{}, invalid_size{};
        wchar_t name[4]{L"0,0"};
    };

    static inline thread_local Clock::time_point observation_clock{};

    static Clock::time_point observation_now() noexcept {
        return observation_clock;
    }

    static PDH_STATUS WINAPI collect_pdh_fixture(PDH_HQUERY) {
        observation_clock += 700ms;
        return ERROR_SUCCESS;
    }

    static BOOL WINAPI read_ram_fixture(MEMORYSTATUSEX *memory) {
        if (memory->dwLength != sizeof(*memory)) {
            SetLastError(ERROR_INVALID_PARAMETER);
            return FALSE;
        }
        observation_clock += 350ms;
        memory->ullTotalPhys = 1024;
        memory->ullAvailPhys = 256;
        return TRUE;
    }

    static void counter_observation_timing() {
        PdhArrayFixture fixture;
        PdhQuery query;
        query.query_ = &fixture;
        // Never close the borrowed fake handle through PDH, even if an assertion fails.
        struct ClearFakeHandle {
            PDH_HQUERY &handle;
            ~ClearFakeHandle() {
                handle = nullptr;
            }
        } clear{query.query_};
        query.counters_.push_back(&fixture);
        query.previous_instances_.emplace_back();
        observation_clock = Clock::time_point{};
        std::vector<CounterItem> values;
        const auto collect = [&] {
            return query.collect(collect_pdh_fixture, observation_now) &&
                   query.array(0, Unit::percent, values, read_pdh_fixture);
        };
        require(collect() && values.front().metric.status == Status::warming_up,
                "Timing fixture primes its query/instance");
        observation_clock += 500ms;
        require(collect(), "A second PDH collection succeeds");
        const auto observed = values.front().metric;
        require(observed.status == Status::valid && observed.value == 15 &&
                    observed.timestamp == Clock::time_point{} + 1900ms &&
                    observed.interval == 1200ms,
                "PDH timestamp and interval are from actual query completion, not cycle start");
        Snapshot snapshot;
        snapshot.timestamp = Clock::time_point{};
        CpuSamples processors;
        processors.apply(snapshot.processors, values, snapshot.timestamp);
        require(snapshot.processors.front().utilization.timestamp == observed.timestamp &&
                    snapshot.processors.front().utilization.interval == observed.interval,
                "CPU mapping preserves PDH observation time");
        const Device drive{.kind = DeviceKind::disk, .id = L"timestamp-drive"};
        values.front().name = L"0 C:";
        values.front().metric.unit = Unit::bytes_per_second;
        const auto drive_read = disk_counter(values, drive, snapshot.timestamp);
        require(drive_read.identity == drive.id && drive_read.timestamp == observed.timestamp &&
                    drive_read.interval == observed.interval && drive_read.value == observed.value,
                "Native disk rate and timing survive identity mapping without scaling");

        collect_physical_memory(snapshot, read_ram_fixture, observation_now);
        const auto &ram = snapshot.gauges[std::to_underlying(Gauge::ram)];
        require(ram.status == Status::valid && ram.value == 75 &&
                    ram.timestamp == Clock::time_point{} + 2250ms &&
                    snapshot.ram_used_bytes.timestamp == ram.timestamp &&
                    snapshot.ram_used_bytes.value == 768,
                "RAM capacity and percent share the actual read observation time");

        const Device gpu{.kind = DeviceKind::gpu,
                         .id = L"timestamp-gpu",
                         .runtime_id = 42,
                         .capacity = 100,
                         .memory_scope_known = true};
        const DiskCounterRead engines = [&] {
            return std::vector<std::vector<CounterItem>>{
                {{L"pid_1_luid_0x0_0x2a_phys_0_eng_0_engtype_3D", observed},
                 {L"pid_1_luid_0x0_0x2a_phys_0_eng_1_engtype_VideoDecode", observed}}};
        };
        const DiskCounterRead memory = [&] {
            auto bytes = observed;
            bytes.unit = Unit::bytes;
            bytes.timestamp += 500ms;
            return std::vector<std::vector<CounterItem>>{{{L"luid_0x0_0x2a_phys_0", bytes}}};
        };
        const DiskCounterRead shared = []() -> Result<std::vector<std::vector<CounterItem>>> {
            throw std::runtime_error("Dedicated observation should use its existing binding");
        };
        collect_gpu_readings(snapshot, gpu, snapshot.timestamp, engines, memory, shared);
        const auto &gpu_engine = snapshot.gauges[std::to_underlying(Gauge::gpu_3d)];
        const auto &gpu_decode = snapshot.gauges[std::to_underlying(Gauge::gpu_decode)];
        const auto &gpu_memory = snapshot.gauges[std::to_underlying(Gauge::gpu_memory)];
        require(gpu_engine.status == Status::valid && gpu_engine.value == observed.value &&
                    gpu_engine.timestamp == observed.timestamp &&
                    gpu_decode.timestamp == observed.timestamp &&
                    gpu_engine.interval == observed.interval &&
                    gpu_memory.status == Status::valid && gpu_memory.value == 15 &&
                    gpu_memory.timestamp == observed.timestamp + 500ms &&
                    gpu_memory.interval == observed.interval &&
                    snapshot.gpu_memory_bytes.timestamp == gpu_memory.timestamp,
                "GPU engine and memory queries keep independent times and native values");
    }

    static void reuse_pdh_buffer() {
        PdhArrayFixture fixture;
        PdhQuery query;
        query.counters_.push_back(&fixture);
        query.previous_instances_.emplace_back();
        query.samples_ = 2;
        query.now_ = Clock::time_point{} + 2s;
        query.previous_ = query.now_ - 1s;
        std::vector<CounterItem> values;
        const auto read = [&] { return query.array(0, Unit::percent, values, read_pdh_fixture); };
        require(read() && fixture.calls == 2 && fixture.probes == 1 && values.size() == 1 &&
                    values.front().metric.status == Status::warming_up,
                "The first PDH array needs one sizing probe and one read");
        require(read() && fixture.calls == 3 && fixture.probes == 1 &&
                    values.front().metric.status == Status::valid,
                "A warm PDH buffer needs one read and preserves priming");
        fixture.rows = 2;
        fixture.old_api = true;
        require(read() && fixture.calls == 6 && fixture.probes == 2 && values.size() == 2,
                "An undersized read starts a new zero-size probe and ignores its error size");
        fixture.rows = 1;
        require(read() && fixture.calls == 7 && fixture.probes == 2 && values.size() == 1,
                "A smaller array reuses the allocated buffer and trusts actual returned bytes");
        fixture.invalid_size = true;
        const auto invalid = read();
        require(!invalid && invalid.error().code == ERROR_INVALID_DATA &&
                    query.previous_instances_[0].size() == 0,
                "Malformed returned byte counts cannot read previous buffer contents");
        fixture.always_small = true;
        const auto race = read();
        require(!race && race.error().code == ERROR_RETRY && fixture.calls == 13 &&
                    fixture.probes == 4,
                "Repeated buffer races are handled with bounded attempts");
    }

    static void counter_backoff() {
        CounterSource source({}, Unit::percent);
        source.open_ = true;
        const auto now = Clock::time_point{} + 10s;
        observation_clock = now;
        const auto failed = source.sample(observation_now);
        require(!failed && failed.error().code == ERROR_INVALID_HANDLE && !source.open_ &&
                    source.retry_ == now + 1s && source.delay_ == 2,
                "A failed collection invalidates the query and starts backoff");
        observation_clock += 500ms;
        const auto held = source.sample(observation_now);
        require(!held && held.error().operation == failed.error().operation &&
                    held.error().code == failed.error().code && source.retry_ == now + 1s,
                "The next poll returns the original failure without reopening early");
    }

    static void temperature_coalescing() {
        SessionPeaks peaks;
        DeviceInventory disks;
        CpuSamples processors;
        TemperatureCadence cadence;
        DisplayContinuity continuity;
        Latest<Delivery> deliveries;
        Settings settings;
        // Start paused so this exercises real worker configuration without hardware reads.
        SamplingWorker worker(nullptr, WM_APP, deliveries, peaks, continuity, disks, processors,
                              cadence, settings, 1, 1, true);
        settings.show_temperatures = false;
        worker.configure(settings, true, false);
        settings.show_temperatures = true;
        worker.configure(settings, true, false);
        {
            std::lock_guard lock(worker.mutex_);
            require(worker.settings_.show_temperatures && worker.temperature_generation_ == 3 &&
                        worker.generation_ == 3,
                    "Coalesced off/on keeps a temperature reset even with unchanged final state");
            require(worker.reset_generation_ == 1 && worker.gpu_generation_ == 1 &&
                        worker.network_generation_ == 1,
                    "Temperature transitions cannot reset unrelated worker families");
        }
        settings.show_hover_info = false;
        worker.configure(settings, true, false);
        {
            std::lock_guard lock(worker.mutex_);
            require(worker.temperature_generation_ == 3,
                    "Unrelated presentation changes preserve temperature bindings");
        }
        worker.stop();
    }

    static void drive_visibility() {
        SessionPeaks peaks;
        DeviceInventory inventory;
        CpuSamples processors;
        TemperatureCadence cadence;
        DisplayContinuity continuity;
        Discovery next;
        next.catalog.disks = {{DeviceKind::disk, L"a", L"Disk A", 0},
                              {DeviceKind::disk, L"b", L"Disk B", 1}};
        Collector collector(inventory, processors, cadence, [&] { return next; });
        Settings settings;
        collector.configure(settings);
        auto now = Clock::time_point{} + 1s;
        double rate = 100;
        unsigned io_calls{}, idle_calls{};
        const DiskCounterRead io = [&] {
            ++io_calls;
            Metric value{rate, Status::valid, Unit::bytes_per_second, now, 1s, {}};
            return std::vector<std::vector<CounterItem>>{{{L"0 C:", value}, {L"1 D:", value}},
                                                         {{L"0 C:", value}, {L"1 D:", value}}};
        };
        const DiskCounterRead idle = [&] {
            ++idle_calls;
            Metric value{25, Status::valid, Unit::percent, now, 1s, {}};
            return std::vector<std::vector<CounterItem>>{{{L"0 C:", value}, {L"1 D:", value}}};
        };
        Snapshot snapshot;
        const auto sample = [&] {
            collect_disk_readings(snapshot, collector.catalog().disks, now, io, idle, nullptr,
                                  settings.hidden_disks);
            peaks.observe(snapshot, settings);
            continuity.observe(snapshot, settings);
        };
        sample();
        const auto first = now;
        const auto sentinel = now + 1000s;
        for (auto *source : {&collector.cpu_, &collector.disk_io_, &collector.disk_idle_,
                             &collector.gpu_engines_}) {
            source->retry_ = sentinel;
        }
        hide_disk(settings.hidden_disks, L"a");
        collector.configure(settings, false);
        require(collector.disk_io_.retry_ == sentinel && collector.disk_idle_.retry_ == sentinel,
                "Hiding one disk preserves shared queries for the visible disk");
        now += 1s;
        rate = 10000;
        sample();
        const auto &hidden_read = snapshot.disks[0].read;
        require(
            io_calls == 2 && idle_calls == 2 && snapshot.disks[1].read.value == rate &&
                hidden_read.status == Status::unavailable &&
                hidden_read.unit == Unit::bytes_per_second && hidden_read.identity.empty() &&
                hidden_read.detail.empty() && !hidden_read.session_peak && !hidden_read.retained &&
                snapshot.disks[0].id == L"a",
            "Hidden disk preserves its row without per-metric identity, diagnostics or cache work");
        collector.disk_io_.arrays_.resize(2);
        collector.disk_io_.arrays_[0].resize(100);
        collector.disk_io_.query_.buffer_.resize(4096);
        collector.disk_idle_.arrays_.resize(1);
        collector.disk_idle_.query_.buffer_.resize(4096);
        hide_disk(settings.hidden_disks, L"b");
        collector.configure(settings, false);
        require(collector.disk_io_.retry_ == Clock::time_point{} &&
                    collector.disk_idle_.retry_ == Clock::time_point{} &&
                    collector.cpu_.retry_ == sentinel && collector.gpu_engines_.retry_ == sentinel,
                "Hiding every disk resets only disk queries");
        require(collector.disk_io_.arrays_.capacity() == 0 &&
                    collector.disk_io_.query_.buffer_.capacity() == 0 &&
                    collector.disk_idle_.arrays_.capacity() == 0 &&
                    collector.disk_idle_.query_.buffer_.capacity() == 0,
                "All-hidden disks release raw and copied provider buffers");
        now += 1s;
        sample();
        collector.disk(snapshot, now);
        require(io_calls == 2 && idle_calls == 2 && !collector.disk_io_.open_ &&
                    !collector.disk_idle_.open_,
                "All hidden skips and closes both disk queries");
        next.catalog.disks.push_back({DeviceKind::disk, L"c", L"New drive", 2});
        collector.configure(settings, false);
        require(collector.disk_sampling_ && collector.catalog().disks.size() == 3 &&
                    !disk_hidden(settings.hidden_disks, L"c"),
                "Discovery continues and a new drive automatically resumes shared sampling");
        next.catalog.disks.pop_back();
        collector.configure(settings, false);
        show_disk(settings.hidden_disks, L"a");
        collector.configure(settings, false);
        require(collector.disk_sampling_ && !collector.disk_io_.open_ &&
                    collector.disk_io_.retry_ == Clock::time_point{},
                "Showing a drive reopens from unprimed query state");
        const DiskCounterRead warming = []() -> Result<std::vector<std::vector<CounterItem>>> {
            return std::unexpected(Error{L"Priming", ERROR_NOT_READY});
        };
        collect_disk_readings(snapshot, collector.catalog().disks, now, warming, warming, nullptr,
                              settings.hidden_disks);
        peaks.observe(snapshot, settings);
        continuity.observe(snapshot, settings);
        require(snapshot.disks[0].read.status == Status::warming_up &&
                    presented_metric(snapshot.disks[0].read).value == 100 &&
                    presented_metric(snapshot.disks[0].read).timestamp == first &&
                    snapshot.disks[0].read.session_peak == 100,
                "Query warmup after showing restores pre-hide reading, age and peak");
        now += 1s;
        rate = 20;
        sample();
        require(snapshot.disks[0].read.value == 20 && snapshot.disks[0].read.session_peak == 100 &&
                    !snapshot.disks[1].read.session_peak,
                "Only the resumed device exposes its independent original peak");
        next.disk_error = Error{L"Discovery failed", ERROR_GEN_FAILURE};
        next.catalog.disks.clear();
        collector.configure(settings, false);
        collector.disk(snapshot, now);
        require(snapshot.disks.size() == 2 && snapshot.disks[0].read.status == Status::error &&
                    snapshot.disks[1].read.status == Status::unavailable &&
                    snapshot.disks[1].read.detail.empty(),
                "Discovery failure retains identities and preserves explicit hidden status");
        next.disk_error.reset();
        collector.configure(settings, false);
        next.catalog.disks = {{DeviceKind::disk, L"b", L"Reconnected B", 9}};
        collector.configure(settings, false);
        collector.disk(snapshot, now);
        require(!collector.disk_sampling_ && snapshot.disks[0].id == L"b" &&
                    snapshot.disks[0].read.status == Status::unavailable &&
                    snapshot.disks[0].read.detail.empty(),
                "Stable hidden identity survives reconnect with a different disk number");
        snapshot = {};
        snapshot.disks.push_back({L"b", L"Hidden B"});
        snapshot.disks[0].read = {100, Status::valid, Unit::bytes_per_second, now, 1s, {}};
        require(next_stale_deadline(snapshot, 1000).has_value() &&
                    !next_stale_deadline(snapshot, 1000, settings) &&
                    !expire_snapshot(snapshot, now + 10s, 1000, settings),
                "Hidden disks do not schedule expiry or freshness repaint");
        snapshot.disks[0].read.status = Status::unavailable;
        snapshot.disks[0].read.retained = ObservedValue{100, now};
        require(next_retention_deadline(snapshot, now + 10s, 1000).has_value() &&
                    !next_retention_deadline(snapshot, now + 10s, 1000, settings),
                "Hidden retained disk observations do not schedule age updates");
    }

    static void visibility() {
        SessionPeaks peaks;
        DeviceInventory disks;
        CpuSamples processors;
        TemperatureCadence cadence;
        DisplayContinuity continuity;
        Discovery next;
        next.catalog.gpus = {{DeviceKind::gpu, L"gpu", L"GPU", 10, 1000}};
        constexpr wchar_t nic_id[] = L"{00000001-0000-0000-0000-000000000000}";
        next.catalog.networks = {{DeviceKind::network, nic_id, L"NIC", 20}};
        next.catalog.disks = {{DeviceKind::disk, L"disk", L"Disk", 0}};
        Collector collector(disks, processors, cadence, [&] { return next; });
        Settings settings;
        settings.gpu_id = L"gpu";
        settings.network_id = nic_id;
        collector.configure(settings);
        auto now = Clock::time_point{} + 1s;
        unsigned reads{};
        InterfaceCounters counters{1000, 100, {1, 0, 0, {}}, true};
        collector.network_provider_ = NetworkProvider(
            [&](std::uint64_t luid) -> Result<InterfaceCounters> {
                require(luid == 20, "Sample only selected interface");
                ++reads;
                return counters;
            },
            [&] { return now; });
        Snapshot snapshot;
        collector.network(snapshot, now);
        require(reads == 1 && snapshot.gauges[4].status == Status::warming_up,
                "Network initially primes a real baseline");
        now += 1s;
        counters.received += 200;
        counters.sent += 50;
        collector.network(snapshot, now);
        snapshot.gauges[4].identity = snapshot.gauges[5].identity = nic_id;
        peaks.observe(snapshot);
        continuity.observe(snapshot, settings);
        require(snapshot.gauges[4].value == 200 && snapshot.gauges[4].session_peak == 200,
                "Visible interface establishes its session peak");
        const auto sentinel = now + 1000s;
        for (auto *source :
             {&collector.cpu_, &collector.disk_io_, &collector.disk_idle_, &collector.gpu_engines_,
              &collector.gpu_memory_, &collector.gpu_shared_}) {
            source->retry_ = sentinel;
        }
        for (const bool enabled : {false, true}) {
            settings.show_temperatures = enabled;
            collector.configure(settings, false, false, false, true, DeviceRefresh::keep);
            for (auto *source :
                 {&collector.cpu_, &collector.disk_io_, &collector.disk_idle_,
                  &collector.gpu_engines_, &collector.gpu_memory_, &collector.gpu_shared_}) {
                require(source->retry_ == sentinel,
                        "Temperature switch leaves every utilization/rate counter primed");
            }
            now += 1s;
            counters.received += 20;
            collector.network(snapshot, now);
            snapshot.gauges[4].identity = snapshot.gauges[5].identity = nic_id;
            peaks.observe(snapshot);
            require(snapshot.gauges[4].status == Status::valid && snapshot.gauges[4].value == 20 &&
                        snapshot.gauges[4].session_peak == 200,
                    "Temperature switch preserves the network baseline and session peak");
        }
        const std::vector<CounterItem> gpu_rows{
            {L"pid_1_luid_0x00000000_0x0000000A_phys_0_eng_0_engtype_3D",
             {50, Status::valid, Unit::percent, now, 1s, {}}}};
        collector.gpu_samples_.read(gpu_rows, 10);
        require(collector.gpu_samples_.aggregate(10, L"3D", now).value == 50,
                "GPU scratch fixture establishes valid data");
        for (auto *source :
             {&collector.gpu_engines_, &collector.gpu_memory_, &collector.gpu_shared_}) {
            source->arrays_.push_back(gpu_rows);
            source->query_.buffer_.resize(4096);
            source->reset();
            require(!source->arrays_.empty() && source->query_.buffer_.capacity() >= 4096,
                    "Ordinary reset keeps reusable allocations");
        }
        settings.gpu_visible = false;
        collector.configure(settings, false, false, false, false, DeviceRefresh::keep);
        for (auto *source :
             {&collector.gpu_engines_, &collector.gpu_memory_, &collector.gpu_shared_}) {
            require(source->arrays_.capacity() == 0 && source->query_.buffer_.capacity() == 0,
                    "GPU Hide releases raw and copied counter arrays");
        }
        require(collector.gpu_samples_.cached_names() == 0 &&
                    collector.gpu_samples_.samples_.capacity() == 0 &&
                    collector.gpu_samples_.aggregation_.capacity() == 0,
                "GPU Hide releases parsed identities, sample storage and aggregation workspace");
        now += 1s;
        counters.received += 20;
        collector.network(snapshot, now);
        require(snapshot.gauges[4].status == Status::valid && snapshot.gauges[4].value == 20,
                "GPU hide does not re-prime network baseline");
        settings.network_visible = false;
        collector.configure(settings, false, false, false, false, DeviceRefresh::keep);
        require(collector.cpu_.retry_ == sentinel && collector.disk_io_.retry_ == sentinel &&
                    collector.disk_idle_.retry_ == sentinel &&
                    collector.gpu_engines_.retry_ == Clock::time_point{},
                "Visibility changes reset only their own family, preserving CPU/disk queries");
        // A hidden GPU must not even attempt opening PDH. Open state is observable without
        // hardware.
        const auto before = reads;
        Snapshot hidden;
        for (int tick = 0; tick < 4; ++tick) {
            now += 1s;
            collector.network(hidden, now);
            collector.gpu(hidden, now);
            peaks.observe(hidden, settings);
            continuity.observe(hidden, settings);
        }
        require(reads == before && !collector.gpu_engines_.open_ && !collector.gpu_memory_.open_ &&
                    !collector.gpu_shared_.open_ &&
                    collector.gpu_engines_.retry_ == Clock::time_point{} &&
                    hidden.gpu_id == L"gpu" && hidden.network_id == nic_id,
                "Hidden families preserve metadata without opening their providers");
        for (std::size_t index = 1; index < hidden.gauges.size(); ++index) {
            const auto &metric = hidden.gauges[index];
            require(metric.status == Status::unavailable &&
                        metric.unit == gauge_unit(static_cast<Gauge>(index)) &&
                        metric.identity.empty() && metric.detail.empty() && !metric.retained &&
                        !metric.session_peak,
                    "Hidden GPU and network rows have empty unit-correct unavailable metrics");
        }
        settings.network_visible = true;
        collector.configure(settings, false, false, false, false, DeviceRefresh::keep);
        now += 1s;
        counters.received += 10000;
        Snapshot resumed;
        collector.network(resumed, now);
        resumed.gauges[4].identity = resumed.gauges[5].identity = nic_id;
        peaks.observe(resumed);
        continuity.observe(resumed, settings);
        require(resumed.gauges[4].status == Status::warming_up &&
                    presented_metric(resumed.gauges[4]).value == 200 &&
                    resumed.gauges[4].session_peak == 200,
                "Show re-primes rates and restores last valid reading and peak, excluding hidden "
                "traffic");
        now += 1s;
        counters.received += 40;
        collector.network(resumed, now);
        resumed.gauges[4].identity = resumed.gauges[5].identity = nic_id;
        peaks.observe(resumed);
        require(resumed.gauges[4].status == Status::valid && resumed.gauges[4].value == 40 &&
                    resumed.gauges[4].session_peak == 200,
                "Fresh visible interval resumes independently with original session scale");
    }

    static void gpu_shared_query_lifetime() {
        DeviceInventory inventory;
        CpuSamples processors;
        TemperatureCadence cadence;
        const Device device{.kind = DeviceKind::gpu,
                            .id = L"shared-workspace-fixture",
                            .runtime_id = 42,
                            .capacity = 100,
                            .shared_capacity = 200,
                            .memory_scope_known = true};
        Discovery discovery;
        discovery.catalog.gpus.push_back(device);
        Collector collector(inventory, processors, cadence, [&] { return discovery; });
        Settings settings;
        collector.configure(settings);
        auto &shared_source = collector.gpu_shared_;
        auto &dedicated_source = collector.gpu_memory_;
        dedicated_source.query_.buffer_.resize(1024);
        constexpr auto epoch = Clock::time_point{};
        auto now = epoch;
        unsigned shared_reads{};
        bool dedicated_healthy{}, shared_ready{};
        const auto memory = [&](Status status) -> Result<std::vector<std::vector<CounterItem>>> {
            return std::vector<std::vector<CounterItem>>{
                {{L"luid_0x0_0x2a_phys_0", {50, status, Unit::bytes, now, 1s, {}}}}};
        };
        const DiskCounterRead engines = [] { return std::vector<std::vector<CounterItem>>(1); };
        const DiskCounterRead dedicated = [&] {
            return memory(dedicated_healthy ? Status::valid : Status::error);
        };
        const DiskCounterRead shared = [&] {
            ++shared_reads;
            shared_source.open_ = true;
            shared_source.arrays_.resize(1);
            shared_source.query_.buffer_.resize(4096);
            return memory(shared_ready ? Status::valid : Status::warming_up);
        };
        Snapshot snapshot;
        const auto sample = [&](std::chrono::seconds offset) {
            now = epoch + offset;
            collector.update_gpu_shared_lifetime(
                collect_gpu_readings(snapshot, device, now, engines, dedicated, shared));
            return snapshot.gauges[std::to_underlying(Gauge::gpu_memory)].status;
        };
        require(sample(0s) == Status::error && shared_source.open_ && shared_reads == 1,
                "Dedicated failure opens the shared fallback and starts priming");
        shared_ready = true;
        require(sample(1s) == Status::valid && snapshot.gpu_memory_label == L"GPU shared",
                "A fresh shared observation is selected while dedicated fails");
        dedicated_healthy = true;
        require(sample(2s) == Status::valid && shared_reads == 2 &&
                    snapshot.gpu_memory_label == L"GPU VRAM",
                "Dedicated recovery starts idle grace without sampling the shared query");
        collector.configure(settings, false);
        require(collector.gpu_shared_idle_since_ == epoch + 2s && shared_source.open_,
                "Unchanged discovery keeps the shared query and current idle deadline");
        sample(6s);
        require(shared_source.open_ && shared_source.query_.buffer_.size() == 4096,
                "Popular shared fallback workspace remains warm short of the deadline");
        dedicated_healthy = false;
        require(sample(7s) == Status::valid && shared_reads == 3 &&
                    !collector.gpu_shared_idle_since_,
                "Dedicated interruption aborts expiration and reuses the warm shared query");
        dedicated_healthy = true;
        sample(8s);
        sample(12s);
        require(shared_source.open_, "The next healthy dedicated stretch gets a fresh grace");
        require(sample(13s) == Status::valid && !shared_source.open_ &&
                    shared_source.arrays_.capacity() == 0 &&
                    shared_source.query_.buffer_.capacity() == 0 &&
                    dedicated_source.query_.buffer_.size() == 1024 &&
                    !collector.gpu_shared_idle_since_,
                "Five healthy seconds release only the shared query and its workspaces");
        sample(19s);
        require(shared_reads == 3 && !collector.gpu_shared_idle_since_,
                "A stable dedicated GPU avoids later shared reads and deadline updates");
        dedicated_healthy = false;
        shared_ready = false;
        require(sample(20s) == Status::error && shared_source.open_ && shared_reads == 4,
                "A later failure reopens shared collection with its real priming status");
        shared_ready = true;
        require(sample(21s) == Status::valid && snapshot.gpu_memory_label == L"GPU shared",
                "The freshly primed fallback returns to use");
        dedicated_healthy = true;
        sample(22s);
        settings.gpu_visible = false;
        collector.configure(settings, false, false, false, false, DeviceRefresh::keep);
        require(!collector.gpu_shared_idle_since_ && !shared_source.open_ &&
                    shared_source.query_.buffer_.capacity() == 0,
                "GPU Hide releases shared workspace immediately and clears its deadline");
    }

    static void device_discovery_continuity() {
        DeviceInventory inventory;
        CpuSamples processors;
        TemperatureCadence cadence;
        DisplayContinuity continuity;
        SessionPeaks peaks;
        constexpr wchar_t nic_id[] = L"{00000001-0000-0000-0000-000000000000}";
        Device gpu{DeviceKind::gpu, L"dedicated-id", L"Dedicated GPU", 10, 1000};
        gpu.preferred = true;
        Device nic{DeviceKind::network, nic_id, L"Physical NIC", 20};
        nic.preferred = true;
        Discovery next;
        next.catalog.gpus = {gpu};
        next.catalog.networks = {nic};
        Collector collector(inventory, processors, cadence, [&] { return next; });
        Settings settings;
        collector.configure(settings);
        auto now = Clock::time_point{} + 1s;
        unsigned reads{};
        collector.network_provider_ = NetworkProvider(
            [&](std::uint64_t luid) -> Result<InterfaceCounters> {
                require(luid == 20, "Discovery binds the stable NIC to its current LUID");
                ++reads;
                return InterfaceCounters{200ULL * reads, 50ULL * reads, {1, 0, 0, {}}, true};
            },
            [&] { return now; });
        using enum Gauge;
        const auto network_sample = [&](Snapshot &snapshot) {
            collector.network(snapshot, now);
            for (const auto direction : {download, upload}) {
                snapshot.gauges[std::to_underlying(direction)].identity = snapshot.network_id;
            }
            peaks.observe(snapshot);
            continuity.observe(snapshot, settings);
        };
        auto first = std::make_unique<Snapshot>();
        network_sample(*first);
        now += 1s;
        network_sample(*first);
        require(first->gauges[std::to_underlying(download)].session_peak == 200,
                "A verified NIC establishes the original peak");
        first->gpu_id = gpu.id;
        first->gpu_label = gpu.label;
        first->gauges[std::to_underlying(gpu_3d)] = {79, Status::valid, Unit::percent, now, 1s, {}};
        continuity.observe(*first, settings);
        const std::vector<CounterItem> engines{
            {L"pid_1_luid_0x00000000_0x0000000A_phys_0_eng_0_engtype_3D",
             {79, Status::valid, Unit::percent, now}}};
        collector.gpu_samples_.read(engines, gpu.runtime_id);
        collector.gpu_engines_.arrays_.push_back(engines);
        collector.gpu_engines_.query_.buffer_.resize(4096);

        auto other = gpu;
        other.id = L"another-adapter";
        next.catalog.gpus = {other};
        next.gpu_error = Error{L"Injected GetDesc1 failure", ERROR_NOT_READY};
        next.catalog.networks.clear();
        next.network_error = Error{L"Injected GetIfTable2 failure", ERROR_ACCESS_DENIED};
        collector.configure(settings, false);
        require(collector.catalog().gpus == inventory.gpus &&
                    collector.catalog().networks == inventory.networks &&
                    collector.catalog().gpus.front().id == gpu.id &&
                    collector.catalog().networks.front().id == nic.id,
                "Failed and partial discovery keep the last complete inventories");
        require(collector.gpu_engines_.arrays_.capacity() == 0 &&
                    collector.gpu_engines_.query_.buffer_.capacity() == 0 &&
                    collector.gpu_samples_.cached_names() == 0 &&
                    collector.gpu_samples_.samples_.capacity() == 0,
                "A visible but unverified GPU releases sampling workspace");
        for (auto *query :
             {&collector.gpu_engines_, &collector.gpu_memory_, &collector.gpu_shared_}) {
            query->retry_ = Clock::time_point::max();
            query->delay_ = 2;
            query->last_error_ = {L"Unexpected GPU counter call", ERROR_INVALID_HANDLE};
        }
        now += 1s;
        auto failed = std::make_unique<Snapshot>();
        collector.gpu(*failed, now);
        network_sample(*failed);
        const auto &engine = failed->gauges[std::to_underlying(gpu_3d)];
        const auto &received = failed->gauges[std::to_underlying(download)];
        require(reads == 2 && engine.status == Status::error &&
                    engine.detail.contains(L"Injected GetDesc1 failure") &&
                    presented_metric(engine).value == 79 && received.status == Status::error &&
                    received.detail.contains(L"Injected GetIfTable2 failure") &&
                    presented_metric(received).value == 200 && received.session_peak == 200,
                "Unverified bindings skip reads and expose raw errors with retained values");
        {
            Collector retry(inventory, processors, cadence, [&] { return next; });
            retry.configure(settings);
            require(retry.catalog().gpus == inventory.gpus &&
                        retry.catalog().networks == inventory.networks,
                    "The complete inventories also survive worker replacement");
        }
        next.gpu_error.reset();
        next.network_error.reset();
        next.catalog.gpus.clear();
        next.catalog.networks = {nic};
        next.route_error = Error{L"Injected GetIpForwardTable2 failure", ERROR_NOT_READY};
        collector.configure(settings, false);
        require(inventory.gpus.empty() && collector.catalog().gpus.empty() &&
                    collector.catalog().detail.contains(L"Injected GetIpForwardTable2 failure"),
                "Confirmed removal clears only its family and preserves the route diagnostic");
        failed = std::make_unique<Snapshot>();
        network_sample(*failed);
        require(reads == 2 && failed->gauges[std::to_underlying(download)].status == Status::error,
                "Automatic selection cannot sample while route discovery is unverified");
        settings.network_id = nic_id;
        collector.configure(settings, false, false, false, false, DeviceRefresh::keep);
        now += 1s;
        network_sample(*failed);
        require(reads == 3 &&
                    failed->gauges[std::to_underlying(download)].status == Status::warming_up,
                "An explicit GUID can re-prime despite an independent route table error");
        next.route_error.reset();
        next.catalog.networks.front().preferred = false;
        collector.configure(settings, false);
        now += 1s;
        network_sample(*failed);
        require(reads == 4 &&
                    failed->gauges[std::to_underlying(download)].status == Status::valid &&
                    failed->gauges[std::to_underlying(download)].value == 200,
                "A route preference change cannot shorten an explicitly bound rate interval");
        settings.network_id.clear();
        collector.configure(settings, false);
        failed = std::make_unique<Snapshot>();
        network_sample(*failed);
        require(reads == 4 &&
                    failed->gauges[std::to_underlying(download)].status == Status::unavailable &&
                    !collector.catalog().detail.contains(L"route discovery failed"),
                "A verified no-route observation is unavailable without a discovery error");
    }

    static void cpu_continuity() {
        DeviceInventory disks;
        CpuSamples processors;
        TemperatureCadence cadence;
        DisplayContinuity continuity;
        Discovery next;
        next.catalog.processors = {{{0, 0}, 0, true, {}, 2}};
        const auto now = Clock::time_point{} + 1s;
        const Metric reading{73, Status::valid, Unit::percent, now, 1s, {}};
        Collector collector(disks, processors, cadence, [&] { return next; });
        collector.configure({});
        Snapshot initial;
        processors.apply(initial.processors, {{L"0,0", reading}, {L"1,2", reading}}, now);
        continuity.observe(initial);
        require(initial.processors.size() == 2 && !initial.processors.back().mapped,
                "Unmapped PDH processor remains honestly identified");
        next.catalog.processors.clear();
        next.cpu_error = Error{L"Injected topology failure", ERROR_GEN_FAILURE};
        collector.configure({}, false);
        require(collector.catalog().processors.size() == 1 && processors.topology().size() == 2 &&
                    collector.catalog().detail.find(L"Injected topology failure") !=
                        std::wstring::npos,
                "Failed topology scan preserves mapped and counter-only processor metadata");
        Snapshot missing;
        processors.apply(missing.processors, {}, now + 30s);
        continuity.observe(missing);
        for (const auto &cpu : missing.processors) {
            require(cpu.utilization.status == Status::unavailable &&
                        presented_metric(cpu.utilization).value == 73 &&
                        presented_metric(cpu.utilization).timestamp == now,
                    "Absent arrays preserve every known CPU reading and its original age");
        }
        require(missing.processors.size() == 2, "An empty counter array cannot remove CPU cells");
        {
            Collector retry(disks, processors, cadence, [&] { return next; });
            retry.configure({});
            // Force the real query-error branch without opening PDH or using hardware.
            retry.cpu_.retry_ = Clock::time_point::max();
            retry.cpu_.delay_ = 2;
            retry.cpu_.last_error_ = {L"Injected CPU query failure", ERROR_GEN_FAILURE};
            retry.cpu(missing, now + 60s);
            continuity.observe(missing);
            require(missing.processors.size() == 2 &&
                        missing.processors.back().utilization.status == Status::error &&
                        presented_metric(missing.processors.back().utilization).value == 73,
                    "Worker Retry and query error retain fallback CPU identity and reading");
        }
        next.cpu_error.reset();
        next.catalog.processors = {{{0, 1}, 0, true, {}, 1}};
        collector.configure({}, false);
        require(processors.topology().size() == 1 &&
                    processors.topology()[0].id == ProcessorId{0, 1},
                "Successful changed topology establishes removal of old processor identities");
        processors.apply(missing.processors, {{L"0,1", reading}}, now + 90s);
        require(missing.processors.size() == 1 && missing.processors[0].utilization.value == 73,
                "Recovered topology accepts new samples");
        CpuSamples cold_processors;
        next.catalog.processors.clear();
        next.cpu_error = Error{L"Cold CPU topology failure", ERROR_NOT_READY};
        Collector cold(disks, cold_processors, cadence, [&] { return next; });
        cold.configure({});
        require(cold.catalog().processors.empty() &&
                    cold.catalog().detail.find(L"Cold CPU topology failure") != std::wstring::npos,
                "Cold topology failure remains an exposed diagnostic rather than false absence");
        cold_processors.apply(missing.processors, {{L"2,3", reading}}, now);
        continuity.observe(missing);
        cold.configure({}, false);
        cold_processors.apply(missing.processors, {}, now + 30s);
        continuity.observe(missing);
        require(missing.processors.size() == 1 && !missing.processors[0].mapped &&
                    presented_metric(missing.processors[0].utilization).value == 73,
                "Cold mapping failure can use and retain explicitly unmapped counter identities");
    }
    static void run() {
        const auto now = Clock::time_point{} + 1s;
        SessionPeaks peaks;
        DisplayContinuity continuity;
        DeviceInventory inventory;
        CpuSamples processors;
        TemperatureCadence cadence;
        Discovery next;
        next.catalog.disks = {{DeviceKind::disk, L"disk-a", L"Disk 0", 0},
                              {DeviceKind::disk, L"disk-b", L"Disk 1", 1}};
        const auto devices = next.catalog.disks;
        Collector collector(inventory, processors, cadence, [&] { return next; });
        collector.configure({});
        require(inventory.disks == devices && collector.catalog().disks == devices,
                "Completed discovery commits the durable worker inventory");
        unsigned calls{};
        const Metric rate{100, Status::valid, Unit::bytes_per_second, now, 1s, {}};
        const Metric idle{25, Status::valid, Unit::percent, now, 1s, {}};
        const DiskCounterRead io = [&] {
            ++calls;
            return std::vector<std::vector<CounterItem>>{{{L"0 C:", rate}, {L"1 D:", rate}},
                                                         {{L"0 C:", rate}, {L"1 D:", rate}}};
        };
        const DiskCounterRead active = [&] {
            ++calls;
            return std::vector<std::vector<CounterItem>>{{{L"0 C:", idle}, {L"1 D:", idle}}};
        };
        const auto valid_storage = std::make_unique<Snapshot>();
        auto &valid = *valid_storage;
        collect_disk_readings(valid, devices, now, io, active);
        require(valid.disk_discovery.detail.empty(),
                "Known disk rows need no placeholder discovery diagnostic");
        peaks.observe(valid);
        continuity.observe(valid);
        require(calls == 2 && valid.disks[0].active.value == 75, "Prime real disk interpretation");
        // Seed counter scratch without opening PDH. Untrusted bindings cannot use it.
        for (auto *source : {&collector.disk_io_, &collector.disk_idle_}) {
            source->retry_ = Clock::time_point::max();
            source->delay_ = 8;
            source->last_error_ = {L"Counter unexpectedly sampled", ERROR_INVALID_DATA};
            source->arrays_.resize(1);
            source->query_.buffer_.resize(4096);
        }
        next.catalog.disks.clear();
        next.disk_error = Error{L"Injected disk discovery", ERROR_NOT_READY};
        collector.configure({}, false);
        require(inventory.disks == devices && collector.catalog().disks == devices &&
                    collector.catalog().detail.find(L"Injected disk discovery") !=
                        std::wstring::npos,
                "Failed discovery retains all disk identities and exposes the native failure");
        for (auto *source : {&collector.disk_io_, &collector.disk_idle_}) {
            require(!source->open_ && source->arrays_.capacity() == 0 &&
                        source->query_.buffer_.capacity() == 0,
                    "Unverified disk inventory releases both counter sources");
        }
        const auto failed_storage = std::make_unique<Snapshot>();
        auto &failed = *failed_storage;
        collector.disk(failed, now + 30s);
        require(failed.disks.size() == 2 && failed.disks[0].read.status == Status::error &&
                    failed.disks[0].read.detail.find(L"Injected disk discovery") !=
                        std::wstring::npos,
                "Production disk path publishes discovery errors, including ERROR_NOT_READY");
        if (!collector.disk_discovery_error_) {
            throw std::runtime_error("Expected the collector's discovery error");
        }
        collect_disk_readings(failed, collector.catalog().disks, now + 30s, io, active,
                              &*collector.disk_discovery_error_);
        require(calls == 2, "Untrusted discovery never invokes either disk counter source");
        peaks.observe(failed);
        continuity.observe(failed);
        for (std::size_t i = 0; i < devices.size(); ++i) {
            for (const auto *metric :
                 {&failed.disks[i].active, &failed.disks[i].read, &failed.disks[i].write}) {
                const auto shown = presented_metric(*metric);
                require(metric->status == Status::error && shown.status == Status::valid &&
                            shown.timestamp == now &&
                            shown.value == (metric->unit == Unit::percent ? 75 : 100),
                        "Discovery failures retain values and original observation age");
            }
            require(failed.disks[i].read.session_peak == valid.disks[i].read.session_peak &&
                        failed.disks[i].read.identity == devices[i].id,
                    "Failure never updates peaks or changes disk identity");
        }
        {
            Collector retry(inventory, processors, cadence, [&] { return next; });
            retry.configure({});
            Snapshot after_retry;
            retry.disk(after_retry, now + 60s);
            continuity.observe(after_retry);
            require(after_retry.disks.size() == 2 &&
                        presented_metric(after_retry.disks[0].read).value == 100,
                    "New collector after worker Retry preserves known disks through failure");
        }
        next.disk_error.reset();
        next.catalog.disks = devices;
        collector.configure({}, false);
        require(collector.disk_io_.retry_ == Clock::time_point{} &&
                    collector.disk_idle_.retry_ == Clock::time_point{} &&
                    collector.disk_io_.delay_ == 1 && collector.disk_idle_.delay_ == 1,
                "Recovery re-primes both queries even with identical device metadata");
        collect_disk_readings(failed, devices, now + 90s, io, active);
        require(failed.disk_discovery.status == Status::unavailable && calls == 4 &&
                    failed.disks[0].read.status == Status::valid,
                "Recovered collection clears the discovery error and resumes counters");
        next.catalog.disks.clear();
        collector.configure({}, false);
        require(inventory.disks.empty() && collector.catalog().disks.empty(),
                "Successful empty enumeration commits real removal");
        next.disk_error = Error{L"Cold disk discovery", ERROR_ACCESS_DENIED};
        // Keep the second large provider fixture off the test runner's stack.
        auto cold =
            std::make_unique<Collector>(inventory, processors, cadence, [&] { return next; });
        cold->configure({});
        Snapshot absent;
        cold->disk(absent, now + 120s);
        continuity.observe(absent);
        Layout::Block block;
        block.kind = 3;
        const auto placeholder = block_metric(block, Gauge::disk_read, absent);
        require(absent.disks.empty() && placeholder.status == Status::error &&
                    placeholder.detail.find(L"Cold disk discovery") != std::wstring::npos &&
                    placeholder.unit == Unit::bytes_per_second,
                "Cold failure is visible as error and cannot resurrect confirmed-removed disks");
    }
};
} // namespace loadbar

void discovery_tests() {
    enumeration_tests();
    topology_api_tests();
    loadbar::CollectorDiscoveryTests::run();
    loadbar::CollectorDiscoveryTests::counter_backoff();
    loadbar::CollectorDiscoveryTests::reuse_pdh_buffer();
    loadbar::CollectorDiscoveryTests::counter_observation_timing();
    loadbar::CollectorDiscoveryTests::visibility();
    loadbar::CollectorDiscoveryTests::gpu_shared_query_lifetime();
    loadbar::CollectorDiscoveryTests::drive_visibility();
    loadbar::CollectorDiscoveryTests::device_discovery_continuity();
    loadbar::CollectorDiscoveryTests::cpu_continuity();
    loadbar::CollectorDiscoveryTests::temperature_coalescing();
}
