# Sources and interpretation

All normal execution uses the real providers below. Synthetic values are limited to explicit
tests and the optional README fixture.
Discovery and collection run on the worker. Metadata refreshes at startup, every 30 seconds,
and after device events, resume or worker Retry. Settings changes bind against the latest
inventory without delaying the next scheduled scan. A scan superseded before acceptance is
retried, so a change during discovery cannot mark its inventory current. Queries remain open
across ordinary samples. A changed device/topology or resume resets the applicable baselines.

Each value carries identity, unit, monotonic timestamp, interval and status. Valid zero is distinct
from warming-up, stale, unavailable and error. A valid sample becomes stale after the greater of
three configured intervals or three seconds. Raw missing observations are never valid zeros. Native collection
failures retain operation/code in details; provider failures do not suppress unrelated families.
Fatal worker failure exposes Retry. Disk discovery failures retain the last completed inventory;
other never-discovered families can remain empty until rediscovery.

Each PDH query is stamped on successful return from raw collection. Its interval describes
the elapsed host monotonic time between query completions. PDH uses its own native timing
to format percentages and rates. CPU, disk, GPU engines, and GPU memory preserve their
query's observation time through interpretation. RAM percent and capacity share a separate
timestamp from completion of the memory-status call.
[PDH raw collection](https://learn.microsoft.com/en-us/windows/win32/api/pdh/nf-pdh-pdhcollectquerydata)
· [Physical memory status](https://learn.microsoft.com/en-us/windows/win32/api/sysinfoapi/nf-sysinfoapi-globalmemorystatusex)

## Display continuity

`DisplayContinuity` is owned by Application and exclusively accessed by the joined sampling
worker after provider interpretation and peak updates, before coalesced publication. `Metric`
keeps its raw value/status/timestamp and carries a separate optional last valid observation.
Rendering obtains a disposable presentation view; no fallback is supplied to providers or peaks.
Initial warm-up displays zero. Later warm-up, stale, unavailable and error states retain the
latest valid value without decay. Never-valid errors/unavailability remain explicitly missing.
Tooltips and accessible details identify retained observations and their original age.

CPU keys use processor group/number; other keys combine stable identity and metric direction.
RAM and GPU memory retain percent, bytes, capacity and timestamp atomically, with dedicated/shared
scope separated. Selected GPU/NIC metadata survives temporary disappearance, Retry, and choosing
A again after B; a never-observed C cannot borrow another device's data. Discovered disks still
follow the catalog's visibility policy; returning identities recover their cached observations.
Hidden devices retain identity and label metadata for Settings. Their metric rows remain empty
and unavailable while hidden, and the worker skips peak and continuity lookups until shown.

The worker checks the settings generation after discovery, before thermal reads, and before
committing an observation to session peaks or continuity. Lock or suspend cancels ongoing
temperature requests and parks the worker. Asynchronous buffers remain owned until completion.
After parking, pending completion is checked on resume or joined teardown.

The UI watches the worker's thread handle and also accepts a worker-specific failure message
during native modal interactions. On exit it consumes any pending observation from the active
settings generation and refreshes the readings immediately. A failed message post still leaves
the exit observable through the thread handle.

Storage has at most 69,632 scalar streams, 4,096 coherent memory scopes, and 4,096 known selection
records for each GPU/NIC family. One value/timestamp (and rate scale metadata) is retained per
key, never a timeline. New scalar/memory records beyond the bound report retention exhaustion;
current valid data remains displayable. Values and metadata are discarded on process exit.

## CPU and RAM

CPU uses English `\Processor Information(*)\% Processor Time` through PDH. Group and global
`_Total` instances are rejected by the strict `group,number` parser. Topology comes from
`GetLogicalProcessorInformationEx(RelationProcessorCore)` with every group mask enumerated.
Core groups are ordered by their first logical processor; sibling readings are never summed. Unknown
topology is labeled unmapped, with exact group/processor identification in details. Heterogeneous
and more-than-64-processor fixtures are covered by deterministic tests. Hardware topology beyond
this host remains untested.

CPU topology discovery now returns errors separately from completed topology. A failed scan keeps
its last successful mapped metadata, and the Settings discovery diagnostic preserves native failure
operation/code. PDH can still identify logical processors by group/number when mapping is absent.
`CpuSamples` is application-owned across joined-worker Retry and retains their identity metadata
through missing/error arrays, capped at 65,536 known processors. It retains no metric history;
DisplayContinuity supplies last-valid readings and age. A completed topology scan authorizes pruning
counter-only/removed identities. Counter errors cannot remove previously visible cells. Native
malformed/truncated/empty topology buffers are errors, not evidence of zero processors.

Presentation additionally groups cores using the topology API's EfficiencyClass. The highest
class is the performance group; lower classes retain their class identities in details.
The Windows telemetry sets no low-power mark (`Processor::low_power`), so the order and the rows
of the Windows tiles do not change.
Each logical processor has its own solid tile, colored by its own displayed utilization.
Each thread uses its retained observation or initial warm-up zero independently; a never-valid
unavailable/error thread affects only its own tile. Tooltips identify the physical core and
processor group/number. Uniform four-core/eight-thread CPUs display eight equal squares.
Unknown/uniform topology is neutral. The P/E hover summaries average logical processors within
each group; the overall summary averages all logical processors. Incomplete observations produce
an explicit incomplete summary when a sibling has neither a current nor retained/displayable value.

RAM calls `GlobalMemoryStatusEx`: `100 * (ullTotalPhys - ullAvailPhys) / ullTotalPhys`, in floating
point after denominator/range checks. The same observation retains used physical bytes and total
physical bytes and is timestamped after the Windows memory read. Hover and Settings show e.g.
`47.0/63.4GB 74%` (percentage is calculated before
rounding); GB here follows Windows' binary convention, 1,073,741,824 bytes, explicitly labeled in
the tooltip. Capacity is one decimal and percentage an integer in hover. Errors, stale data,
resume and worker failures preserve the last coherent percentage/bytes/capacity observation for
display, with raw failure status and observation age in details. Commit/pagefile figures are not used.

## PDH lifecycle

Persistent wildcard handles are added with `PdhAddEnglishCounterW`; `PdhGetCounterInfoW` provides
the localized full path for explicit wildcard expansion during setup. Formatted sampling uses
`PdhGetFormattedCounterArrayW`, `PDH_FMT_DOUBLE | PDH_FMT_NOCAP100`, call status and every item's
CStatus. Only valid/new statuses are accepted. Names and values are copied before buffer reuse.
Size races re-query from a zero size, with three attempts and a 32 MiB ceiling. Newly observed or
reconnected instances warm up; disappearing names lose their baseline. Initial invalid rate data
retains warming-up status; presentation alone shows initial zero or the last valid observation.
Formatted PDH rates are never divided by elapsed time again.
Collection/add failures retry with exponential backoff capped at 30 seconds. There are no per-tick
process launches or query reconstruction. Localized Windows behavior remains a manual gate.

## Disk

SetupAPI disk interfaces supply persistent device-instance identities; storage device-number
IOCTLs resolve the current `PhysicalDisk` instance number. All discovered physical disks are
shown individually, in current physical disk-number order, with stable device identities on
both directions. Aliases with the same device identity/number are deduplicated. No capacity
scan, benchmark, media read or SSD assumption is made.

Disk discovery is transactional. Class-list failure, unexpected enumeration termination,
identity-critical per-device failure, conflicting identity/number mappings or exhausting the
4,096-interface bound reject the incomplete scan. Only ERROR_NO_MORE_ITEMS completes a scan.
Exact duplicate mappings are deduplicated. When a friendly name is missing, the device
description or a generic label identifies the disk. Failed discovery preserves operation
and native code.

Application owns the last successful disk inventory, accessed exclusively by the joined worker,
so it also survives worker Retry. Failure preserves all known widgets, publishes raw error
metrics and releases both disk counter queries and their scratch storage. Old PhysicalDisk
numbers cannot be trusted after a failed scan. Display continuity retains values, original
observation ages and peaks. A never-seen
inventory exposes a discovery error in its placeholder, tooltip and Current readings; even native
ERROR_NOT_READY remains error, not warm-up zero. The normal 30-second rediscovery retries, plus
existing device and resume events. Successful rediscovery re-primes both queries,
including when identities/numbers are unchanged. A completed empty scan clears the inventory and
removes former widgets; a later failure does not resurrect confirmed-removed devices.

The native failure/completion distinction follows
[SetupDiGetClassDevsW](https://learn.microsoft.com/en-us/windows/win32/api/setupapi/nf-setupapi-setupdigetclassdevsw)
and [SetupDiEnumDeviceInterfaces](https://learn.microsoft.com/en-us/windows/win32/api/setupapi/nf-setupapi-setupdienumdeviceinterfaces).
Their declarations and error constants were checked against the pinned SDK. Test API callbacks
exercise control flow without accessing hardware; real hot-plug/driver behavior is still pending.

Read and write use `\PhysicalDisk(*)\Disk Read Bytes/sec` and `Disk Write Bytes/sec` from one
persistent query shared across the devices. Each disk matches its exact numeric prefix, excluding
`_Total` and lookalike prefixes (disk 1 cannot match disk 10). These are OS-visible device I/O,
not internal NAND operations. Partition counters are not added. Removable/virtual storage may
not expose a usable physical mapping. An absent counter is unavailable only for that disk;
query failure gives every disk its own error/priming state. No rates are summed across disks.

Active time uses a **separate** persistent `\PhysicalDisk(*)\% Idle Time` query, the same
exact disk identity matching, and `100 - idle`. Only valid, primed 0–100% idle values become
active readings. Non-finite/out-of-range data retains an error and diagnostic value; missing or
failed idle data cannot suppress read/write. Throughput failure likewise leaves active time
independent. This is a percentage of the measurement interval, not summed queued I/O time.
Microsoft's [PhysicalDisk counter definitions](https://learn.microsoft.com/en-us/previous-versions/aa394262(v=vs.85))
describe idle time; the implementation reads PDH directly and does not use WMI.

Discovery refresh removes disappeared disks and adds new devices, re-primes disk counters on
catalog changes, and triggers layout negotiation when the widget count changes. Before refresh,
a missing counter remains visibly unavailable. An empty discovery produces a clearly unavailable
disk placeholder, never a healthy zero. The previous single-disk setting is explicitly retired
by schema migration; it no longer hides other disks.

## Network

`GetIfTable2` discovers interface GUIDs and runtime LUIDs. Automatic selection requires an active
hardware interface associated with a default route; multiple qualifying routes expose ambiguity.
Loopback is excluded. Virtual/tunnel interfaces are separately labeled and may be explicitly
selected. The saved GUID identifies the interface across enumeration changes. Failed
interface-table reads retain the last complete inventory for Settings and pause collection.
A failed route-table read pauses Automatic selection. An explicitly selected interface
can continue when its GUID and current LUID are known from a complete interface table.

`GetIfEntry2` reads 64-bit InOctets and OutOctets. Each successful read must return the
selected interface's GUID. A mismatch after LUID reuse invalidates both rate baselines and
leaves the previous reading and peak intact.
[Windows network identifiers](https://learn.microsoft.com/en-us/windows/win32/network-interfaces).
Download/upload are unsigned deltas divided by
the actual positive `steady_clock` elapsed seconds, timestamped at the completed interface read
so variable CPU/disk collection latency cannot distort the denominator. Decreases, zero/negative ordering, disconnect,
reselection and resume prime a new baseline. These measurements include LAN traffic. Link speeds
are discovery metadata only, not the scale or inferred internet capacity.
API errors retry after 1, 2, 4, 8, 16 and then at most every 30 seconds, measured from the
completed failed read. Skipped attempts preserve the native error. Success, interface changes
and explicit recovery/reset clear backoff; the first successful connected observation primes
a new baseline. Successfully read disconnected interfaces remain unavailable without API-error
backoff. Units remain B/s, KiB/s, MiB/s and GiB/s, never mislabeled bits/s.

## Rate scales since launch

Every disk read/write direction and selected interface upload/download direction uses its own
maximum valid observation since this process started. Fill is `clamp(current / peak, 0, 1)`;
zero is empty, a first positive observation fills the bar, and half the peak fills half.
There is no logarithmic floor, decay, rolling window, reference ceiling, or guessed capacity.
Tooltips show each peak in MB/s or GB/s; Settings retains the detailed B/s value. Percentages
retain fixed 0–100% scales. All popup byte quantities, including RAM/GPU used and total capacity,
use one decimal in MB or GB (divide by 1024 squared/cubed, switching at 1 GB). The popup labels
these as Windows-style binary units. Zero is `0.0 MB` (or `MB/s`); positive values below 0.1 MB
are `<0.1 MB` (or `MB/s`). Raw byte-count capacity lines are omitted. This formatting changes
neither measurements nor peaks, scopes, statuses or retained-observation ages. Inline and Settings
formatting are unchanged.

`SessionPeaks` is owned by Application and exclusively accessed by the single sampling worker.
Collector updates it before latest-value publication, so a coalesced-away high sample still
raises the scale. A new worker on Retry borrows the same object after the old worker joins.
Stable physical-device IDs/interface GUIDs plus direction key each peak. Disconnection, selection
changes, cadence changes, resume and counter-baseline resets keep peaks; process exit discards them.
Only finite nonnegative valid rates with a positive finite interval and increasing timestamps
update peaks. Invalid/stale/warming readings keep their status and any prior peak. No samples or
peaks are saved to disk. There are at most 4,096 device/direction records (one maximum and latest
accepted timestamp each); exhaustion reports an explicit error for new streams without evicting
existing peaks. Normal two-disk/one-interface use needs six records.

## GPU

DXGI enumerates non-software adapters and reported dedicated/shared capacities. A display-config
adapter device path is preferred as persistent identity; a vendor/device/subsystem/revision tuple
is the fallback. Both Automatic and explicit selection require a unique persistent identity,
including when only one device with a colliding ID would qualify for Automatic.
An incomplete or failed adapter enumeration preserves the complete prior inventory and
exposes the native failure. Collection pauses until the adapter binding is verified again.
A hidden, missing or unverified selection releases GPU collection scratch storage. Last-valid
display observations remain in the separate continuity cache.
A runtime LUID is the current counter
join key, never the persisted key. Automatic selection prefers the largest dedicated capacity;
ties require selection. DXCore confirms integrated/discrete classification and a single physical
adapter before memory scope is accepted.

`\GPU Engine(*)\Utilization Percentage` names are strictly parsed into LUID, physical node,
engine, process and engine type. Exact `3D` and `VideoDecode` types remain separate. Distinct
per-process contributions are added only within the same hardware engine, adapter and interval.
Duplicate keys, invalid rows and mixed timestamps/intervals invalidate the aggregate. The displayed
value is the busiest engine within each requested type; different engines are never summed.
An empty requested type is unavailable, not inferred idle. Raw values above 100 remain visible in
details/numbers with a diagnostic note; only fill is clipped. Driver-specific instance formats
that do not parse cannot become a misleading healthy value.

GPU memory first uses the selected `\GPU Adapter Memory(*)\Dedicated Usage` row divided
by matching DXGI dedicated capacity. If that observation is unavailable, warming, stale or invalid,
it tries adapter-wide `Shared Usage` against the selected adapter's DXGI shared-memory limit.
Each query runs only when discovery verified its physical scope and corresponding capacity.
The worker releases an idle shared-memory query after five seconds of successful dedicated
observations. Shorter interruptions can still reuse the shared query; a later need reopens it.
Multiple physical nodes, duplicate rows, unknown scope and zero capacity are rejected separately
for each source. Engine-query exceptions do not suppress memory queries. No process budgets,
CurrentUsage, process-memory sums or system-RAM substitution are used.

The selected meter is labeled **GPU VRAM** or **GPU shared**. Shared memory describes the adapter's
reported shared-system-memory limit, not physical VRAM; see [DXGI adapter metadata](https://learn.microsoft.com/en-us/windows/win32/api/dxgi/ns-dxgi-dxgi_adapter_desc).
Fresh shared data takes precedence over retained dedicated data. If both fail, the last displayed
observation survives with its matching bytes, percentage, capacity, scope and original timestamp.
Retention is bounded and keyed by stable adapter identity; Hide, reconnect and Retry preserve it.
Before the first valid observation, the memory bar is omitted and the GPU uses only 3D/decode.
Settings still exposes the raw memory failure. Integrated/linked-adapter accuracy remains a
hardware validation item.

## Temperature sources (1.2.0)

CPU temperature uses the already installed ASUS ATKACPI interface, opened with zero desired
access and overlapped I/O. The only request is IOCTL `0x0022240C`, status method `0x53545344`
(`DSTS`), endpoint `0x00120094`, in the 16-byte packet `{method, 8, endpoint, 0}`. The parser
requires 4–16 returned bytes, presence encoding `0x00010000`, and a 1–150°C low-word value.
It reports **ASUS firmware-reported CPU temperature**, not a verified package/hottest-core
scope. The same endpoint may describe Intel or AMD CPUs on compatible ASUS systems; it
does not provide generic CPU-brand coverage. The OEM protocol is not a public Microsoft API.
Its read-only use was explicitly reviewed against the
[G-Helper protocol implementation](https://github.com/seerge/g-helper/blob/main/app/AsusACPI.cs)
and probed under a standard user before implementation. Loadbar's reader is independently
implemented; no G-Helper code/runtime is bundled. No INIT, DEVS, fan, power, or control calls
are issued. One cached handle/event and 16-byte response remain owned through cancellation.
Timeout cancellation starts after two seconds; a driver that fails to complete can delay
shutdown. Failed reads/open attempts back off to 30 seconds and reset after resume/Retry.

GPU temperature uses `D3DKMTOpenAdapterFromLuid` for the selected adapter and
`D3DKMTQueryAdapterInfo` with `KMTQAITYPE_ADAPTERPERFDATA`. The main sensor is reported
in tenths of Celsius. Physical-adapter count and thermal capabilities are cached; linked
adapters use their hottest main sensor, with its index and matching limits in details.
All physical-adapter queries must succeed before claiming that maximum; partial failures
retain the previous complete observation instead of silently changing its scope.
A failed query or a zero record with no thermal capabilities does not establish a valid
zero temperature. Adapter changes/reset close and reopen the binding.
[Microsoft GPU interface](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dkmthk/ns-d3dkmthk-_d3dkmt_adapter_perfdata).

When that source fails, Loadbar loads only the selected GPU vendor's optional driver API:

| Vendor | Source and scope |
| --- | --- |
| NVIDIA | NVAPI `NvAPI_GPU_GetLogicalGpuInfo` matches the selected LUID; `NvAPI_GPU_GetThermalSettings` accepts only GPU-target sensors, excluding VRAM/board/power sensors. All matching physical members must report; show the hottest main sensor. |
| AMD | ADLX `IADLXGPU2::LUID` and distinct GPU IDs match the selected adapter. `GetCurrentGPUMetrics / GPUTemperature` supplies edge temperature, never hotspot. Matching members must equal Windows' physical-adapter count. |
| Intel | IGCL device properties match the selected LUID and Intel vendor ID. `ctlEnumTemperatureSensors / ctlTemperatureGetState` accepts GPU-domain sensors only and labels the maximum accordingly. Linked adapters are unavailable through this fallback because physical-member coverage cannot be verified. |

Missing/ambiguous identities, incomplete physical scope, invalid values and API failures
cannot become valid readings. Enumeration is bounded (256 logical devices/sensors, 64 physical
members, and NVIDIA's smaller API-specific limits). Interface versions and exports are checked.
The Windows source is first on each new binding; a working source stays cached until it
fails or settings/recovery reset it. Failure tries the alternate source, then retries with
2/4/8/16/30-second backoff. Healthy Windows reads never initialize a vendor API. GPU Hide
releases both bindings. No vendor history tracking, controls, helper process, or DLL download
is used. Intel enables only the Level Zero telemetry initialization flag, not firmware-update
functionality. Driver calls run on the worker and do not offer a guaranteed cancellable timeout.

These scopes are deliberately named separately; temperatures from different sensor locations
are not interchangeable accuracy references. See [NVIDIA thermal sensors](https://docs.nvidia.com/nvapi/group__gputhermal.html),
[AMD adapter identity](https://gpuopen.com/manuals/adlx/adlx-sdk-references/adlx-interfaces/gpu/iadlxgpu2/),
[AMD edge temperature](https://gpuopen.com/manuals/adlx/adlx-sdk-references/adlx-interfaces/performance-monitoring/iadlxgpumetrics/gputemperature/),
and [Intel IGCL](https://intel.github.io/drivers.gpu.control-library/api.html).

Drive temperature uses each discovered device-interface path, resolved with its stable
instance ID, and `IOCTL_STORAGE_QUERY_PROPERTY / StorageDeviceTemperatureProperty`.
Sensor 0 is preferred and described as composite **where reported**; otherwise the hottest
reported sensor is used. Signed Celsius is preserved. The parser validates version, returned
length, count, duplicate indices and the `0x8000` not-reported sentinel. The desktop-source
sanity range is −99 to 250°C, distinct from safe operating limits. A bounded 4-KiB descriptor
buffer accepts at most 128 sensors. Device warning/critical limits remain separate metadata.
[Microsoft storage descriptor](https://learn.microsoft.com/en-us/windows/win32/api/winioctl/ns-winioctl-storage_temperature_data_descriptor).

Each visible drive owns one cached handle, event and asynchronous request buffer. No second
request overlaps the first. The worker polls completion without waiting, requests cancellation
after two seconds, and retains storage until completion. Delayed results carry the request's
original timestamp. Failed requests back off; unsupported/power/open failures cannot create
a per-tick retry loop. Hidden/disconnected devices cancel outstanding work. Discovery failure
pauses disk bindings until a complete successful scan. Sleeping drives are skipped using
`GetDevicePowerState`; temperature queries do not deliberately wake them. Storage drivers
can still affect power transitions and cancellation latency, requiring hardware checks.
Completed I/O or power-state failures discard the handle so an unchanged interface path
can recover after disconnect/reconnect. Shutdown cancels and drains pending requests before
freeing their buffers; a broken driver that never completes cancellation can delay worker join.

Temperature collection is capped at one Hz, or the configured slower sample interval.
The cap survives cadence changes, hidden or disabled periods, reset, resume and worker
replacement. A newly allocated drive request can wait up to one thermal interval after
the latest drive attempt while its identity and cadence settle.
Each source checks its own monotonic time. CPU and storage observations use the request
start after opening handles and checking drive power. Successive GPU polls are spaced
from completion of the preceding Windows or vendor sensor sequence.
**Show temperatures** is enabled by default. Applying it unchecked hides temperature
readouts and thermal icon effects, stops new sensor opens/reads and vendor probing, and
releases idle handles and request buffers. Only completion polling of already-canceled
asynchronous requests remains until their buffers can be released safely. An executing
synchronous driver call must return before the worker accepts new settings. No unrelated
utilization/rate query or session peak is reset. Disabled and hidden sources leave their
last observation in the continuity cache without copying its diagnostics into each sample.
Re-enabling restores retained values with their original ages while requesting fresh
observations. Settings identifies disabled collection as paused and popups omit the values.
The worker records temperature transitions independently, so an off/on pair coalesced during
a slow collection still resets only temperature bindings when the worker resumes.

Confirmed missing vendor DLLs/exports or successfully established absence of a main sensor
are remembered for five minutes for the selected stable identity and runtime binding. The
library and API objects are still released immediately. Transient access, initialization,
enumeration, identity and reading errors retain normal backoff. Device changes, reset/resume
and re-enabling clear the negative result; a time-based retry also discovers changed capability.

Asynchronous completion can reduce the effective cadence. Existing last-valid continuity
retains the temperature, sensor, limits and original age through failure, Hide, resume and
worker Retry, keyed by stable device identity. Sensor values never contribute to rate peaks.
The UI shows no initial temperature until a real valid observation, then retains it through
failures; details always expose the underlying status.

**CPU temperature outside compatible ASUS firmware and RAM temperature remain outside this
provider set.** Generic ACPI zones do not reliably identify CPU package or DIMM sensors.
Unsupported provider access leaves the readout absent and explains the limitation in details;
it does not assert that the hardware has no sensor. Network has no temperature metric.

## Evidence and limitations

Provider smoke checks demonstrated execution on the build host, including independent disks,
RAM capacity and GPU/NIC observations. They did not establish measurement accuracy, integrated
GPU scope on other hardware or non-English counter behavior. A transient out-of-range disk
idle value correctly remains an error. The current validation record and scope-matched manual
comparison procedures are in [testing.md](testing.md).

Primary references: Microsoft's [GPU scope discussion](https://devblogs.microsoft.com/directx/gpus-in-the-task-manager/),
[English counters](https://learn.microsoft.com/en-us/windows/win32/api/pdh/nf-pdh-pdhaddenglishcounterw)
and [formatted arrays](https://learn.microsoft.com/en-us/windows/win32/api/pdh/nf-pdh-pdhgetformattedcounterarrayw).

## Collection and presentation reuse

Each counter source owns its reused arrays. The formatted PDH API reads directly into a warm
buffer with its allocated size. An undersized-buffer return triggers a new zero-size probe,
with bounded attempts and validated returned byte and item counts. Borrowed batches expire on
the source's next collection or reset and are copied into the coherent snapshot before publication.
PDH priming membership distinguishes the prior completed array from the array being read.
Invalid or disappeared instances lose eligibility and re-prime when
they return. GPU caching stores parsed identity only, never a previous counter status/value; its
8,192-name bound does not drop overflow samples. CPU topology lookup is rebuilt when discovery
changes, with unmatched counters still labeled as unmapped.

Presentation views borrow snapshot strings only during synchronous interpretation/formatting.
The renderer stores numeric readings, not borrowed strings, across operations. Raw diagnostic
changes still reach details/tooltips even when identical visible retained readings avoid repaint.
Deadline-based staleness preserves the strict existing threshold; retained-age text refreshes
only when there is a visible consumer. These are implementation properties, not counter-accuracy
or performance measurements. See testing.md for the post-change provider smoke runs.

## Hidden GPU and network widgets

Hide pauses collection for that family: GPU PDH queries close, and the NIC is not read.
The 30-second device catalog refresh continues so Settings remains useful. Device preferences,
last-valid readings and rate peaks remain in memory; visibility is persisted separately.
Showing a family re-primes only its counters, including rapid hide/show changes coalesced
before collection. CPU/RAM/disks and the other visible family keep collecting normally.
Settings reports “Hidden — sampling paused”. Hidden sources keep their last values in the
worker's retained caches, without formatting diagnostics or copying them into each snapshot.

## Hidden physical drives

Settings stores explicit hidden stable IDs, never a whitelist of known drives. Collection still
publishes those identities and labels. Settings supplies “Hidden — sampling paused”. Last-valid
observations and session peaks stay in the retention caches until the drive is shown again.
Shared wildcard disk queries continue while at least one disk is visible. Hidden rows are
ignored during interpretation and their values and peaks do not advance.
When all detected drives are hidden, both disk queries close and skip collection. Showing a
drive then opens fresh queries and primes them; toggling one drive while others remain visible
does not reset shared counters. Discovery continues while hidden. New identities automatically
collect and display; a reconnected excluded identity remains hidden even if its disk number changes.
The empty-discovery unavailable widget is distinct from an inventory whose disks are all hidden.

## Always-visible summaries (1.3.0)

Readout columns consume existing snapshots; they add no counter or sensor queries. CPU total
is the arithmetic mean of the displayed logical-processor observations, preserving SMT
weighting. For completely classified hybrid topology, P is the highest efficiency class and
E is the remaining classes, matching the existing hover policy. Any never-observed failed
logical processor makes the total unavailable; per-processor retained values and warm-up
zeros otherwise follow normal display continuity. These summaries never replace the tiles.

RAM percentage and used/total capacity use the same observation. GPU memory retains its
selected dedicated/shared scope, amount and capacity through failures; the readout omits it
only before the first valid memory observation. Disk and network directions remain separate
and use current rates, not peaks. The new compact byte suffixes are binary B/K/M/G/T/P/E;
rate suffixes imply /s. Explicit units, raw statuses, scopes and original ages remain in
Settings and tooltips. No readout value feeds back into telemetry or scaling.

## Linux sources (unreleased)

The Linux build reads procfs and sysfs on its worker (`src/telemetry/linux`). It uses the model
rules above: identity, units, statuses, `Rate`, staleness, peaks and continuity. In a sample, a
missing file or device gives unavailable. For the CPU, RAM, disk and network reads, these are the
error codes ENOENT and ENODEV. For a temperature source (its reads and the sensor search of a
scan), they are ENOENT, ENODEV and ENXIO. When a sample finds the wanted interface, only ENOENT
means missing, and a missing `/proc/net/route` gives an error. Malformed text and other read
failures give an error, but a failed check of a binding can give unavailable (below). Neither
gives a value. A failed scan of a family gives an error in the catalog detail (`Catalog::detail`),
and the last complete devices of that family stay. After a failed disk or network scan, the rates
of each shown disk or the shown network gauges give that error. After a failed disk scan, the
temperature of a shown disk is unavailable with "Drive temperature interface unavailable". After a
failed CPU scan, the CPU values go on with the last complete topology. Reads are bounded: 1 MiB
for a procfs file, one page for a sysfs attribute, 4,096 entries for `/sys/block` and
`/sys/class/net`, and 1,024 for an hwmon folder and for the `device` folder of a disk. Each number
in a kernel file has the range of its kernel type or of its storage in this code, for example
`ifindex` 1 to 2147483647 (`int`), the link `type` 0 to 65535 (`unsigned short`), and a device
number with a 12-bit major and a 20-bit minor. A value outside its range is malformed text.

A device that a sample cannot confirm (a disk, the bound interface or a temperature source) loses
its binding: its baselines and its last reading go, it gives no value until the next complete scan
of its family binds it again, and the sample asks for a scan. One function of each family does
this, and no other code of a sample changes a binding.

A change of settings restarts the measurement (a resume is a change of settings too). The
baselines and the temperature readings go, and a device scan comes before the next sample. Thus
no value mixes the old and the new settings, for example the old interval, interface or hidden
disks. Each rate is warming up for one interval; RAM needs no baseline. The temperature cadence
stays: a sensor reads no sooner than one temperature interval (at least one second) after its
last read. Until then it is warming up, which can be several samples at a short interval.

Discovery runs at startup, every 30 seconds and after each change of settings. These events
ask for an earlier scan, at most one in 2 seconds: a change of the names in `/proc/diskstats` (a
disk that appears or goes away); a device that a sample cannot confirm (see above); a wanted
interface that differs from the binding, also when none is bound, or a read that fails while a
sample finds it (see below); a CPU in `/proc/stat` that is not in the topology. The worker makes
a scan only when a sample begins. Thus a periodic scan comes with the first sample that begins 30
seconds or more after the last scan, and the time between two scans can be longer than 30
seconds. The names in `/proc/diskstats` are read just before each scan, so a change of the names
during a scan asks for another scan. If that read fails, the first sample that reads and parses
the file asks for a scan. A sample finds a disk that appears by a new name in `/proc/diskstats`.
After a failed disk scan, the samples do not read the file until the next scan. Two cases give no
new name: a disk that was empty (size 0) at the last scan gets a size with no partition, for
example a card reader that gets a medium, because an empty disk has its record in that file too;
and a disk that goes away and comes back under the same name during a scan. Such a disk appears
at the latest at the next periodic scan (a limit of the first build).

Each sample also finds the interface that the settings want, by the rule of the scan (see "Automatic
interface"). It does this while the network gauges are shown and the last network scan did not fail
(for the automatic choice, also its route read). If that interface differs from the current
binding, or a read fails, the sample asks for an earlier scan and shows no rate of the old binding:
an error with the reason of the failed read, else the reason below (unavailable). The binding and
its baselines go, so no rate comes until a scan binds an interface again, and the first rate after
that scan is warming up. If the settings want no interface that is present and none is bound, the
sample asks for no scan and shows the same reason. The reason is
"Select an available, unambiguous device in Settings" when the last scan selected no interface,
else "Network interface changed since the last device scan". For the automatic choice, a sample
reads `/proc/net/route` and, of each interface with an IPv4 default route, `type`, `ifindex`,
`operstate` and the `device` link. For a selected interface, it reads these files of that
interface only.

- **CPU.** The per-CPU lines of `/proc/stat`. Busy time is user, nice, system, irq, softirq and
  steal; total time adds idle and iowait. Guest time is already in user and nice. The kernel
  counts in `USER_HZ` ticks (100 each second here), so a one-second value has steps of 1%. Each
  per-CPU line has at least the ten fields of Linux 2.6.33, and each field is a number. If one of
  the eight counters goes back (iowait can), the CPU starts a new baseline, also when the sums
  grow. An offline CPU is unavailable; a CPU that is not in the topology asks for a scan and is
  unmapped until a complete scan. A scan that removes a CPU from the topology also removes its
  baseline, so the CPU primes again when it returns. A complete scan also removes a CPU that only
  `/proc/stat` showed; a failed scan keeps it.
- **Topology.** `/sys/devices/system/cpu/online` and `cpuN/topology/core_cpus_list`. CPU n has
  the identity group n / 64, number n % 64. Cores are numbered in the order of their first CPU.
  The list of each online CPU must contain that CPU, and the lists of two online CPUs must be
  equal or have no CPU in common, also no offline CPU. Other lists and an empty `online` list
  fail the topology scan, and the last complete topology stays.
  The hybrid PMU lists give the class: `/sys/devices/cpu_core/cpus` is class 1 (P), and
  `/sys/devices/cpu_atom/cpus` and `/sys/devices/cpu_lowpower/cpus` are class 0 (E). The CPUs of
  `cpu_lowpower` also get the low-power mark (`Processor::low_power`). Linux 6.13 and later put
  the low-power E-cores of Arrow Lake-H in the `cpu_lowpower` list. The low-power E-cores of
  Meteor Lake are in the `cpu_atom` list, but they have no cache of level 3
  (`cpuN/cache/index*/level`), which the other E-cores share with the P-cores. So when some online
  `cpu_atom` CPUs have a cache of level 3 and some have none, the CPUs with none get the mark, and
  their class does not change. When the cache data of an online `cpu_atom` CPU is not complete (no
  `cache` folder, no `index*` entry, or a `level` that cannot be read or is not a number), no mark
  changes, and this is no error. Cache data that differs between the CPUs of one core counts as
  data that is not complete. The bar shows two groups: large tiles for class 1, then small tiles
  for class 0. In the rows of the small tiles, the E tiles start at the start of the row and the
  low-power tiles end at the end of the last row, with the free cells between them. With no free
  cell, the low-power tiles follow the E tiles. The mark adds no row, so the bar is as thick as
  with no mark. The P and E summaries count the low-power E-cores as E, and the tooltip shows the
  class number. Without the lists, no CPU has a class or a mark, and the CPU shows as uniform. A
  list that cannot be read, a malformed list, a CPU in two lists, and two classes or two marks in
  one core fail the topology scan, and the last complete topology stays.
- **RAM.** `MemTotal` and `MemAvailable` of `/proc/meminfo`. Used memory is total minus
  available, as in `free`.
- **Disks.** The devices in `/sys/block` whose name is in a shown class (table below), that are
  not `hidden` and that are not empty (size 0). A `hidden` device is an NVMe multipath path or a
  namespace that the driver cannot use. A `hidden` file other than 0 or 1 fails the disk scan.
  Partitions are not in `/sys/block`. More than 1,024 disks fail the disk scan, because the
  shared layout shows no disk for more; the last complete disks stay. The label is the name and
  `device/model`. A missing model file, or a model of only spaces and tabs, gives
  "Storage device". Another read failure, also a model over one page, fails the disk scan.
- **Disk identity.** The identity is `wwid:` and the WWID, else `path:` and the resolved sysfs
  path. NVMe writes the WWID in the folder of the block device, SCSI in `device/wwid`. A missing
  file means no WWID. ENXIO or EINVAL from `device/wwid` means no WWID too: the kernel gives them
  for a SCSI device without VPD page 0x83, for example most USB disks. Other read failures, an
  empty WWID and a WWID over one page fail the disk scan, so a read failure cannot give a disk
  another identity. A WWID or a resolved path that is not valid UTF-8 fails the disk scan too,
  because two such values could give one identity. So does an identity that the model cannot
  keep: one with a C0 control character or with more than 1,024 characters. If two disks report
  the same WWID, both use their paths. A disk that was known by that WWID changes its identity at
  that scan, or at the next complete scan when that scan fails, so its hidden state, session
  peaks and continuity start again. The process keeps such a WWID, so a disk does not change its
  identity again when the other disk goes away. A scan records the WWID when it reads the second
  disk, also when a later disk fails that scan.
- **Path identity (limit).** A path identity contains kernel names, for example the block name
  and the SCSI host number of a USB disk. When a disk with a path identity is connected again, it
  can get another path. Its hidden state, session peaks and continuity then start again.
- **Disk rates.** Read and write rates are sectors of 512 bytes from `/proc/diskstats`. Each
  record has 11, 15 or at least 17 counters (Linux 2.6.25, 4.18 and 5.5), and each counter is a
  number. Active time is `io_ticks` (milliseconds with I/O in flight) over the elapsed time, as
  `%util` of `iostat`. Above 110% it is an error, else it is limited to 100%. The kernel writes
  each disk one time, so a file in which two records have one device number or one name is
  malformed: each shown disk gets the read error for that sample, and its baselines, its binding
  and its temperature stay. One exception: Linux before 6.1 gives no device number to a hidden
  disk (an NVMe multipath path), so its record has the number 0:0. Records with 0:0 are not
  compared by number, only by name. Linux 6.1 and later give a hidden disk its own number. No
  shown disk has 0:0, because the kernel writes the `dev` file only for a major number other
  than 0. A device name is one field with no space and no tab. The administrator can give an
  `md` array or a `null_blk` device a name with a space or a tab. While that device exists, the
  file is then malformed, or the record of that device has only the first word as its name (a
  limit of the first build).
- **Disk binding.** The binding of a disk is its identity, its name, its device number and its
  `diskseq` (Linux 5.15 and later). The kernel gives a new `diskseq` to each new disk or medium,
  also when the disk gets the old name and number. Each sample takes the `/proc/diskstats` record
  with the device number of the disk, and that record must have the name of the disk. Then it
  reads `diskseq` after the counters. No such record, another name, a different or malformed
  `diskseq`, or a `diskseq` that cannot be read (also a missing file) rejects the disk: its
  baselines go, the sensor binding of its controller goes, and the sample asks for a scan. A
  rejected disk has no rates and no temperature until the next complete disk scan, which binds it
  and its sensor again.
  The other namespaces of that NVMe controller show no temperature until that scan either; they
  show the reason of the rejected disk. The temperature pass reads `diskseq` again after the
  sensor read, also after a failed read, so a disk that changed or went away before that read is
  rejected too. The pass copies the readings into the snapshot after these checks, so each
  namespace of the controller shows the rejection in the same sample. A complete scan in which the
  binding of any disk differs from the last complete scan, also by a disk that appears or goes
  away, restarts the rates of all disks for one interval (a limit of the first build), and so does
  a failed disk scan. A complete scan that changes no binding, or only a label, keeps the
  baselines.
- **Kernels without `diskseq`.** The `diskseq` file is a property of the kernel. After one disk
  gave a `diskseq` in this process, also in a scan that failed later, a disk without the file fails
  the disk scan (the last complete disks stay), and a sample rejects it. Only when no disk gave a
  `diskseq` (a kernel before Linux 5.15) are the name and the device number the only checks. A
  disk that is replaced under the same name and number between two scans then gives its counters
  to the old identity until the next scan.
- **Network.** `statistics/rx_bytes` and `tx_bytes` in `/sys/class/net/<interface>`. Each sample
  finds the wanted interface first (see "Each sample also finds the interface" above). Thus a
  bound interface that went away before the sample gives "Network interface changed since the
  last device scan". The counter read then checks that the entry of the bound name is a folder
  (see "Interface list"). An entry that goes away between these two steps, or is not a folder
  then, gives `Interface <name> is not present (errno 2: No such file or directory)`
  (unavailable). Then the sample reads `ifindex` before and after the counters. Both values must
  be equal, valid and the bound index. Else, also when the entry check or an `ifindex` read
  fails, the binding and its baselines go and the sample asks for a scan, as above. When the index
  is confirmed, a failed or malformed `operstate`, `rx_bytes` or `tx_bytes` of the counter read
  gives an error (unavailable for a missing file or device); the baselines go, the binding stays,
  and the counter reads wait 1, 2, 4, 8, 16 and then 30 seconds. An operational state other than
  `up` or `unknown` is "Interface is disconnected". The state must be one of the names of the
  kernel: `unknown`, `notpresent`, `down`, `lowerlayerdown`, `testing`, `dormant` or `up`. Other
  text, also an empty text, is a read failure: it fails the network scan, and in a sample it gives
  an error, not a disconnection.
- **Interface list.** An entry of `/sys/class/net` that is not a folder after its link is
  followed, for example the file `bonding_masters` of the bonding driver, is not an interface. It
  is not listed, and a selected name of such an entry is not present. The loopback interface
  (`type` 772) is not listed. An interface without a
  `device` link is labelled "(virtual/tunnel)". A missing `type`, `ifindex` or `operstate` means
  that the interface went away. A failed check of the entry, or another read failure of these
  files or of the `device` link, fails the network scan, and so does a `type` or an `ifindex`
  that is not a number in its range. An interface whose name is not valid UTF-8 or has a control
  character (C0, DEL or C1) is not listed and is never the automatic choice, because the model
  cannot keep that name as an identity.
- **Automatic interface.** The automatic choice is the hardware interface that is up and has the
  lowest-metric IPv4 default route in `/proc/net/route` (main table). Equal lowest metrics are
  ambiguous, as on Windows. `/proc/net/route` shows only the first next hop of a multipath route.
  Thus the automatic choice sees one interface for a multipath default route. It can take that
  interface although the route has more, and it can take a route with a higher metric when that
  interface is not up. For such a host, select the interface in the Settings window. IPv6 routes are
  not used, because `/proc/net/ipv6_route` lists all routing tables and does not show the table.
  Thus a host with only an IPv6 default route has no automatic choice; the user selects the
  interface in the Settings window. The header and each record of `/proc/net/route` must have the 11
  columns of the kernel with valid numbers, else the route read fails. The destination, the gateway
  and the mask have exactly eight hexadecimal digits (`%08X`), and the flags have four (`%04X`), as
  the kernel writes them. The metric is an unsigned 32-bit number. Linux before 6.14 writes it with
  `%d`, so a metric above 2147483647 is negative; Linux 6.14 and later write it with `%u`. Both
  forms are read as the unsigned value. If the bound automatic choice goes down, or another
  interface becomes the choice, the sample that finds the change asks for a scan and shows no rate
  of the old binding. Each sample finds the automatic choice one time, before its counter read. A
  link that goes down between these two reads shows as disconnected ("Interface is disconnected") in
  that sample, and the next sample asks for the scan (a limit of the first build). A selected
  interface that goes down stays bound and shows as disconnected; route changes do not affect it.
- **Temperature sources.** CPU: the hwmon `coretemp` inputs with the exact label "Package id " and a
  decimal number, the hottest when there are several. NVMe disk: the hwmon `nvme` input with the
  exact label "Composite" under the controller. A label that begins with the text of its source
  ("Package id " or "Composite") and is not complete fails the sensor search, so a malformed label
  cannot hide a hotter sensor. Other labels, for example "Core 0", are other channels. A channel
  is `temp<N>_label` with a positive decimal N and no leading zero. The scan keeps the resolved
  hwmon folder, so a later entry with the same `hwmonN` number is another folder. Each read checks
  the driver name and the label again after the values, also when the power state stopped the
  read. A difference or a failed read of these files rejects the source: it loses its reading,
  shows unavailable with the reason ("Temperature sensor changed since the last device scan"),
  gets no read until the next scan binds it again, also when the sensor is as before again, and
  asks for a scan. RAM and GPU temperatures are not available.
- **NVMe multipath (limit of the first Linux build).** The sensor search looks only in the
  `device` folder of the namespace. With native NVMe multipath, the shown namespace is a head under
  the NVMe subsystem (`nvme-subsys<N>`), and the hwmon entry belongs to each controller. Thus the
  search finds no sensor. Such a namespace is listed and has rates, but its temperature is
  unavailable with the reason "Drive temperature interface unavailable", the reason of a disk
  without a sensor. This build does not find the controllers of a namespace head.
- **Sensor search.** A missing entry, `name` file or label file means that it is not there. A
  read failure of `/sys/class/hwmon`, of an entry, of its `name` file, of a label or of the
  controller folder fails the search of that source, and so do more than 64 matching channels in
  one entry. Thus a smaller sensor set, for example one package of two, is never used. The source
  gives no value until a later scan finds all of its sensors.
- **Temperature bindings.** A scan that finds no sensor for a source gives it no value at once,
  with the reason of that scan, also when the scan before found no sensor either. A scan
  that binds other sensors, or that binds a controller folder to another disk (another identity
  or `diskseq`), removes the last reading: the source is warming up until its next read. The
  cadence of the reads stays.
- **Temperature reads.** Each source has at most one read for each interval (at least one
  second), also across worker replacement. The NVMe namespaces of one controller share one
  source, so its sensor has one read for each interval. Failures wait 2, 4, 8, 16 and then 30
  seconds, and a source without a sensor waits 30 seconds. A new binding stops the wait.
- **Drive power state.** An NVMe source reads the PCI runtime power state
  (`device/power/runtime_status` of the controller) just before each read of a sensor file, with
  no other file of the controller between them. Only `active` and `unsupported` (no runtime power
  management) allow the read, because a read can wake a sleeping controller. `suspended`,
  `suspending` and `resuming` give "Drive is sleeping; temperature query skipped" and a new try
  after one interval. `error`, another text, a missing file and a read failure give no value and
  the waits of a failure. The state can change between the check and the read; a program cannot
  close this window.
- **Device limits (limit of the first Linux build).** The Linux build reads no `temp*_max` and no
  `temp*_crit`. Thus the temperature details have no device warning and no device critical value.
- **GPU.** Not collected in the Linux build. The GPU gauges are unavailable, with a reason when
  they are shown, also during and after a suspend.
- **Display continuity.** The Linux worker gives each sample that it delivers to the shared
  `DisplayContinuity`, at the same place as the Windows worker (see "Display continuity" above).
  Thus a reading that is in the sample and has no new value keeps its last valid value on the bar
  as a retained observation, and the details give its age. This holds for a rejected disk until
  the next scan, for the selected network when no interface is bound, and for a temperature source
  that is rejected or failed. A disk that a complete scan removes is not in the later samples, so
  it has no place on the bar; `DisplayContinuity` keeps its observation for a disk that returns
  with the same identity. In this section, "no rate", "no temperature" and "unavailable" describe
  the raw sample, which says why there is no new value.

The disk filter shows only whole disks of the disk drivers, by the kernel name in `/sys/block`.
When it is not clear that a device is a whole disk, it is not shown.

| Kernel name | Shown | Reason |
| --- | --- | --- |
| `sd<letters>` | yes | SCSI, SATA and USB disks |
| `nvme<subsystem>n<namespace>` | yes | NVMe namespace |
| `mmcblk<card>` | yes | The main area of an eMMC or SD card |
| `vd<letters>`, `xvd<letters>` | yes | The disks of a virtio or Xen guest; Windows shows the disks of a virtual machine too |
| `nvme<subsystem>c<controller>n<namespace>` | no | An NVMe multipath path of a shown namespace |
| `mmcblk<card>boot<n>`, `mmcblk<card>gp<n>`, `mmcblk<card>rpmb` | no | eMMC hardware partitions of a shown card |
| `sr*`, `fd*` | no | Optical and floppy drives |
| `loop*`, `ram*`, `zram*`, `pmem*` | no | A file, RAM or persistent memory |
| `dm-*`, `md*`, `zd*` | no | Stacked on other disks: device mapper, software RAID, ZFS volume |
| `nbd*` | no | Network block device |
| Partitions and other names | no | Not a whole disk of a disk driver |
