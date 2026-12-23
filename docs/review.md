# Review record

## v1.5.0 Linux port and Windows compatibility

Reviewed [PR #1](https://github.com/Vorta/Loadbar/pull/1) against v1.4.0. The PR leaves
Windows AppBar, providers, monitor matching and registry storage intact. Windows sets no
low-power CPU marks. The only intended Windows UI changes are the square default and
shorter gap tooltip. A saved rectangle preference still wins.

- The checkbox test set the state it was about to assert. It now inspects the populated
  control first. The rendering suite checks each default square's identity on all edges
  and switches to rectangles and back. The layout uses the sorted low-power flag directly,
  avoiding a second scan of every hybrid class.
- Linux CPU tooltips named a Windows counter. Both initial and refreshed text now name
  `/proc/stat`. Linux errors no longer suggest changing disabled GPU or monitor controls.
- The configure presets filtered hosts inconsistently, and build and test presets exposed
  both hosts. Each list now exposes only runnable native configurations. A long Windows
  PATH no longer prevents the pinned developer environment from starting.
- Linux installation now includes the MIT notice alongside the existing OFL notice.
  Windows still ships as one executable. See [test results](testing.md) and
  [package checks](packaging.md) for coverage and outstanding manual verification.

## v1.4.0 whole-codebase review

The initial read-only review used four independent scopes. The existing Release CTest
run passed 4/4 in 5.27 seconds. The reviewers confirmed the following gaps that the
existing suites did not cover.

| Scope | Confirmed gaps |
| --- | --- |
| Desktop and settings | Sign-in registration failure could lose session notifications. Legacy thickness could remain in percentage units on disk. A successful migration could leave untouched fields looking edited. Fine wheel deltas and literal tooltip characters were lost. |
| Recovery | A stale worker generation could initiate sampling or update retained data. A failed terminal post could hide worker exit. Open Settings could show old readings after failure. Direct2D loss could wait indefinitely for another paint or repeatedly rebuild at sample cadence. |
| Telemetry and presentation | NIC LUID reuse could attribute traffic to a different interface. Incomplete GPU or NIC discovery could look like removal. Automatic selection could accept a colliding stable identity. Same-model adapters were hard to distinguish. Incomplete CPU classification could give an unknown thread the E-core shape. |
| Build and packaging | The ASan probe cached a failed Debug-mode check. Fresh configure left unresolved module-map references for clang-tidy. Pointer size alone did not prove x64. Diagnostic switches could survive into the packaging preset. A packaging failure could mix new and old files. |

These are source, API, and deterministic test findings. The live performance procedure and
its limits are recorded in [performance.md](performance.md).

After the correctness fixes, a separate performance pass reviewed the collector and PDH hot
paths, layout and rendering, desktop/Settings scheduling, and build tooling. It removed
cached-inventory rescans, unusable GPU memory queries, an unused system-volume probe, warm
PDH sizing calls, repeated layout allocations, unnecessary paints and timer wakeups, and
duplicate compilation. [Measured work reductions and their scope](performance.md#v140-passive-baseline).

The first whole-tree closure review identified unrelated counter resets on display and
device notifications, a thermal polling cadence bypass during reconfiguration, repeated
formatting of unchanged readouts, and temporary disk diagnostics allocated on each sample.
It also checked the opaque monitor identity conflict. Settings now explains when Windows
reports a conflicting identity and allows the user to select that display again.

A fresh whole-tree review found that a failed worker could leave a visibility change waiting
for a repaint and that a visible GPU with an unverified binding could retain its inactive
counter buffers. It also found that shared thermal timestamps could let a slow provider
shorten another sensor's interval, and that native tooltip auto-pop could leave invisible
formatting work scheduled. Settings now invalidates visual changes independently of the
worker. The GPU releases scratch storage while preserving the separately retained readings.
Each thermal provider measures its own attempts, including across worker replacement.
Native tooltips obtain fresh text on request and stop scheduling age refreshes after they
close. The hidden-window and telemetry suites cover these cases.

A subsequent pass found the same idle-scratch retention after an unverified disk scan.
Both disk counter sources now release their buffers until discovery verifies the bindings.
It also identified that a shared cycle-start timestamp understated the age and could
misstate the interval of later counter observations when an earlier provider took longer.
The same pass found redundant diagnostic copying for disabled thermal sources and a
signed-zero formatting mismatch. Presentations now display both forms of zero identically.

A later review found that the shared-memory fallback could retain PDH resources indefinitely
after dedicated GPU memory began supplying valid readings. A bounded idle period now releases
the fallback query and buffers when dedicated observations are stable.

After one clean review, the next reviewer found that changing geometry could discard a
working primary-monitor fallback while the preferred monitor was returning. Settings now
resizes the fallback in place and rolls back an unsuccessful explicit monitor change to
the working reservation. A follow-up review found that an eligible preferred monitor also
needed a new probe after earlier placement retries had run out. Hidden-window regressions
exercise both settings paths, exhausted retries, and eventual return. A companion regression
covers applying geometry that fails on the fallback but succeeds on the preferred display.
The next review found the same transition during Shell-driven layout. If both placements
fail, losing the working fallback now re-arms a bounded retry without forgetting that the
primary was the last working reservation. Tests cover immediate and delayed preferred-display
recovery and restoring the primary first when the preferred display still cannot accept placement.

A later performance sweep found that hidden disk rows still constructed paused diagnostic
strings and copied retained values even when Settings supplied the pause label separately.
Hidden disk, GPU and network readings now leave their retained values and peaks in the
worker's caches until the components are shown again.

After those fixes, two fresh independent whole-worktree reviews concluded consecutively
with no actionable findings on the final implementation. Both covered desktop recovery,
Settings, provider and worker lifetimes, renderer caches, build resources and package
staging. Both checked the diff, and the second inspected the integrated test and PNG
comparison results. [Automated checks and remaining live procedures](testing.md#whole-codebase-review-follow-up-140).

Independent adversarial and optimization reviews informed the implementation before the
initial 1.0.0 commit. Findings were fixed with regression coverage; final implementation
and release-preparation rounds each ended with two independent consecutive clean reviews.

## 1.1.4 Settings review

On 2026-10-09, separate adversarial and performance subagents reviewed the final pending
Settings implementation, including the Close rename, and found no actionable issues.
The adversarial review covered checkbox painting, draft cancellation, Close versus shutdown,
tray-unavailable behavior, notification filtering, mnemonics, footer wrapping/reparenting,
keyboard order and regression coverage. The performance review checked GDI/USER ownership,
event-driven layout, hidden Settings scheduling and unchanged collection/render hot paths.
Both were read-only source reviews; builds and tests were run separately as recorded in
[testing.md](testing.md). Neither review establishes live behavior or measured overhead.

## Logical-processor/performance update

Two independent consecutive adversarial/performance reviews found no actionable issues in
this update. Reviewers checked per-thread tile identity/status and layout reordering, GPU
scratch-reference lifetimes and aggregation semantics, Hide/deactivation ownership, glow
bounds and DIP mapping, and network backoff/recovery. The first independently ran the Debug
model and offscreen renderer executables and inspected the eight-thread preview; the second
ran both Release-candidate executables. Both checked the diff. Neither launched an AppBar or
changed user settings. These reviews do not establish production overhead or hardware accuracy.

## 1.1.0 local change review

Two independent consecutive adversarial reviews found no actionable defects in the final
visibility/square-core implementation. Both also checked the final test-only widening fix.
Reviews covered settings migration/drafts, selective resets and coalesced generations,
continuity, dynamic widget indices, rendering caches, deadlines, and documentation.
Separate deterministic probes against the production model passed 9,740 and 11,113 feasible
randomized layouts respectively; the second also preserved GPU memory readings across 100
hidden snapshots. These were scratch correctness probes, not performance measurements.

## Drive visibility review

The first round reproduced an empty-list keyboard defect: Space could create a meaningless
checkbox on the no-drives informational row. Disabling the empty checklist and re-enabling
it on discovery fixed the issue; native tests cover interaction eligibility and transitions.

Two independent consecutive follow-up reviews found no actionable defects. They covered
schema 9 migration/bounds, sorted exclusion invariants, draft/hotplug handling, query pause
and reopening, retained values/peaks, deadlines, widget identity remapping and render caches.
The first independently checked 20,000 deterministic hide/show operations against a `std::set`
oracle, canonical serialization and malformed records in an isolated model executable. The
second independently ran the Debug unit and hidden native Settings executables; both exited 0.
No reviewer launched an AppBar, changed user settings or treated these checks as hardware evidence.

## Coverage and resolved findings

| Area | Representative corrections |
| --- | --- |
| Shell/layout | Bounded renegotiation after Shell edge shortening, settled-position loop prevention, resize-driven invalidation |
| Discovery | Transactional disk enumeration; retained CPU/disk identities and diagnostics through failures and worker replacement |
| Metrics/delivery | Correct NIC observation intervals, per-metric stale deadlines, catalog preservation during coalescing, last-valid continuity |
| Settings | Command filtering, dirty-state handling, responsive readings/footer, keyboard traversal, monitor refresh independent of telemetry |
| Rendering | Atomic resource recovery, solid CPU cells, utilization-dependent high-contrast colors, bounded scale-aware caches |
| Resources/tray | Manifest/license incremental dependencies, exact embedded notice tests, standard version-4 tray tooltip |
| Tooling/media | Optional fixture isolation from normal execution and standalone analysis; reproducible normal-mode README animation |

Current behavior is described in [architecture.md](architecture.md), [metrics.md](metrics.md)
and [design.md](design.md). Commands, automated results and manual procedures are consolidated
in [testing.md](testing.md); performance and packaging have separate evidence documents.

A clean source review means no additional actionable finding in its scope. It does not prove
live Shell behavior, hardware accuracy, production overhead or standalone compatibility.
The README media is synthetic; no reviewer used it as hardware evidence.

## CPU content-width follow-up

Two independent consecutive reviews found no actionable defects in grid-sized CPU allocation
and redistribution to equal-width non-CPU graphics. They checked narrow/wrapped/vertical
layouts, uniform/hybrid/empty/high-count topology, hidden devices, compact-fit monotonicity,
thickness magnification, alignment, DPI snapping and renderer hit/invalidation geometry.
Both ran the Debug model executable successfully. Final documentation and RAM-ellipsis
fixture adjustments were rechecked independently; all truncation assertions remain intact.
Live AppBar appearance and production performance were not exercised.

## Unreleased GPU fallback and presentation preferences

After correcting a Markdown table delimiter and the future-schema test label, two fresh,
independent adversarial reviews completed consecutively with no actionable findings. They
covered dedicated/shared/retained memory scope and age, adapter changes, two-engine layout,
P/E square sizing, complete thread coverage, vertical allocation/fill/icon placement, cache
invalidation, native draft/Cancel and interaction gates, schema-10 migration, regression tests
and documentation. Both inspected generated production-renderer previews and ran diff checks.
The earlier acceptance reviewer also ran the Release model and hidden-settings test binaries.

These reviews did not launch an AppBar or Task Manager, compare hardware counters, measure
production resource usage, or test standalone packaging. Automated verification is recorded
in [testing.md](testing.md); manual gates remain pending.

## Unreleased edge-aware CPU and hover layout

The first review was clean. The second found a reproducible uniform/unknown CPU square-fit
gap: 128 threads could occupy only part of the declared cross-strip band. A regression
failed before the fix; complete occupied-row fitting corrected it. Both reviewers then
independently reviewed the final implementation, consecutively reporting no actionable
findings. Both confirmed the final explicit integer-row calculation required by clang-tidy.

Their scope included resolved-edge propagation, CPU identities/readability, square fitting,
P/E sides, remaining device allocations, cache invalidation, hover rotation/clipping and
resource-failure recovery. Each ran a model test executable; neither launched the AppBar,
measured production overhead, or validated hardware/standalone behavior. Full automated
verification and the pending interactive procedure are in [testing.md](testing.md).

## 1.1.3 publication review

At the owner's request, a fresh subagent independently reviewed the complete feature diff
before publication, including GPU memory fallback/continuity, schema-10 settings,
interaction gates, CPU fitting and vertical rendering. It reported no actionable findings
and independently ran the Release model test executable successfully. No code changes were
needed from this review. The owner also reported that the application looks and works
correctly during their manual use; no detailed hardware or test-matrix coverage was claimed.
