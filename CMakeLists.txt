cmake_minimum_required(VERSION 4.2)
cmake_policy(SET CMP0091 NEW)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
# A Windows host builds the Windows program and a Linux host the Linux build; the checks below
# reject other combinations. Only the Windows build needs the MSVC override and resources.
set(loadbar_languages CXX)
if(CMAKE_HOST_WIN32)
    set(CMAKE_USER_MAKE_RULES_OVERRIDE_CXX "${CMAKE_CURRENT_SOURCE_DIR}/cmake/msvc_standard.cmake")
    list(APPEND loadbar_languages RC)
endif()
project(Loadbar VERSION 1.4.0 LANGUAGES ${loadbar_languages})
configure_file(resources/loadbar_version.h.in generated/loadbar_version.h @ONLY)

if(CMAKE_HOST_WIN32)
    if(NOT WIN32 OR NOT MSVC OR NOT CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "x64")
        message(FATAL_ERROR "Loadbar requires Windows and the pinned x64 MSVC developer environment")
    endif()
    if(NOT CMAKE_VERSION STREQUAL "4.3.1-msvc1")
        message(FATAL_ERROR "Use the pinned Visual Studio CMake via scripts/enter-dev-shell.ps1")
    endif()
    if(NOT "$ENV{WindowsSDKVersion}" MATCHES "^10\\.0\\.28000\\.0[\\\\/]?$")
        message(FATAL_ERROR "Select Windows SDK 10.0.28000.0 using scripts/enter-dev-shell.ps1")
    endif()
