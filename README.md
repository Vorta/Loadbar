# Loadbar

**A compact desktop system monitor designed for low CPU usage and a small RAM footprint.**

Loadbar shows CPU, RAM, disk activity and network traffic along one edge of your desktop.
Show numbers beside the graphics or on hover. Windows also supports GPU readings and monitor
selection. The first Linux build runs on the primary display using X11 or XWayland.

**[Download v1.5.0](https://github.com/Vorta/Loadbar/releases/tag/v1.5.0)** ·
[Windows 11 x64](#windows-11-x64) · [Ubuntu 26.04 x64](#linux) ·
[Release notes](docs/releases/1.5.0.md)

**Always show readout: off**

![Loadbar with graphics and temperatures at 60 DIPs](docs/media/loadbar-demo.gif)

**Always show readout: on**

![Loadbar with numeric readouts and temperatures at the same scale](docs/media/loadbar-readout-demo.gif)

*Same scale, synthetic readings and temperatures: 60 DIPs, 8 P-cores + 16 E-cores,
with CPU squares enabled and one logical processor per core.*

Built in native C++, Loadbar samples once per second by default and redraws when readings
or window state change. It reuses resources and keeps current readings rather than a growing
history. No browser engine or background service. See the [performance evidence](docs/performance.md)
for measured usage and validation limits.

## What it shows

![Illustrated guide to Loadbar's CPU, memory, GPU, disk and network widgets](docs/media/loadbar-infographic.svg)

| Widget | Readings |
| --- | --- |
| CPU | One colored tile per logical processor, with physical-core relationships in details |
| RAM | Physical memory used, plus used/total capacity in readouts or on hover |
| GPU (Windows) | Separate 3D activity, video decode, and GPU memory |
| Disks | Every discovered physical disk, with active time and separate read/write rates |
| Network | Download and upload on the selected interface, including local-network traffic |

Percentage meters use 0–100%. Each disk/network rate direction scales to its highest valid
reading since launch. Failed samples retain their last valid display; raw status and
observation age remain available in details.

Windows can show CPU temperature on compatible ASUS systems, plus GPU and drive
temperatures from installed drivers. Linux can show CPU and NVMe temperatures from
hardware monitoring sensors. Temperatures appear below their icons after the first valid
reading. See [metric sources](docs/metrics.md) for coverage. RAM temperature remains unavailable.
Uncheck **Show temperatures** in Settings to hide the readouts and stop all temperature
collection; other readings continue normally.

**Always show readout** and **Display CPU usage always as squares** are on by default.
Uncheck them in Settings for hover numbers or wider hybrid CPU tiles. Existing saved choices
are preserved. Popup tooltips and temperatures remain independently controlled.

## Windows 11 x64

Download [Loadbar.exe](https://github.com/Vorta/Loadbar/releases/download/v1.5.0/Loadbar.exe).
The Windows app is a single executable. Exit any running copy before replacing it.

1. Run `Loadbar.exe`. Its notification-area icon may be in the overflow menu.
2. Right-click the tray icon or bar and choose **Settings / metric details…**.
   Choose the monitor, edge, GPU and network interface.
   Hide GPU or Network, or uncheck individual drives, to give the remaining widgets more space.
   New drives are shown automatically. Allow a few samples for counters to warm up.
3. Hover for readings and device details. Left-click the bar to open Task Manager;
   right-click for the menu. Inline hover readings, popup tooltips and the Task Manager shortcut
   can each be disabled separately in Settings.
4. Choose **Exit** in the tray/bar menu or **Exit Loadbar** in Settings to release the
   reserved space. **Close** dismisses Settings and discards unapplied changes while Loadbar
   keeps running.

Adjust thickness from **40–640 DIPs**, alignment, and sampling from **250–5,000 ms**.
Loadbar increases thickness when needed to keep every widget readable. Settings is
keyboard-accessible; use `Win+B` to reach the tray. Preferences are saved per user in
`HKCU\Software\Loadbar`. Samples and session peaks are never saved. Loadbar does not
register itself to start with Windows.

### Build on Windows

Use PowerShell 7 and the [tested Windows toolchain](docs/toolchain.md). From the repository root:

```powershell
. .\scripts\enter-dev-shell.ps1
cmake --preset windows-x64-release
cmake --build --preset windows-x64-release
ctest --preset windows-x64-release --output-on-failure
```

The application is a single executable at `out\build\windows-x64-release\Loadbar.exe`.
Launch it with:

```powershell
Start-Process .\out\build\windows-x64-release\Loadbar.exe
```

See [testing](docs/testing.md) for Debug, ASan and analysis commands, or
[CONTRIBUTING.md](CONTRIBUTING.md) to contribute. Metric sources and limitations are in
[docs/metrics.md](docs/metrics.md).

## Linux

Download [Loadbar for Linux x64](https://github.com/Vorta/Loadbar/releases/download/v1.5.0/Loadbar-1.5.0-linux-x64.tar.gz).
This build targets Ubuntu 26.04 with GNOME, GTK 3 and X11 or XWayland. In the download
directory, extract the archive and keep `bin` and `share` together.

```sh
tar -xzf Loadbar-1.5.0-linux-x64.tar.gz
./Loadbar-1.5.0-linux-x64/bin/loadbar
```

Right-click the bar for **Settings / metric details…**, edge selection or **Exit**.
Settings are stored in `$XDG_CONFIG_HOME/loadbar/settings` or `~/.config/loadbar/settings`.
The Linux bar uses the primary monitor. It has no GPU readings, tray icon, left-click action,
high-contrast mode or autostart. Work-area reservation depends on the window manager and
the chosen edge. Fullscreen and screen lock have no dedicated handling.

### Build on Linux

Build, test and install with the [tested Linux toolchain](docs/toolchain.md#linux)
(Ubuntu 26.04 packages). From the repository root:

```sh
sudo apt install build-essential cmake ninja-build pkgconf libgtk-3-dev libx11-dev \
    libcairo2-dev libpango1.0-dev libfontconfig-dev
cmake --preset linux-x64-release
cmake --build --preset linux-x64-release
ctest --preset linux-x64-release --output-on-failure
cmake --install out/build/linux-x64-release --prefix ~/.local
```

Start `~/.local/bin/loadbar` in the desktop session.
See [Linux desktop behavior and limitations](docs/architecture.md#linux-build).

Copyright © 2026 **Vorta**. Released under the [MIT license](LICENSE).
Bundled [Geist Mono](docs/dependencies.md) is licensed under the SIL Open Font License.
