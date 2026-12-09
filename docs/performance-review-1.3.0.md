# Loadbar 1.3.0 performance evidence

Initially observed on 2026-10-09, using the final Release executable from the worktree based on
`d80aeb11d1883972d8c2705ed448e251ba21f9fd`. The running copy matched the packaged 1.3.0
executable by SHA-256:
`ddf03d8fcb1d3518df2cddef02bfe56aa319a925954e4c8e737456cac87fc443`.
The source is preserved by the `v1.3.0` release tag; the binary hash identifies this observation.

## Method and configuration

A read-only observer sampled the already-running process every five seconds after a
30-second observer warmup. Its 121 samples covered **601.91 seconds**, 20:37:58–20:48:00 UTC.
There was no AppBar launch, settings change, generated workload, debugger or application
instrumentation. Builds and tests ran after the interval. Ordinary desktop activity was
uncontrolled; five-second polling can miss brief peaks and the observer's overhead was not
separately measured.

Settings and window geometry matched at both endpoints: **250 ms sampling**, Top, 60 DIPs,
CPU squares and temperatures enabled, GPU/network visible, no hidden drives, hover info
enabled, tooltips disabled, and **Always show readout off**. The bar was 2160 × 90 physical
pixels at 144 DPI. The Settings window existed but was hidden at both endpoints. These
preferences do not prove that every provider returned valid observations.

Host: Windows 11 26H2 build 26300.9550, Intel Core Ultra 9 275HX, 24 logical processors.
A module snapshot included NVIDIA `nvwgf2umx.dll` 32.0.16.1742, Direct2D, DirectWrite, D3D11,
DXGI and DXCore; no NVAPI/ADLX/IGCL library appeared in that snapshot. This is not continuous
module tracing or a complete device inventory. Toolchain: [toolchain.md](toolchain.md).

The observer used process CPU time, private bytes, working set, handles and thread counts,
plus `GetGuiResources` and `GetProcessIoCounters`. A per-monitor-aware observer queried
window dimensions without moving windows. Local raw metadata, samples and summary remain
under ignored `out/performance-1.3.0/`; the report contains no private device identifiers.
Exact observation and summarization commands:

```powershell
pwsh -NoProfile -File out/measure-loadbar-1.3.0.ps1 -TargetProcessId 37704 -WarmupSeconds 30 -DurationSeconds 600
python out/summarize-performance-1.3.0.py
```

## Results

| Measure | Observed result |
| --- | --- |
| Total process CPU | 7,531.25 ms / 601.91 s = **12.51 ms/s** |
| One-core-equivalent CPU | **1.251%** |
| Whole-machine-normalized CPU | **0.0521%** across 24 logical processors |
| Private bytes | Median **67.09 MiB**; range **67.05–67.09 MiB** |
| Working set | Median **72.88 MiB**; range **72.84–72.96 MiB** |
| Memory endpoint changes | Private **0 MiB**; working set **−0.086 MiB** |
| Handles | 627–630; start/end 629 |
| Threads | 31–32; start/end 32 |
| GDI / USER objects | Constant 55 / 69 |
| Process read/write I/O | Zero additional operations and bytes in both categories |
| Other process I/O | 12,696 operations / 10,986,280 bytes |

CPU is `delta CPU milliseconds / elapsed seconds`; divide by 10 for one-core percent,
then by 24 for whole-machine percent. Private bytes and working set are distinct measures.
No sustained memory or resource-count growth was observed during this interval; that is
not a one-hour leak/lifetime result. Other I/O cannot be classified as disk writes or
network traffic from these counters alone.

**CPU and private memory exceeded the provisional 10 ms/s and 64 MiB targets.** This was
the existing 4-Hz configuration, not the prescribed controlled 1-Hz gate. No pass is claimed,
no linear extrapolation to 1 Hz is made, and older observations are not controlled comparisons.
Readout-on overhead was not measured. GPU/DWM attribution, paints per sample, collector/render
cost separation, vertical layouts, workload coverage, absent/present comparisons, hardware
accuracy and the one-hour soak remain pending.

