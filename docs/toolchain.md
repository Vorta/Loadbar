# Toolchain

The v1.4.0 toolchain was selected and tested on 2026-12-09 from the installed tools.

| Component | Tested selection |
| --- | --- |
| IDE | Visual Studio Community 2026, installation version 18.13.12503.80 |
| MSVC tools | 14.52.37025, Hostx64/x64 |
| Compiler reported by `cl /Bv` | 19.52.37032.0 for x64 |
| Windows SDK | 10.0.28000.0; rc/mt product version 10.0.28000.2957 |
| CMake / generator / builder | Visual Studio bundled 4.3.1-msvc1 / Ninja / 1.13.2 |
| Actual C++ flag | `-std:c++23` (equivalent to MSVC's slash spelling) |
| clang-format / clang-tidy | LLVM 23.1.7 |
| Build/test host | Windows 11 Pro 26H2, build 26300.10248 |

The presets use Ninja. The Visual Studio MSBuild generator and other detected SDKs remain
unvalidated. The intended minimum Windows 11 x64 build is 22000. Native tests and a
read-only display lookup ran on 26300.10248. Interactive sign-in and AppBar tests are pending.

## Selection and language mode

`scripts/enter-dev-shell.ps1` uses vswhere to locate the installed toolset, imports
`VsDevCmd.bat -arch=x64 -host_arch=x64 -winsdk=10.0.28000.0 -vcvars_ver=14.52.37025`,
and puts Visual Studio's bundled CMake and Ninja first on PATH. Configure checks these pins.
Run `cmake --fresh --preset <preset>` once when moving an existing build directory from an
older compiler. Ordinary builds use the installed pins.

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
C++ AddressSanitizer runtime and STL annotation libraries are missing from the tested 14.52
installation. The sanitizer configuration remains pending.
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
