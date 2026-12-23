# Architecture

Loadbar shares a C++23 model between its native Windows and [Linux](#linux-build) applications.
The Windows build links static component libraries into one Win32 executable.
The Linux build uses GTK 3 with X11 or XWayland. Each host has its own [toolchain](toolchain.md).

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
| `src/app/linux` | Linux only: GTK bar window, geometry, menu, Settings, start and shutdown |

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
Schema 10 added CPU-square, hover-info and Task Manager click flags. From 1.5.0, all three
default to true when reading schemas 1–9. Schema 10 and newer retain explicit choices,
including rectangles. These choices affect only UI behavior and do not restart collectors.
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

## Linux build

Linux with GNOME is the second platform. The Linux code is in the folders `linux` next to the
Windows code. The names of the Linux libraries are in the namespace `loadbar::linux_os`. The Linux
build changes no source file of the Windows application, platform, telemetry or renderer. Both
platforms share `src/model`: snapshots, rates, statuses, settings, peaks, continuity and layout.
Three changes of the shared model came with the Linux build:

- **Display CPU usage always as squares** is on by default (`settings.hpp`, `settings_form.hpp`).
- Between widgets, `metric_tooltip` gives the menu hint. Windows can append recovery
  information. CPU tile tooltips identify Linux busy time from `/proc/stat` or the Windows
  `% Processor Time` counter.
- A processor can have a low-power mark (`Processor::low_power`). On a hybrid CPU, the layout puts
  the marked processors at the end of the rows of their class
  ([layout](design.md#layout-and-scaling)).

The first two changes apply to both platforms. The Windows telemetry sets no low-power mark, so
the third change has no effect on the Windows bar.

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
space — open Settings", as the Windows renderer does.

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
program that uses fontconfig. `default_font_file()` gives the first regular file of `<folder of the
executable>/fonts/GeistMono.ttf` (the build folder) and `<folder of the
executable>/../share/loadbar/fonts/GeistMono.ttf` (the install layout), or the first of these paths
when neither is a regular file. It reads the folder of the executable from `/proc/self/exe`, which
has no symbolic link. Each build of an executable that uses the renderer copies the font and
`OFL.txt` into `fonts/` of the folder of that executable, for each generator, configuration and
output folder. A changed font file is copied again at the next build. When the file does not load as
Geist Mono, the renderer uses the Pango system font map with the family `monospace`, and
`font_status()` gives the reason. When the system has no font for `monospace` either,
`font_status().family` is empty, and `draw` returns false and draws nothing. The renderer makes its
font map one time and does not try again. When an exception stops the constructor, it releases the
configuration and the font map. `Renderer::hit_test` finds the same gauges as `tooltip_target` on
Windows, and `Renderer::layout()` gives the layout of the last frame to `metric_tooltip`.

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

### Linux application

The Linux application (`src/app/linux`) is the executable `loadbar`. It uses GTK 3 with only the
X11 backend (`gdk_set_allowed_backends("x11")`), so on a Wayland session it uses XWayland. The
start has this order:

1. The single-instance lock. When another process holds it, `loadbar` prints a note and exits with
   code 0. A lock error, also an `XDG_RUNTIME_DIR` that is not an absolute path, gives exit code 1.
2. The X11 display (`gtk_init_check`). With no X11 display, `loadbar` prints a message and exits
   with code 1, before it reads or writes the settings file.
3. The settings file (`start_settings`). When the file cannot be read or decoded, the bar uses the
   first settings, prints a message with the error and never writes the file, also not for an
   edge of the menu or for **Apply**.
4. The renderer and its font (`font_step`). With no font, `loadbar` exits with code 1. With the
   fallback font, it prints the reason one time and continues.
5. The window, the worker and the start of the connection to the system bus (below), then the first
   placement. When the first placement fails, `loadbar` prints the error and exits with code 1.

The process keeps the C locale (`gtk_disable_setlocale`), as in the tests. `main` catches each
exception, prints a message and returns 1. No exception goes back into GTK or GLib: each callback
catches it, prints a message and ends the main loop with exit code 1. Each GLib source, signal
handler, the bus subscription, the window and the worker have a scoped owner in `Application`. The
members end in the reverse order of their declaration: the window, the handlers and the sources,
then the worker (stop and join), then the data that the worker uses, and last the open D-Bus calls
(below).

The bar is one undecorated GTK window with the type hint `DOCK` on the primary monitor, or on the
first monitor when GDK gives no primary monitor. It is on all workspaces, not in the taskbar or the
pager, and it takes no focus. The geometry is a set of pure functions in `src/app/linux/dock.hpp`,
in X11 device pixels (logical pixels times the window scale): `monitor_work_area`, `free_area`,
`DockShell` (the `ShellPort` of the model `AppBar`), `place_readable_bar` of the model,
`strut_partial` and `strut_region`. `DockShell` rounds the thickness up to a multiple of the scale
and cuts it to the free area, so each side of the window is a whole logical pixel. The renderer gets
the logical size, the window scale and the text scale: the font resolution of the GDK screen divided
by 96, limited to 1 to 2.25, as GTK sizes its own text. GDK takes this resolution from XSETTINGS:
`Gdk/UnscaledDPI` (which has no window scale) when it also takes the window scale from XSETTINGS,
else `Xft/DPI`. With no value in XSETTINGS, it takes the X resource `Xft.dpi`, else 96. When
`GDK_DPI_SCALE` is set, GDK multiplies the resolution by it. Thus `GDK_SCALE` and `GDK_DPI_SCALE`
change the text scale as they do for each GTK 3 program. Limit: with `GDK_SCALE` and the XSETTINGS
of GNOME, GDK takes `Xft/DPI`, which includes the window scale, so the text scale counts the window
scale a second time (for example a bar of 160 device pixels in place of 80 at scale 2).

The free area comes from the work area of the window manager in device pixels (`work_areas` in
`x11.cpp`): `_GTK_WORKAREAS_D<n>` of Mutter, else `_NET_WORKAREA` (only for the primary monitor), as
GDK 3.24 reads them. An area of `_GTK_WORKAREAS_D<n>` with no width or no height does not count. When
no other area of it is there, the bar also uses `_NET_WORKAREA`. The bar does not use
`gdk_monitor_get_workarea`, because GDK divides each value by the window scale and rounds it down,
so a part of a panel can be in that work area. The free area is the work area cut to the monitor,
with each side moved inward to a whole logical pixel. A top bar at scale 2 under a panel of 25
device pixels thus starts at pixel 26.

This work area contains the strut of the bar itself. For each strut that it sets, the bar records
its value (the distance from the edge of the root window), the part of the edge that the strut
covers, and the inset of the bar from the side of the monitor, in logical pixels. When this strut
covers a part of the monitor in the current root window, and the side of the work area on the edge
of the strut is less than one logical pixel from the side of the strut, the free area uses the side
of the monitor moved by the inset, for example the height of the GNOME top bar. The bar thus stays
below the top bar, and its strut holds the top bar and the bar, also after a change of the scale or
of the size of the root window.

Mutter publishes a new work area some time after the bar set a strut. When the bar changes its edge
two times in that time, the work area still holds the strut before the last one. So the bar keeps
the earlier struts (`OwnStruts`) until the work areas of the window manager hold a later one, and at
most eight. A placement removes only the newest strut that the work areas hold, because the window
manager counts one strut of the bar at a time.

A strut on another monitor changes nothing: after the primary monitor changes, a panel of the new
monitor keeps its space, also when it is as deep as the old strut. When the window manager reserves
no space for a panel in the work area, the bar uses the side of the monitor. The comments of
`free_area` and `OwnStruts` give the limits of the rule: a panel whose side is less than one logical
pixel from the side of the strut (also of an earlier strut, while the work areas hold no strut of
the bar), a panel with a size in device pixels after a change of the scale, and a window manager
that gives one work area for all monitors.

Limit: GDK also rounds the sides of a monitor down to a logical pixel. The work area of the monitor
itself (`_GTK_WORKAREAS_D<n>` of Mutter) corrects the left and the top side. With a window manager
that has only `_NET_WORKAREA`, a monitor whose left or top side is not a multiple of the scale
starts too early, so the bar and its strut can cover less than one logical pixel of the monitor next
to it. GDK rounds the position and the size separately, and no work area corrects the right and the
bottom side: when one of the two values is not a multiple of the scale, a bar on that side ends less
than two logical pixels before the side of the monitor (at most 2 device pixels at scale 2), and its
strut also holds that space.

A settings file from Windows can have a percentage thickness of an old version. The first good
placement converts it to DIPs in the settings of the run, for the monitor and the edge of the bar
(`migrate_thickness` of the model). The Settings window then shows the DIPs, and the next **Apply**
or edge of the menu writes them to the file. A failed placement converts nothing.

The bar sets `_NET_WM_STRUT_PARTIAL` and `_NET_WM_STRUT` from the edge of the X11 root window to
the inner side of the bar, before the window is mapped. When that space also covers another
monitor (a bar on an edge between two monitors), the bar sets no strut and prints a message, so
windows can cover it. A mirror (a monitor with the same bounds) does not count. The bar places
itself again after a change of the monitors, the screen size, the window scale or the screen
resolution, and after a sample that changes the processors or the number of disk widgets. It moves
and sizes the window and sets the strut only when the window, the strut or the scale changed, and
after the X server did not accept the strut (it can keep one of the two properties). When the
first placement fails, `loadbar` exits (step 5 above). When a later placement fails, the bar
prints the error, hides its window and removes its strut until a placement after the next change
succeeds. An edge of the menu has its own rule (below). GDK gives no signal for a change of the
work area alone (for example a new panel); the bar sees it only at its next placement. The bar
does not react to a fullscreen window or to the lock screen.

The application watches the notification descriptor of the worker with `g_unix_fd_add`. It calls
`acknowledge` before `Latest::take`. `WorkerLink` accepts a delivery only with the current worker ID
and generation (`accept_delivery`). When the worker fails, the bar keeps the last snapshot, marks it
with the status error, prints a message and ends the watch. The menu and the Settings window then
show **Retry monitoring**: it stops the old worker and starts a new one with the next worker ID and
generation. The peaks, the continuity, the temperature cadence and the inventory stay. Until the new
worker delivers, Retry is disabled and the status line says that monitoring is restarting, as on
Windows. A timer (`WorkerLink::next_refresh`) marks old values as stale, also when no delivery
comes. While a tooltip or the readings of the Settings window show, the timer also runs at each
change of the age of a retained value ("Last valid reading; 5 s old"), so the ages go on after a
failure of the worker. In a suspend, no timer runs. The renderer draws when GTK asks for a frame;
when a frame fails, the next delivery draws again.

The bar subscribes to `PrepareForSleep` of logind on the system bus. At the start of a suspend, it
pauses the worker (`configure(settings, true)`); at the resume, it starts the measurement again
(`configure(settings, false)`). Each change counts the generation, so no delivery of the earlier
state is shown. The values show as warming up, or keep the status error after a failure of the
worker. The GPU readings and the RAM temperature have no source in the Linux build, so they stay
unavailable. With no system bus or no logind, the bar prints one message and does not pause. When
logind gives up its name or the system bus closes during a pause, no `PrepareForSleep(false)` can
come, so the pause ends at once, in the same way.

The connection to the system bus is asynchronous (`BusStart`), because a bus can accept the
connection and then not answer. The bar starts and runs before the connection is there, so a suspend
in this short time gives no pause. After 10 s with no connection (`kSystemBusLimit`), the bar
cancels the start of the connection and prints the message for no system bus. It does not try again
in the run.

The right-click menu has the items of the Windows menu that the Linux build has, with the same
texts, keys and order: **Settings / metric details…**, **Retry monitoring** (only from a failure of
the worker until a later worker delivers, and disabled while a new worker starts), a separator, the
edges **Automatic edge**, **Left**, **Top**, **Right** and **Bottom**, a separator and **Exit**. The
edge of the settings has the check mark, also when it is the automatic edge. The Windows menu also
has a status line above the first item, the monitors and **Licenses…**; the Linux build has none of
them. Exit, `SIGINT`, `SIGTERM`, a close request of the window manager and a destroy of the X11
window end the main loop. Then the window, the sources and the worker end, and `loadbar` exits with
code 0. A left click does nothing, so the Task Manager setting has no effect.

An edge of the menu changes the edge of the settings of the run and places the bar again
(`choose_edge`): the old strut goes and the new one comes in the same placement. The worker gets no
`configure`, as in `commit_settings` on Windows, because it measures the same values. When this
placement fails, the rule of Windows holds: the settings get the old edge again, and the bar goes
on the old edge again. A message gives the error and says that the new edge is not applied, and
the file is not written, so the next start uses the edge of the file. The check mark of the menu
then shows the old edge. When the placement on the old edge fails too, the window is hidden and the
strut removed, as after each later placement. After a good placement, `choose_edge` writes the
settings of the run with `write_settings`, also for a selection of the edge of the settings, as
Windows saves them after each selection. It writes nothing when the start could not read or
decode the file or found no path. A failed write prints the error and sets the status line of the
Settings window (`EdgeChoice::unsaved`). In these cases the new edge holds until `loadbar` stops,
and a message says so. The file is still read only at the start: a write replaces a change that
another program made after the start. When the Settings window has a draft with no change, its
fields get the new edge; a changed draft stays, as in `commit_settings` on Windows.

The Settings window (`settings_window.cpp`) is a normal GTK window with the title, the controls, the
texts, the keys (`_` in place of `&`), the order and the rules of the Windows window
(`settings_ui.cpp`): the fields, the drive list, the six check boxes, the readings list "Current
readings" with its two columns, the status line, and **Exit Loadbar**, **Apply**, **Cancel**,
**Retry monitoring** and **Close**. The menu item makes the window at its first use and shows the
same window again; **Close**, Esc and the close button of the frame hide it. The draft is a
`SettingsDraft` of the shared form model. **Apply** and **Cancel** are enabled only for a draft with
a change, and Enter in a text field is **Apply**. The rules that need no display are in
`settings_rules.cpp` and `readings.cpp`, with unit tests: the rows of the GPU and Network fields
(`device_choices`), the drive rows and the limit of hidden disks, the recovery state and the status
line (`status_notice`), the message texts, the readings rows (`update_details` of Windows), and
**Apply** (`commit_settings`). **Apply** places the bar when a placement input changes (the edge,
the thickness, the squares, the readout, a shown GPU or network, the number of disk widgets). When
that placement fails, GTK reports the error, restores the old placement and keeps the draft.
The file is written only after a successful change. A failed write is reported in a
dialog and on the status line. A change of the sampled values
(`collection_changed`) gives the worker a new configuration (`WorkerLink::reconfigure` and
`configure`). The Linux worker then starts its measurement again, so the bar shows warming-up values
for one or two samples; the Windows worker keeps its baselines. When **Apply** selects another
network interface, `WorkerLink::select_network` removes the rates, the session peaks and the
retained values of the old interface from the snapshot at once. Until the next delivery, the
snapshot has the identity and the label of the new interface from the last catalog, and its rates
are warming up. They are unavailable when the catalog has no such interface. The status line
reports placement, sampling, save and network errors. Recovery instructions only refer to
available controls. **Retry monitoring** shows when sampling stops or the bar is hidden. It
starts a new worker, places the bar again, or both. The message windows do not stop the main loop
and are modal only for the Settings window (it has a window group of its own), and each message also
goes to standard error.

Controls with no function in the Linux build stay in the window, disabled, with the reason as their
tooltip: the **Monitor** field (the bar uses the primary monitor; the draft keeps the monitor of the
settings), the **GPU** field (no GPU data) and **Open Task Manager on click** (a left click does
nothing). The keyboard focus goes to the **Network** field, the first field that is enabled. GTK
makes the layout, so the layout model of Windows (`settings_layout`) is not used: a long row of a
field or a long drive name ends in an ellipsis (a drive has its full name as its tooltip), and the
check boxes and the status line go on more lines. Limit: GTK makes the window at least as wide as
its buttons, so on a narrow monitor with a large text (less than about 530 logical pixels at a text
scale of 1.65) a part of the buttons is outside the work area. After **Apply**, the layout of the
last frame does not fit the new settings, so a query of the tooltip waits for the next good frame.
That frame gives a shown tooltip its text again, or hides it when the tooltips are off.

Only the events of the drawing area tell if the pointer is in the bar (`PointerState`). A motion or
a button event starts the hover and gives the position of the pointer. A leave event ends the hover
and clears the position, and GTK hides a shown tooltip at once. An enter event alone starts no
hover: on GNOME with Wayland the bar is an XWayland window, and the X server can send an enter event
while the pointer is on a Wayland window, with an old pointer position in the bar (a record of such
a desktop shows it). A new origin or scale of the window also clears the position; a new size with
the same origin and scale keeps it. The Windows bar also starts the hover with a mouse move. The
hover readings follow the same state, `show_hover_info` and `always_show_readout`. No timer hides
the tooltip of a pointer that rests in the bar: the activity guard (below) hides it only after an
input of the user.

When `show_tooltips` is on, the tooltip comes from `metric_tooltip` at the position of the last
motion or button event, with the layout of the last good frame, while a draw now makes the same
frame: the same snapshot, size of the area, scales and edge. GTK calls the query at each enter,
motion and leave event with the position of the event, and when its hover delay ends with the
pointer position that it reads from the X server. The query uses neither position. The text is
in a label of the application that the query puts into the tooltip window of GTK
(`gtk_tooltip_set_custom`); GTK removes it when it hides that window, so the application can see if
the tooltip shows. A new good frame sets the text of a shown tooltip in the label, with no query of
GTK. A query when the last good frame is not the current frame gives no tooltip, so GTK hides a
shown tooltip after a failed frame or before the first frame of a new placement. After such a query,
the next good frame asks GTK again (`gtk_widget_trigger_tooltip_query`), so the tooltip comes back
with no move of the pointer. A shown tooltip with no position or no text also goes through such a
query, which refuses it, so GTK hides it. The menu makes a leave event; after it closes, the hover
starts again at the next motion of the pointer.

On GNOME with Wayland, XWayland can send no leave event when the pointer goes from the bar to a
Wayland window. The X server then also keeps the pointer in the bar. For this case, the Linux bar
has an activity guard. While a tooltip shows, the bar asks Mutter for the idle time of the user each
100 ms (`GetIdletime` of `org.gnome.Mutter.IdleMonitor`). The bar gets each input in the bar as a
motion, button or scroll event, a short time after Mutter gets the input. If no such event comes in
100 ms after an input (`kGuardMargin`), the guard hides the tooltip. An enter event does not count,
because the X server can send one while the pointer is on a Wayland window: after an input outside
the bar, such an event does not keep the tooltip.

The guard has these effects:

- The tooltip goes about 100 to 300 ms after the first input outside the bar.
- An input from another device also hides the tooltip, for example a key press while the pointer
  rests in the bar. The next motion in the bar shows the tooltip again.
- A pointer that rests in the bar with no input keeps its tooltip with no time limit, and the text
  of the tooltip changes with each good frame.
- The idle time of Mutter has whole milliseconds. Thus an input less than about 2 ms after the last
  pointer event counts as an input in the bar. If the pointer stops after such an input, the tooltip
  stays until the next input.

The guard starts only when `WAYLAND_DISPLAY` is set and the session bus has an address: the entries
of `DBUS_SESSION_BUS_ADDRESS` that are not `autolaunch:`, else the socket `$XDG_RUNTIME_DIR/bus`. It
makes its own connection to that address and does not use `g_bus_get`, because GLib starts a new bus
(`dbus-launch`) for `autolaunch:` and when it finds no address. Thus the guard starts no bus. (The
libraries of GTK, for example GVfs and the accessibility bridge, can make their own connections to
the session bus. The guard does not change them.) At the start, one question tells if Mutter
answers. While no tooltip shows, the bar sends no question. All calls are asynchronous, and only one
call is open at a time. If the bus or Mutter is not there, or a call fails, the bar has no guard for
the rest of the run and writes one line to standard error. Then only a leave event hides the
tooltip, as on an X11 session.

At the end of the program, the bar cancels an open call of the guard and an open start of the
connection to the system bus. The callback of a call frees its data, and GLib runs the callback only
in the main context. Thus, after the window and the worker ended, the bar runs the main context
until each callback ran (`OpenCalls`), at most 500 ms (`kEndLimit`) for all calls together. The
limit is necessary because GDBus does not cancel the first message of a connection (`Hello`): a bus
that does not answer it can keep the call open for a longer time. The data of that call then stays
until the process ends.

To hide the tooltip, the guard ends the hover as a leave event does, and asks GTK for a query
(`gtk_widget_trigger_tooltip_query`). The query refuses a tooltip with no position, so GTK hides
it. When the X server has the pointer in a window of another program, GTK asks no query. Then the
bar hides the tooltip window of GTK itself (the toplevel window of the label). The next tooltip
comes only after a motion or a button event in the bar, at the position of that event.

`cmake --install` copies `bin/loadbar`, `share/loadbar/fonts/GeistMono.ttf` and
`share/loadbar/fonts/OFL.txt` (`GNUInstallDirs`).
