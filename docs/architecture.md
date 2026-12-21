# Architecture

Loadbar is a native Win32 application with four static component libraries and one executable.
A Linux build is in progress; it compiles `src/model`, the Linux telemetry, the Linux renderer,
the settings file, the single-instance lock and their tests
([toolchain](toolchain.md#linux-in-progress), [Linux build](#linux-build-in-progress)).

| Directory | Responsibility |
| --- | --- |
| `src/model` | Metrics, status/rate arithmetic, identity parsing, settings, geometry and layout |
| `src/platform` | Win32 ownership, monitor identity, registry, instance mutex and Shell transport |
| `src/telemetry` | Discovery, persistent counters, network collection and sampling worker |
| `src/ui` | Direct2D/DirectWrite rendering and Windows text-scale notifications |
| `src/app` | Window callbacks, AppBar orchestration, Settings and shutdown |
| `src/platform/linux` | Linux only: file reads, UTF-8 text, descriptors, settings file and lock |
| `src/telemetry/linux` | Linux only: procfs/sysfs discovery, collection and the sampling worker |
| `src/ui/linux` | Linux only: Cairo/Pango rendering and the application font |

## Ownership and delivery

The UI thread owns windows, Shell registration and drawing resources. One joinable
`std::jthread` owns provider state and samples on interruptible waits. Missed deadlines are
skipped. Lock/suspend pauses sampling; resume re-primes counters.

A mutex-protected, one-slot mailbox publishes coherent snapshots with coalesced notifications.
No provider, Shell or graphics call runs under its mutex. Configuration generations reject
obsolete samples; a separate worker ID rejects late failure messages after Retry. Immutable
catalogs accompany snapshots so coalescing cannot lose discovery changes.

Application owns continuity, rate peaks, CPU identities and the completed device inventories
across worker replacement. Only the active worker accesses these objects; Retry joins the old
worker before replacing it. Provider details and retention bounds are in [metrics.md](metrics.md).

Shutdown closes publication, releases the AppBar/tray, stops timers, signals and joins the
worker, revokes callbacks, then destroys resources. Windows APIs that block synchronously can
delay the join; stop tokens do not cancel them. The text-scale callback's shared notification
target is cleared before revocation. Exceptions do not cross Win32 or worker boundaries.

## Placement and recovery

An injectable Shell transport implements AppBar registration and negotiation in physical pixels.
The pure placement model evaluates readable thickness against the Shell-adjusted edge, including
up to four negotiations if SETPOS further shortens it. Identical settled submissions reuse the
final rectangle to avoid notification loops. Display/DPI changes and re-registration invalidate
that constraint. The safety cap is 25% of the monitor's perpendicular dimension; impossible
layouts fail visibly instead of omitting widgets.

Display discovery joins active, available display-configuration paths to GDI desktop monitors
by source name and geometry. A portrait target can use source dimensions in landscape order,
so matching accounts for 90- and 270-degree rotation. AppBar placement uses GDI's desktop
rectangle in physical pixels. Ambiguous source-to-target mappings have no selectable identity.
Available monitor labels show dimensions, position and primary status to distinguish same-model
panels. Settings preserves the current draft on refresh, and an open context menu retains the
identities it displayed. [Display configuration](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-querydisplayconfig).

The saved choice uses a unique Windows stable monitor ID, with a unique, case-insensitive
interface path as fallback when it does not conflict with a known stable ID. Windows may
change its ID for monitors that report identical hardware identifiers or vary by input port.
When the same interface path reports a contradictory stable ID, Settings asks the user
to select the display again.
[Stable monitor ID](https://learn.microsoft.com/en-us/uwp/api/windows.devices.display.core.displaytarget.stablemonitorid?view=winrt-28000).

Startup places a ready preferred display immediately. An unresolved preference gets a
five-second grace period with checks every 500 ms. At the deadline the bar uses the primary,
retaining the preference. After retries at 1, 2, 4, 8 and 16-second delays, discovery waits
for events. Monitor arrival/removal, display updates, session unlock and resume reconcile
placement. Moving to a different display releases the earlier reservation first. If the
returning monitor cannot yet reserve space, a usable primary fallback is restored for the
next retry. Geometry changes for the same monitor preference resize that fallback in place.
If the earlier retries ran out and Windows now resolves the preferred monitor, applying
new geometry schedules a fresh bounded probe. When that geometry cannot be placed on the
fallback, the recognized preferred display gets an immediate attempt before Settings rolls back.
Shell-driven layout changes also try the preferred display if they lose a working fallback.
Losing both reservations starts bounded recovery even if previous display retries ran out.
That recovery can restore the primary first while the preferred display is still unavailable.
An unsuccessful explicit move restores the previous reservation and settings. Telemetry-only
layout events use the cached monitor list.

Fullscreen lowers z-order without activation and keeps the reservation. Explorer broadcasts
coalesce registration and tray restoration. Tray retries have their own bounded deadlines,
independent of placement. Only the explicit Settings command in the context menu presents
Settings. Failures are shown in the menu, details or Settings footer. When both the bar and
tray are inaccessible after retries, a separate Retry/Exit dialog provides recovery and
dismisses itself if either route returns.

Session notification registration has its own bounded retries when Windows services are still
starting. A successful registration reads the current lock state once. Later notifications
drive pause and resume without polling. A failed registration remains available through Retry.
[Windows session notifications](https://learn.microsoft.com/en-us/windows/win32/api/wtsapi32/nf-wtsapi32-wtsregistersessionnotification).

A session-local mutex with a user-only ACL enforces one instance per user/session. A second
launch reports the existing instance before creating an AppBar; there is no IPC payload.

The resolved edge travels from placement to layout and rendering; automatic is resolved before
geometry is requested. The edge is part of the layout-cache key, so equal-size Left/Right
switches refresh CPU placement and hover direction. Square fitting runs only on layout changes,
with at most 20 scale-fitting steps. Uniform square grids then check complete row arrangements
within the readable tile bound to fill occupied strip thickness. Hover rotation saves/restores
drawing transforms and clipping, including failed text-resource creation.

## Settings

A versioned registry value stores committed settings. Schema 14 appends the opaque stable
monitor ID. Schemas 1–13 retain their interface path when loaded. Successful placement on
the intended display saves legacy percentage-to-DIP conversion and any available stable
identity in one write. An open form updates only placement fields that still match their
previous committed values. While the preferred display is absent, any legacy percentage
conversion is temporary and uses the primary's geometry for that placement.
Schema 11 adds an independent popup-tooltip
flag, enabled for new installations and migrated from the old hover-info flag for schemas 1–10.
Schema 10 added CPU-square, hover-info and Task Manager click flags, defaulting to false/true/true
for schemas 1–9. These choices affect only UI behavior and do not restart collectors.
Show info on hover controls inline numbers; Show tooltips controls the bar popup. Disabling
tooltips pops and deactivates them with
[TTM_ACTIVATE](https://learn.microsoft.com/en-us/windows/win32/controls/ttm-activate), and switching
the option clears the text cache. The popup asks for current readings before it sizes its text.
It pauses while a changed layout is waiting to draw, so hit targets match the current snapshot.
Retention-age refresh follows native show and pop notifications independently of inline
numbers. The notification-area tooltip remains available.
[Native tooltip notifications](https://learn.microsoft.com/en-us/windows/win32/controls/tooltip-controls).
Schema 9 added a set of
explicitly hidden physical-disk identities to the independent GPU/network visibility flags and
whole-number thickness;
older schemas validate against their original bounds before migrating percentage/fractional
sizes and retired appearance/rate controls. Conversion uses the resolved monitor and DPI.
Schemas 1–7 migrate with both widgets visible and device preferences intact. Registry reads
have no write side effects. A save failure preserves the active in-memory configuration.
Schemas 1–8 have no disk exclusions. The bounded set accepts up to 1,024 IDs of up to 1,024
UTF-16 characters. The decoder and registry reader share a 2,110,467-character limit
including escaping.
A sorted unique vector keeps empty settings allocation-free and moves nonthrowing;
model mutation helpers maintain canonical ordering for equality and binary lookup.
Disconnected exclusions remain saved, so reconnecting a hidden disk does not reveal it.

Settings uses native controls, a scrollable content host and a readings ListView that fills the
available space. A native checkbox ListView between Network and Edge shows detected physical
drives, up to four rows before scrolling. Refreshes preserve draft exclusions, focus and scroll
identity; new drives are checked. The checklist participates in Apply/Cancel and keyboard order.
Labels and preference checkboxes use the surrounding system window background; checkbox
text backgrounds are transparent and native state/focus drawing is preserved. Labels stack
on narrow windows. Exit Loadbar sits at the left of the footer, with Apply, Cancel,
conditional Retry and Close at the right. When space is constrained, Exit Loadbar gets its
own left-aligned row and the Settings actions wrap, or join the scrolling content. Keyboard
traversal follows visual action order in either mode.
DPI/text scale changes control sizing; ordinary resizing only changes layout and table columns.

Apply is enabled for a changed draft and validates it before committing; Cancel restores
committed values. Placement
failure retains the draft. Tray changes refresh a clean form and preserve edits. Actionable
footer messages cover placement, sampling, tray, rendering, persistence and monitor fallback.
Retry appears only for recoverable infrastructure failures; individual counters retry themselves.
Close, the title-bar close button and Escape discard unapplied edits and hide Settings
while monitoring continues. Exit Loadbar retains its full label in compact layouts and
shuts down the application.

## Rendering and resources

The renderer consumes completed snapshots, never providers. Sample changes, resize, expose,
hover and status deadlines invalidate content; there is no continuous rendering loop. Cached
fonts, layouts, icon geometry and bounded glow bitmaps are reused. Resource groups commit
atomically. A render failure discards target-bound resources and schedules one-shot retries
after 250 ms, 1 second and 2 seconds. While waiting or after exhaustion, telemetry does not
rebuild the target. An explicit Retry or a display or visibility change re-arms recovery.
Hiding, minimizing, locking or suspending cancels scheduled render work. [Design](design.md).

Native tooltips and the Settings readings list expose readings, identities and raw status.
Tooltips preserve literal device names, and byte quantities use compact MB/GB.
Inline and Settings formatting remain independent.
Painted cores are not separate UI Automation elements. List structure is reused across samples.

Defaults, `resources/loadbar.ico`, manifest, version metadata and the MIT notice are
embedded. `resources/icon.svg` is editable artwork; it is not loaded at runtime. CMake tracks
file-backed resource and manifest dependencies explicitly.

## Linux build (in progress)

Linux with GNOME is the second platform. The Linux code is in new files next to the Windows
code; it changes no existing C++ file. The names of the Linux libraries are in the namespace
`loadbar::linux_os`. Both platforms share `src/model`: snapshots, rates, statuses, settings, peaks
and continuity.

The Linux `SamplingWorker` has the same delivery generations, one-slot mailbox, catalogs and worker
IDs as the Windows worker. After each completed scan, it updates the shared catalog before it checks
the generation. Thus a delivery always has the catalog of its snapshot, also when a settings change
discards the sample of that scan. It notifies through an `eventfd` that a GLib main loop can watch.
The consumer reads the descriptor (`acknowledge`) before `Latest::take`, so a later delivery makes
it readable again. A worker that fails sets `failed()` and, when no stop was requested, makes the
descriptor readable.

A change of settings has one path on Linux: `SamplingWorker::configure(settings, paused)`
restarts the measurement. The collector removes each rate baseline and each temperature reading,
and a device scan binds the devices again before the next delivery. Thus no value mixes the old
and the new settings. A resume is such a call, so no rate spans the paused time. The Linux
application must call it only when the settings or the pause state change, so a restart is
rare. A partial change cannot keep a baseline or a binding of the old settings.

After a restart, each rate (CPU, disk and network) is warming up for one interval, because it
needs two counter reads. RAM needs no baseline. A restart keeps the process-wide temperature
cadence, so no sensor is read sooner than one temperature interval (at least one second) after
its last read. Thus a temperature can have a value in the first sample, for example after a
long pause, or it can be warming up for several short samples.

The periodic and the early scans are not settings changes. The CPUs and the interface that stay
keep their baselines. The binding of a disk is its identity, name, device number and `diskseq`. A
complete scan in which the binding of any disk changes, also by a disk that appears or goes away,
restarts the rates of all disks for one interval (a limit of the first build), and so does a
failed disk scan; a complete scan that changes no binding keeps them.

A sample confirms each binding before it gives a value. For each family, one function removes a
binding that a sample cannot confirm: `Collector::reject_disk` for a disk,
`Collector::unbind_network` for the interface and `TemperatureSources::reject` for a temperature
source. The function removes the baselines and the last reading, marks the device as not bound
until the next complete scan of its family, and asks for a scan. No other code of a sample changes
these states. `read_interface` returns a failure with a kind: `binding` (the index is not
confirmed) reaches `unbind_network`, and `counter` (a value of the confirmed interface) keeps the
binding and uses the back-off of the provider. `TemperatureSources::copy_to` is the only code that
copies the temperature readings into a snapshot. It is the last step of the temperature pass, after
the disk checks of that pass, so each disk of a rejected source shows the rejection in that sample.

The application stops the old worker before it constructs a replacement on the same mailbox, as
on Windows. The constructor then takes the old delivery out of the mailbox. Thus the pending
state of the old worker cannot stop the notifications of the new descriptor. The application
owns the `Inventory`, the `TemperatureCadence`, the peaks and the continuity, as on Windows.
Only the active worker touches them. The `Inventory` also keeps the WWIDs that two disks
reported, and the fact that the kernel gave a `diskseq` (`DiskHistory`). When a second disk
reports the WWID of a known disk, both disks get their path identities, so the known disk
changes to a path identity one time. From then on these disks keep path identities for the rest
of the process, also when one of the disks goes away. A scan records each of these facts when it
reads the disk, also when the scan fails later; a failed scan keeps the last complete disks and
their bindings. After that fact, a disk without `diskseq` fails the disk scan, also after a
worker Retry.

Linux identifiers (owner decision, 2026-12-20):

| Item | Value |
| --- | --- |
| Executable | `loadbar` |
| Settings file | `${XDG_CONFIG_HOME:-$HOME/.config}/loadbar/settings` (`encode_settings`, `decode_settings`) |
| Single-instance lock | `$XDG_RUNTIME_DIR/loadbar.lock` |
| Bar on the top edge | Below the GNOME top bar |

The Linux renderer (`src/ui/linux`) draws one frame onto a `cairo_t` with Cairo and Pango. It needs
no display: the tests and the render tool draw on Cairo image surfaces. Each frame that `draw`
starts makes the layout again with `make_snapshot_layout` and `snap_layout` (96 DPI times the device
scale); no frame uses the layout of an earlier frame. The presentation values, the geometry and most
colors come from `src/model`. The colors of an inactive logical processor, of the overlay
backgrounds and of the fallback mark are values in the renderer, as in the Windows renderer. The
order of the drawing, the icons, the status marks, the glow masks (at most 32 masks and 16 MiB), the
text sizes and the rotated text of a left or right edge are the same as in the Windows renderer. The
Linux renderer has no high-contrast mode. When the layout does not fit, it shows "Layout needs more
space" without "open Settings".

`Renderer::draw` draws in the user space and inside the clip of the caller. It gives the path, the
operator, the line width, cap, join and miter limit, the dash, the fill rule, the antialias, the
tolerance and (with Cairo 1.18 or newer) the hairline the values of a new context. The frame sets
the source before each use, and Pango sets its own font for each text. At the end the caller gets
its state again, but with no path and no current point, also after a frame that failed. The bar size
times the device scale must be a whole number of device pixels; the render tool takes a size in
whole DIPs and a whole scale. `draw` returns false when the context is null or is in an error state
before or after the frame, when no font is available, when the size is outside the ranges of the
model (a width or a height of 1 to 100000 DIPs, a device scale of 0.5 to 10 and a text scale of 1 to
2.25), when Cairo cannot make a glow mask, the font options or the font of a text (for example after
the font file was removed), and when an exception stops the frame. The caller can draw again later.
After a font that Cairo cannot make, the renderer clears its text cache and the font cache of the
font map, so the next frame makes its fonts again. After false, `layout()` is empty and `hit_test`
gives 0. The fonts of a text are checked each time a frame draws it, also for a text of the cache,
because a change of the Pango context (another scale or transformation) gives a text new fonts.

The renderer loads the font file that the caller gives into a private fontconfig configuration that
has only this font and no cache folder, so fontconfig writes no cache for it. The renderer installs
no font and adds no font or configuration to the system or the user. When Pango makes its first font
map, it also initializes the system configuration of fontconfig (`FcInit`). fontconfig can then
update its cache of the system and user font folders in the cache folder of the user, as in each
program that uses fontconfig. `default_font_file()` gives `fonts/GeistMono.ttf` next to the
executable. Each build of an executable that uses the renderer copies the font and `OFL.txt` into
`fonts/` of the folder of that executable, for each generator, configuration and output folder. A
changed font file is copied again at the next build. When the file does not load as Geist Mono,
the renderer uses the Pango system font map with the family `monospace`, and `font_status()` gives
the reason. When the system has no font for `monospace` either, `font_status().family` is empty, and
`draw` returns false and draws nothing. The renderer makes its font map one time and does not try
again. When an exception stops the constructor, it releases the configuration and the font map.
`Renderer::hit_test` finds the same gauges as `tooltip_target` on Windows, and `Renderer::layout()`
gives the layout of the last frame to `metric_tooltip`.

`settings_path()` gives `$XDG_CONFIG_HOME/loadbar/settings` when `XDG_CONFIG_HOME` is an absolute
path, and `$HOME/.config/loadbar/settings` when it is not; when `HOME` is not an absolute path
either, it gives an error. `load_settings` accepts a regular file of at most
`kMaximumSettingsBytes`, requires UTF-8, and decodes with `decode_settings`. It refuses a larger
file, but it can read up to 65,536 bytes more than the limit before it finds that. A missing file
becomes the first file: the model defaults with the GPU family hidden. `load_settings` writes the
first file into a new temporary file in the same folder after it gives that file mode 0600 with
`fchmod` (the umask has no effect on `fchmod`). Then it calls `fsync` and gives the file the
settings path with `link`, which never replaces a file. When something is at the path at that time
(a file that another program made after the read, or a symbolic link whose target is missing),
`load_settings` reads the path one time again and gives that result. On a file system with no hard
links (for example FAT or exFAT), `link` fails, and `load_settings` gives that error and writes no
settings file. A load error never changes the file. `write_settings` writes a temporary file in the
same way and renames it into place; a symbolic link at the path is replaced. Before a write makes a
folder or a file, it decodes the text again: when an allocation of the stream of
`encode_settings` fails, the stream can give a short text and no exception. A text that does not
decode to the same settings gives an error, and no file changes. An owner removes the temporary
name on each path, also when an exception passes, unless an unlink fails; after `link`, the
temporary name is a second name of the settings file, and the owner removes it. Both make a missing
folder with mode 0700, less the bits of the umask. When the umask removes the write or the search
bit of the owner, the write fails for a user that is not root; the folders that it made stay, and no
file changes. `lock_path()` requires an absolute `XDG_RUNTIME_DIR`. `acquire_instance` opens or
makes the lock file (not through a symbolic link) and takes a non-blocking `flock`. An empty result
means that another holder has the lock. After it takes the lock, it gives the file mode 0600 and the
sticky bit with `fchmod`. The XDG Base Directory Specification lets the system remove a file of
`$XDG_RUNTIME_DIR` that was not used for 6 hours unless it has this bit. When `fchmod` fails, the
lock stays. If a user or a program removes the lock file while Loadbar holds the lock, a second
Loadbar can start.

The renderer, the font map, the settings file and the lock give each resource a scoped owner in
the statement that makes it: a file descriptor, a temporary file name, a fontconfig configuration,
a Pango or Cairo object. The code releases each resource when an exception passes. `draw` returns
false when an allocation fails. An allocation failure inside GLib, which Pango uses, ends the
process.

There is no Linux window or application yet.
