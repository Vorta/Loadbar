# Toolchain

The pinned Windows tools were checked again for v1.5.0 on 2026-12-23.

| Component | Tested selection |
| --- | --- |
| IDE | Visual Studio Community 2026, installation version 18.13.12514.329 |
| MSVC tools | 14.52.37025, Hostx64/x64 |
| Compiler reported by `cl /Bv` | 19.52.37032.0 for x64 |
| Windows SDK | 10.0.28000.0 with rc/mt product version 10.0.28000.3231 |
| CMake / generator / builder | Visual Studio bundled 4.3.1-msvc1 / Ninja / 1.13.2 |
| Actual C++ flag | `-std:c++23` (equivalent to MSVC's slash spelling) |
| clang-format / clang-tidy | LLVM 23.1.7 |
| Build/test host | Windows 11 26H2, build 26300.10253 |

The presets use Ninja. The Visual Studio MSBuild generator and other detected SDKs remain
unvalidated. The intended minimum Windows 11 x64 build is 22000. Native tests and a
read-only display lookup ran on 26300.10248. Interactive sign-in and AppBar tests are pending.

## Selection and language mode

`scripts/enter-dev-shell.ps1` uses vswhere to locate the installed toolset, imports
`VsDevCmd.bat -arch=x64 -host_arch=x64 -winsdk=10.0.28000.0 -vcvars_ver=14.52.37025`,
and puts Visual Studio's bundled CMake and Ninja first on PATH. Configure checks these pins.
Run `cmake --fresh --preset <preset>` once when moving an existing build directory from an
older compiler. The script runs VsDevCmd with a short process-local PATH to avoid cmd.exe's
line limit, then restores the caller's additional paths after the selected tools. The standalone
LLVM installation under Program Files supplies the pinned formatter and tidy.

The pinned MSVC version accepts final C++23. The compile-and-link probe checks the language
macro and library features used by Loadbar, including monadic `std::expected`, `std::to_underlying`,
`std::format`, `std::views::enumerate`, `std::ranges::contains`, string membership,
`resize_and_overwrite`, and the interruptible `std::jthread` wait.
[MSVC 14.52 release guidance](https://devblogs.microsoft.com/cppblog/msvc-build-tools-version-14-52-now-generally-available/).

The pinned CMake maps standard 23 to `latest`. The version-specific
`cmake/msvc_standard.cmake` override selects the single final flag before probing.
Older tags used named preview mode. Rebuild all objects and static libraries with the
preset's compiler and language mode.
[Microsoft language modes](https://learn.microsoft.com/en-us/cpp/build/reference/std-specify-language-standard-version?view=msvc-170),
[CMake standard property](https://cmake.org/cmake/help/latest/prop_tgt/CXX_STANDARD.html).

## Build and analysis

Static CRT selection precedes target creation: Debug uses /MTd, other presets /MT. Release
uses /O2, separate PDBs, non-incremental linking and the required security mitigations.
LTO remains disabled pending compatibility/performance validation.

ASan uses RelWithDebInfo with `/fsanitize=address` and `/Zi` across project objects. It avoids
Debug `/RTC1`, incremental linking and `/ZI`. The configure probe links an executable in
RelWithDebInfo and retries on a later configure after a failure. The matching Visual Studio
runtime was available for v1.5.0 and all four instrumented suites passed.
[MSVC AddressSanitizer requirements](https://learn.microsoft.com/en-us/cpp/sanitizers/asan-building?view=msvc-170).

PowerShell 7 runs the helpers. LLVM is required for formatting and clang-tidy. Format-check
checks the source list in one invocation without modifying files. The application executable
and Settings tests share the same compiled AppBar and Settings implementation. Tidy derives
a database under the build directory, where it omits
`/Zc:preprocessor` and forwards the same standard as `/clang:-std=c++23`. MSVC analysis
uses `/analyze` with `/WX` and excludes SDK-header analysis.
The targets disable module scanning, so the generated compile database works with tidy
immediately after configure. The standard build presets explicitly set the diagnostic
options. The ASan preset enables instrumentation, and the analysis target uses a separate build.

## Resource dependencies

The icon, LICENSE and configured version header are explicit RC OBJECT_DEPENDS.
The manifest is a LINK_DEPENDS input for both application and Settings-test targets;
a /MANIFESTINPUT option alone does not trigger incremental linking.

The isolated regressions in [testing.md](testing.md#incremental-resource-regressions) verify
manifest-only and license-only rebuilds with Ninja. See CMake's
[LINK_DEPENDS](https://cmake.org/cmake/help/latest/prop_tgt/LINK_DEPENDS.html) and
[OBJECT_DEPENDS](https://cmake.org/cmake/help/latest/prop_sf/OBJECT_DEPENDS.html) for generator
limitations. No MSBuild incremental-resource result is claimed.

## Linux

The Linux build compiles `src/model`, the Linux telemetry library (`src/platform/linux`,
`src/telemetry/linux`), the settings file and the single-instance lock (`src/platform/linux`),
the renderer (`src/ui/linux`), the application `loadbar` (`src/app/linux`), their tests and, on
request, the read-only probe and the render tool. It was selected and tested on 2026-12-20 and
2026-12-21 from the installed distribution
packages. The Linux targets are in `cmake/linux.cmake`. The telemetry links the system thread
library (`Threads::Threads`).

| Component | Tested selection |
| --- | --- |
| Host | Ubuntu 26.04.1 LTS, x86-64, glibc 2.43 |
| Compiler | GCC 15.2.0 (`g++ (Ubuntu 15.2.0-16ubuntu1) 15.2.0`) |
| CMake / generator / builder | 4.2.3 / Ninja / 1.13.2 |
| Actual C++ flag | `-std=c++23` |
| Presets | `linux-x64-debug`, `linux-x64-release` |

The renderer links Cairo, PangoCairo, PangoFT2 and fontconfig as the imported target
`PkgConfig::LOADBAR_CAIRO` (`pkg_check_modules`). The minimum versions in `cmake/linux.cmake`
(Cairo 1.14, Pango 1.44) are the versions that added the newest functions that the code calls;
the code calls `cairo_set_hairline` of Cairo 1.18 only behind a version check. fontconfig has no
minimum version. Only these versions were tested:

| Package | Tested version |
| --- | --- |
| `libcairo2-dev` | 1.18.4-3 (Cairo 1.18.4) |
| `libpango1.0-dev` | 1.57.0-1ubuntu0.1 (Pango, PangoCairo and PangoFT2 1.57.0) |
| `libfontconfig-dev` | 2.17.1-3ubuntu1 (fontconfig 2.17.1) |
| `pkgconf` | 2.5.1-4 |

`libpango1.0-dev` also needs the development files of GLib (2.88.0), HarfBuzz (12.3.2) and
FreeType (2.14.2). The renderer uses `resources/fonts/GeistMono.ttf` (SIL Open Font License 1.1,
`resources/fonts/OFL.txt`). Each build of an executable that uses the renderer copies both files
into `fonts/` of the folder of that executable; it installs no font into the system.

The application `loadbar` links GTK 3 and libX11 as the imported target `PkgConfig::LOADBAR_GTK`
(`gtk+-3.0` and `gdk-x11-3.0` 3.22 or newer, and `x11`). GTK 3.22 added the newest functions that
the code calls (`gdk_monitor_get_workarea`, `gdk_display_get_primary_monitor` and
`gtk_menu_popup_at_pointer`). The part of the application that the tests also use links GIO of GLib
as `PkgConfig::LOADBAR_GIO` (`gio-2.0`), which `libgtk-3-dev` also needs. Only these versions were
tested:

| Package | Tested version |
| --- | --- |
| `libgtk-3-dev` | 3.24.52-0ubuntu1 (GTK and GDK X11 3.24.52) |
| `libx11-dev` | 2:1.8.13-1ubuntu0.1 (libX11 1.8.13) |

`cmake --install` uses `GNUInstallDirs`. It copies `loadbar` to `bin/`, the MIT license to
`share/doc/loadbar/` and the font and `OFL.txt` to `share/loadbar/fonts/`. Tests, the probe
and render tool stay in the build tree. The program looks for the font in `share/loadbar/fonts/` of the parent
folder of its own folder. The default folders `bin` and `share` give this relation, and so do, for
example, `sbin` and `share`. Configure gives a warning when `CMAKE_INSTALL_BINDIR` and
`CMAKE_INSTALL_DATADIR` do not give it; the installed program then uses the fallback font.

The Linux build is native. Configure requires an x86-64 Linux host and target with no
cross-compiling, GCC 15.2, and a compiler that reports 64-bit x86-64 code; it keeps the Ninja
1.13.2 pin. These configure checks only give an early message, because they cannot see every
flag of every configuration. The authoritative check is `cmake/linux_target_check.cpp`:
`loadbar_model` compiles it with its real flags, and it stops the build unless the code is
64-bit x86-64 Linux code (for example with `-m32` in any flags variable). The file includes no
header, and it is outside `src/` and `tests/`, which the Windows clang-tidy target scans.
The Linux presets set the MSVC-only options `LOADBAR_ASAN` and `LOADBAR_ANALYZE` to `OFF`, and
configure stops on Linux when one of them is on. The same C++23 feature probe runs on both
platforms; it checks `__cplusplus` where `_MSVC_LANG` does not exist.

Project code compiles with `-Wall -Wextra -Wpedantic -Werror`, UTF-8 input and execution
character sets, `-fstack-protector-strong` and `-fcf-protection=full`. It adds
`-Wno-missing-field-initializers`, which stops that warning of `-Wextra`. GCC warns when an
aggregate initializer omits a member that has no default member initializer. Such a member is
value-initialized, so the code is correct; MSVC `/W4` has no such warning. Debug adds
`_GLIBCXX_ASSERTIONS`.
Release uses `-O2 -DNDEBUG` in place of CMake's `-O3`, to match `/O2`. Ubuntu's GCC also
enables PIE and `_FORTIFY_SOURCE=3` at `-O2` by default. The build sets no link-time hardening
flag. On 2026-12-21, `readelf` showed that the Release `loadbar` is a PIE with `BIND_NOW` and
`GNU_RELRO` (full RELRO), a stack that is not executable, and the x86 properties IBT and SHSTK:
these are the defaults of Ubuntu's GCC and linker.

`wchar_t` has 32 bits on Linux. The settings limits count `std::wstring` elements, so they
count UTF-16 code units on Windows and code points on Linux. Format-check and clang-tidy are
Windows targets; the Linux host has no pinned LLVM 23.1.7. It has clang-format 22.1.2 from the
distribution, which is not the pinned version.

The Windows format-check target reads every `.cpp` and `.hpp` file under `src/` and `tests/`,
also the Linux files. The clang-tidy target reads only the `.cpp` files there, and it gets a
Windows command also for a file that is not in the Windows build. For this reason, each Linux
`.cpp` file is empty unless `__linux__` is defined: its code and its includes are inside
`#if defined(__linux__)`. The Linux headers have no guard. Only such `.cpp` files include them,
so clang-tidy does not read them. The Linux files must also pass the Windows clang-format check.
On 2026-12-20, clang-format 22.1.2 with the repository `.clang-format` found no difference in
the Linux files and in the existing files under `src/` and `tests/`. For v1.5.0, the Windows
format-check target passed with 23.1.7. Native GCC builds and sanitizers cover Linux code
that is excluded by the Windows preprocessor.