else()
    # These checks give an early message. The authoritative target check is
    # cmake/linux_target_check.cpp, which compiles with the real flags of each configuration;
    # a configure check cannot see every flag.
    if(NOT CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux" OR NOT CMAKE_HOST_SYSTEM_PROCESSOR STREQUAL "x86_64" OR
       NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR NOT CMAKE_SYSTEM_PROCESSOR STREQUAL "x86_64" OR
       CMAKE_CROSSCOMPILING)
        message(FATAL_ERROR "The Linux build is native: it requires an x86-64 Linux host and target "
            "(host: ${CMAKE_HOST_SYSTEM_NAME} ${CMAKE_HOST_SYSTEM_PROCESSOR}, "
            "target: ${CMAKE_SYSTEM_NAME} ${CMAKE_SYSTEM_PROCESSOR}, cross-compiling: ${CMAKE_CROSSCOMPILING})")
    endif()
    if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "GNU" OR NOT CMAKE_CXX_COMPILER_VERSION MATCHES "^15\\.2\\.")
        message(FATAL_ERROR "The Linux build requires the tested GCC 15.2")
    endif()
    if(NOT CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "x86_64" OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
        message(FATAL_ERROR "The Linux build requires 64-bit x86-64 code "
            "(compiler target: ${CMAKE_CXX_COMPILER_ARCHITECTURE_ID}, pointer: ${CMAKE_SIZEOF_VOID_P} bytes)")
    endif()
    if(LOADBAR_ASAN OR LOADBAR_ANALYZE)
        message(FATAL_ERROR "LOADBAR_ASAN and LOADBAR_ANALYZE are MSVC-only options")
    endif()
endif()
if(CMAKE_GENERATOR MATCHES "^Ninja")
    execute_process(COMMAND "${CMAKE_MAKE_PROGRAM}" --version
        RESULT_VARIABLE ninja_status OUTPUT_VARIABLE ninja_version OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(NOT ninja_status EQUAL 0 OR NOT ninja_version STREQUAL "1.13.2")
        message(FATAL_ERROR "The tested Ninja pin is 1.13.2")
    endif()
endif()
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED YES)
set(CMAKE_CXX_EXTENSIONS NO)
# No target uses modules. Keep the compilation database independent of a prior build.
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
option(LOADBAR_ASAN "Instrument all project objects with MSVC ASan" OFF)
option(LOADBAR_ANALYZE "Run MSVC native analysis during compilation" OFF)

include(CheckCXXSourceCompiles)
check_cxx_source_compiles([=[
#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <expected>
#include <format>
#include <mutex>
#include <ranges>
#include <string>
#include <thread>
#include <utility>

#if defined(_MSVC_LANG)
static_assert(_MSVC_LANG >= 202302L);
#else
static_assert(__cplusplus >= 202302L);
#endif
enum class Choice { selected = 42 };
int main() {
    auto value = std::expected<void, int>{}.and_then([] {
        return std::expected<int, int>{std::to_underlying(Choice::selected)};
    });
    const auto text = std::format("{}", *value);
    std::wstring buffer;
    buffer.resize_and_overwrite(1, [](wchar_t *data, std::size_t) noexcept {
        data[0] = L'A';
        return std::size_t{1};
    });
    const std::array values{42};
    for (auto [index, item] : std::views::enumerate(values)) {
        if (index != 0 || item != *value) {
            return 1;
        }
    }
    std::mutex mutex;
    std::condition_variable_any changed;
    std::jthread worker([&](std::stop_token token) {
        std::unique_lock lock(mutex);
        changed.wait_for(lock, token, std::chrono::milliseconds(1), [] { return false; });
    });
    return text != "42" || !buffer.contains(L'A') || !std::ranges::contains(values, *value);
}
]=] LOADBAR_FINAL_CXX23_FEATURES)
if(NOT LOADBAR_FINAL_CXX23_FEATURES)
    message(FATAL_ERROR "Required compiler/STL features failed")
endif()
function(loadbar_check_asan)
    include(CMakePushCheckState)
    cmake_push_check_state(RESET)
    set(CMAKE_TRY_COMPILE_CONFIGURATION RelWithDebInfo)
    set(CMAKE_TRY_COMPILE_TARGET_TYPE EXECUTABLE)
    set(CMAKE_REQUIRED_FLAGS "/fsanitize=address /Zi")
    set(CMAKE_REQUIRED_LINK_OPTIONS "/INCREMENTAL:NO")
    check_cxx_source_compiles([=[
        #include <string>
        #include <vector>
        int main(int argc, char **) {
            std::vector<std::wstring> values(1, L"Loadbar");
            return values.front().at(static_cast<std::size_t>(argc)) == L'a';
        }
    ]=] LOADBAR_ASAN_RELWITHDEBINFO_CAN_LINK)
    cmake_pop_check_state()
    if(NOT LOADBAR_ASAN_RELWITHDEBINFO_CAN_LINK)
        # A later configure must work after restoring the toolchain component.
        unset(LOADBAR_ASAN_RELWITHDEBINFO_CAN_LINK CACHE)
        message(FATAL_ERROR "ASan needs the matching Visual Studio C++ AddressSanitizer component; see the try-compile diagnostics")
    endif()
endfunction()
if(LOADBAR_ASAN)
    loadbar_check_asan()
endif()

add_library(loadbar_options INTERFACE)
if(WIN32)
    target_compile_definitions(loadbar_options INTERFACE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX
        WINVER=0x0A00 _WIN32_WINNT=0x0A00)
    target_compile_options(loadbar_options INTERFACE
        $<$<COMPILE_LANGUAGE:CXX>:/W4;/WX;/permissive-;/Zc:__cplusplus;/Zc:preprocessor;/utf-8;/EHsc;/GS;/guard:cf;/external:env:INCLUDE;/external:W0>)
    target_link_options(loadbar_options INTERFACE /DYNAMICBASE /NXCOMPAT /HIGHENTROPYVA /guard:cf
        /INCREMENTAL:NO)
    target_compile_options(loadbar_options INTERFACE $<$<AND:$<COMPILE_LANGUAGE:CXX>,$<CONFIG:Release>>:/Zi>)
    target_link_options(loadbar_options INTERFACE $<$<CONFIG:Release>:/DEBUG:FULL;/OPT:REF;/OPT:ICF>)
    if(LOADBAR_ASAN)
        target_compile_options(loadbar_options INTERFACE $<$<COMPILE_LANGUAGE:CXX>:/fsanitize=address;/Zi>)
    endif()
    if(LOADBAR_ANALYZE)
        target_compile_options(loadbar_options INTERFACE $<$<COMPILE_LANGUAGE:CXX>:/analyze;/analyze:external->)
    endif()
else()
    # The GCC counterpart of /W4 /WX /permissive- /utf-8 /GS /guard:cf. GCC warns when an aggregate
    # initializer omits a member that has no default member initializer. Such a member is
    # value-initialized, so the code is correct; MSVC /W4 has no such warning.
    target_compile_options(loadbar_options INTERFACE
        $<$<COMPILE_LANGUAGE:CXX>:-Wall;-Wextra;-Wpedantic;-Werror;-Wno-missing-field-initializers;-finput-charset=UTF-8;-fexec-charset=UTF-8;-fstack-protector-strong;-fcf-protection=full>)
    # Bounds-checked standard containers in Debug, like the MSVC debug runtime.
    target_compile_definitions(loadbar_options INTERFACE $<$<CONFIG:Debug>:_GLIBCXX_ASSERTIONS>)
endif()

add_library(loadbar_model STATIC src/model/model.cpp src/model/settings.cpp src/model/settings_form.cpp src/model/geometry.cpp src/model/placement.cpp src/model/snapshot.cpp src/model/layout.cpp src/model/presentation.cpp src/model/session_peaks.cpp src/model/continuity.cpp)
target_sources(loadbar_model PRIVATE src/model/temperature.cpp)
target_include_directories(loadbar_model PUBLIC src)
target_link_libraries(loadbar_model PUBLIC loadbar_options)
# cmake/linux.cmake has the Linux targets. The rest of this file is the Windows build.
if(NOT WIN32)
    include(cmake/linux.cmake)
    return()
endif()
add_library(loadbar_platform STATIC src/platform/desktop.cpp)
target_link_libraries(loadbar_platform PUBLIC loadbar_model user32 shell32 shcore advapi32
    PRIVATE runtimeobject)
add_library(loadbar_telemetry STATIC src/telemetry/pdh.cpp src/telemetry/discovery.cpp src/telemetry/collector.cpp src/telemetry/network.cpp)
target_sources(loadbar_telemetry PRIVATE src/telemetry/temperature.cpp src/telemetry/asus_temperature.cpp)
target_sources(loadbar_telemetry PRIVATE src/telemetry/vendor_temperature.cpp)
target_include_directories(loadbar_telemetry SYSTEM PRIVATE third_party/nvapi third_party/igcl third_party/adlx)
target_link_libraries(loadbar_telemetry PRIVATE gdi32)
target_link_libraries(loadbar_telemetry PUBLIC loadbar_platform pdh setupapi iphlpapi ws2_32 ole32 dxgi dxcore)
add_library(loadbar_ui STATIC src/ui/renderer.cpp src/ui/text_preferences.cpp)
target_sources(loadbar_ui PRIVATE src/ui/embedded_font.cpp)
target_link_libraries(loadbar_ui PUBLIC loadbar_platform d2d1 dwrite runtimeobject)
add_library(loadbar_app OBJECT src/app/application.cpp src/app/settings_ui.cpp)
target_link_libraries(loadbar_app PUBLIC loadbar_telemetry loadbar_ui wtsapi32 comctl32)
add_executable(loadbar WIN32 src/app/main.cpp resources/loadbar.rc)
target_include_directories(loadbar PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
# RC's file-backed resources are not discovered by Ninja's C++ dependency scanner.
set_property(SOURCE resources/loadbar.rc APPEND PROPERTY OBJECT_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/resources/loadbar.ico"
    "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE"
    "${CMAKE_CURRENT_BINARY_DIR}/generated/loadbar_version.h")
set_target_properties(loadbar PROPERTIES OUTPUT_NAME Loadbar)
target_link_libraries(loadbar PRIVATE loadbar_app)
target_link_options(loadbar PRIVATE /MANIFEST:EMBED
    "/MANIFESTINPUT:${CMAKE_CURRENT_SOURCE_DIR}/resources/loadbar.manifest")

enable_testing()
add_executable(loadbar_tests tests/tests.cpp tests/regression.cpp tests/placement.cpp tests/resources.cpp tests/design.cpp tests/metrics_upgrade.cpp tests/continuity.cpp tests/optimization_model.cpp tests/optimization_app.cpp tests/telemetry_optimization.cpp tests/discovery.cpp)
target_sources(loadbar_tests PRIVATE tests/temperature.cpp)
target_sources(loadbar_tests PRIVATE tests/vendor_temperature.cpp)
target_sources(loadbar_tests PRIVATE tests/readout.cpp)
target_sources(loadbar_tests PRIVATE tests/low_power_layout.cpp)
target_link_libraries(loadbar_tests PRIVATE loadbar_telemetry version)
target_include_directories(loadbar_tests PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_include_directories(loadbar_tests SYSTEM PRIVATE third_party/nvapi third_party/igcl third_party/adlx)
add_dependencies(loadbar_tests loadbar)
add_test(NAME loadbar-unit COMMAND loadbar_tests)
add_test(NAME loadbar-resources COMMAND loadbar_tests --artifact $<TARGET_FILE:loadbar> "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE")
set_tests_properties(loadbar-unit loadbar-resources PROPERTIES TIMEOUT 60)
add_executable(loadbar_render_tests tests/rendering.cpp)
target_link_libraries(loadbar_render_tests PRIVATE loadbar_ui windowscodecs ole32)
add_test(NAME loadbar-rendering COMMAND loadbar_render_tests "${CMAKE_CURRENT_BINARY_DIR}/render-fixtures")
set_tests_properties(loadbar-rendering PROPERTIES TIMEOUT 60)

# Explicit documentation fixture only; never linked into the application or normal tests.
add_executable(loadbar_readme_frames EXCLUDE_FROM_ALL tests/readme_frames.cpp)
target_link_libraries(loadbar_readme_frames PRIVATE loadbar_ui windowscodecs ole32)

add_executable(loadbar_settings_tests tests/settings_window.cpp)
target_sources(loadbar_settings_tests PRIVATE tests/desktop_startup.cpp)
target_link_libraries(loadbar_settings_tests PRIVATE loadbar_app)
target_link_options(loadbar_settings_tests PRIVATE /MANIFEST:EMBED
    "/MANIFESTINPUT:${CMAKE_CURRENT_SOURCE_DIR}/resources/loadbar.manifest")
# /MANIFESTINPUT alone is only a linker option, not a Ninja file dependency.
foreach(target IN ITEMS loadbar loadbar_settings_tests)
    set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/resources/loadbar.manifest")
endforeach()
add_test(NAME loadbar-settings COMMAND loadbar_settings_tests)
add_executable(loadbar_temperature_probe EXCLUDE_FROM_ALL tests/temperature_probe.cpp)
target_link_libraries(loadbar_temperature_probe PRIVATE loadbar_telemetry)
foreach(target IN ITEMS loadbar loadbar_render_tests loadbar_readme_frames loadbar_settings_tests)
    target_sources(${target} PRIVATE resources/fonts.rc)
endforeach()
set_property(SOURCE resources/fonts.rc APPEND PROPERTY OBJECT_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/resources/fonts/GeistMono.ttf"
    "${CMAKE_CURRENT_SOURCE_DIR}/resources/fonts/OFL.txt")
set_property(SOURCE resources/fonts.rc APPEND PROPERTY OBJECT_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/nvapi/NOTICE.txt"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/adlx/LICENSE"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/igcl/LICENSE")
set_tests_properties(loadbar-settings PROPERTIES TIMEOUT 60)

find_program(LOADBAR_POWERSHELL NAMES pwsh REQUIRED)
add_custom_target(format-check COMMAND "${LOADBAR_POWERSHELL}" -NoProfile -File
    "${CMAKE_CURRENT_SOURCE_DIR}/scripts/check-tools.ps1" -Action Format
    -BuildDirectory "${CMAKE_CURRENT_BINARY_DIR}" VERBATIM)
add_custom_target(tidy COMMAND "${LOADBAR_POWERSHELL}" -NoProfile -File
    "${CMAKE_CURRENT_SOURCE_DIR}/scripts/check-tools.ps1" -Action Tidy
    -BuildDirectory "${CMAKE_CURRENT_BINARY_DIR}" VERBATIM)
if(NOT LOADBAR_ANALYZE)
    add_custom_target(analyze
        COMMAND "${CMAKE_COMMAND}" -S "${CMAKE_CURRENT_SOURCE_DIR}"
            -B "${CMAKE_CURRENT_BINARY_DIR}/analyze" -G Ninja
            -DCMAKE_BUILD_TYPE=Debug -DLOADBAR_ANALYZE=ON
        COMMAND "${CMAKE_COMMAND}" --build "${CMAKE_CURRENT_BINARY_DIR}/analyze"
        VERBATIM)
endif()