## Follow-up after nearly twelve hours — 2026-10-10

A second passive observation confirmed the **same process**, by PID and exact start time
(`2026-10-09T20:22:57.7393662Z`), and the same release executable hash. At the final sample,
its wall-clock age was **11 hours 54 minutes**. This does not establish uninterrupted active
sampling: lock/suspend and activity during the overnight gap were not recorded.

After another 30-second observer warmup, 121 five-second samples covered **601.62 seconds**,
08:07:20–08:17:22 UTC. The method and host were unchanged. Recorded preferences, module snapshot
and window inventory/geometry matched the earlier observation; settings and windows also
matched at the new endpoints. Sampling remained **250 ms with readouts off**, temperatures
and CPU squares on. The application and desktop were not reconfigured. No builds, tests,
generated workload or application instrumentation ran during collection.

| Measure | Follow-up result |
| --- | --- |
| Total process CPU | 6,781.25 ms / 601.62 s = **11.27 ms/s** |
| One-core-equivalent CPU | **1.127%** |
| Whole-machine-normalized CPU | **0.0470%** across 24 logical processors |
| Private bytes | Median **67.72 MiB**; range **67.69–67.73 MiB** |
| Working set | Median **68.03 MiB**; range **66.48–68.04 MiB** |
| Memory changes within this window | Private **−4 KiB**; working set **−1.25 MiB** |
| Handles | 627–631; start/end 629 |
| Threads | 31–32; start/end 32 |
| GDI objects | Constant 56 |
| USER objects | 69–70; start/end 69 |
| Process read/write I/O | Zero additional operations and bytes in both categories |
| Other process I/O | 12,731 operations / 11,023,452 bytes |

Comparing the two **final endpoints**, 11 hours 29 minutes apart, private memory rose from
67.08594 to 67.71875 MiB: **+648 KiB (+0.633 MiB)**. Working set fell from 72.87500 to
66.77734 MiB: **−6.098 MiB**. Handles stayed at 629, threads at 32 and USER objects at 69;
GDI objects changed from 55 to 56. No sustained upward resource trend was observed within
the new window. Two separated windows cannot locate when the small increases occurred,
establish their cause, reveal intervening peaks, or prove leak-free operation.

The lower CPU reading is not a measured optimization: the executable is identical and the
workload was uncontrolled. **CPU and private bytes still exceeded the provisional targets**
in this 4-Hz configuration. The overnight endpoint comparison does not complete the continuous
one-hour soak/reconfiguration gate. Controlled 1-Hz and readout-on measurements, GPU/DWM
attribution, workload coverage and the other pending checks above remain outstanding.

Raw follow-up files are kept separately under ignored `out/performance-1.3.0-long-running/`;
the original raw evidence is preserved. Commands:

```powershell
pwsh -NoProfile -File out/measure-loadbar-1.3.0-long-running.ps1 -TargetProcessId 37704 -WarmupSeconds 30 -DurationSeconds 600
python out/summarize-performance-1.3.0-long-running.py
python out/compare-performance-1.3.0.py
git -c core.safecrlf=false diff --check
```

All completed successfully. Data checks confirmed 121 samples, more than 600 seconds,
monotonic timestamps/CPU/I/O counters, positive resource counts and matching process identity.
The executable hash was rechecked after collection. Only performance documentation changed;
application builds and tests were not repeated for this evidence update.

## Independent review

The performance subagent found no actionable issue in bounded text/layout/glow caches,
sampling and coalesced delivery, hidden-provider handling or resource cleanup. It ran:

```powershell
./out/build/windows-x64-release/loadbar_render_tests.exe ./out/performance-review-v130-render
```

Exit 0: 24 continuity/resize cases, 49 scaling cases and 65 offscreen fixtures passed,
including readout cache reuse and resource reconstruction. This establishes tested code
properties, not production performance. No speculative runtime optimization was made.
