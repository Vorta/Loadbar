# Linux build: the shared model, the Linux telemetry, the Cairo/Pango renderer, the settings
# file, the single-instance lock, the GTK 3 application with its X11 dock window, and their tests.

# Every Linux target links loadbar_model, so this compile with the real flags of each
# configuration stops any build that does not make 64-bit x86-64 Linux code.
target_sources(loadbar_model PRIVATE cmake/linux_target_check.cpp)

find_package(Threads REQUIRED)
# Each Linux .cpp file is empty unless __linux__ is defined, because the Windows clang-tidy
# target reads every .cpp file under src/ and tests/.
add_library(loadbar_linux_telemetry STATIC src/platform/linux/system.cpp
    src/telemetry/linux/proc.cpp src/telemetry/linux/discovery.cpp
    src/telemetry/linux/temperature.cpp src/telemetry/linux/collector.cpp
    src/telemetry/linux/worker.cpp)
target_link_libraries(loadbar_linux_telemetry PUBLIC loadbar_model Threads::Threads)

# The settings file and the single-instance lock. They use the file helpers of system.cpp.
add_library(loadbar_linux_desktop STATIC src/platform/linux/settings_file.cpp
    src/platform/linux/instance_lock.cpp)
target_link_libraries(loadbar_linux_desktop PUBLIC loadbar_linux_telemetry)

# The renderer draws with Cairo and Pango. Cairo 1.14 and Pango 1.44 added the newest functions
# that the code calls; it calls cairo_set_hairline of Cairo 1.18 only behind a version check.
# docs/toolchain.md has the versions of the tested build.
find_package(PkgConfig REQUIRED)
pkg_check_modules(LOADBAR_CAIRO REQUIRED IMPORTED_TARGET cairo>=1.14 pangocairo>=1.44
    pangoft2>=1.44 fontconfig)
add_library(loadbar_linux_ui STATIC src/ui/linux/font.cpp src/ui/linux/renderer.cpp)
target_link_libraries(loadbar_linux_ui PUBLIC loadbar_linux_telemetry PkgConfig::LOADBAR_CAIRO)
# default_font_file() gives the application font in fonts/ next to the executable. Call this
# function for each executable that uses the renderer. At build time it copies the font and its
# license into fonts/ of the folder of the executable ($<TARGET_FILE_DIR>), so the copy is next to
# the executable for each generator, each configuration and each output folder. A stamp file for
# each target and configuration depends on the two files: a changed file is copied again at the
# next build of the target, also when the target does not link again. The stamp is in the build
# folder, which exists for each generator: Unix Makefiles makes no folder for the output of a
# custom command. In a parallel build, two targets can copy into the same folder at the same time,
# and two copies to the same name can fail. Each target thus copies each file to a name of its own
# and renames it to the final name: a rename replaces the file in one step.
function(loadbar_copy_font target)
    set(source "${PROJECT_SOURCE_DIR}/resources/fonts")
    set(folder "$<TARGET_FILE_DIR:${target}>/fonts")
    set(stamp "${CMAKE_CURRENT_BINARY_DIR}/font-copy-${target}-$<CONFIG>.stamp")
    set(copies)
    foreach(name GeistMono.ttf OFL.txt)
        list(APPEND copies
            COMMAND "${CMAKE_COMMAND}" -E copy "${source}/${name}"
                "${folder}/${name}.${target}.part"
            COMMAND "${CMAKE_COMMAND}" -E rename "${folder}/${name}.${target}.part"
                "${folder}/${name}")
    endforeach()
    add_custom_command(OUTPUT "${stamp}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${folder}"
        ${copies}
        COMMAND "${CMAKE_COMMAND}" -E touch "${stamp}"
        DEPENDS "${source}/GeistMono.ttf" "${source}/OFL.txt"
        COMMENT "Copy the application font next to ${target}"
        VERBATIM)
    target_sources(${target} PRIVATE "${stamp}")
endfunction()

# The parts of the application that need no display: the geometry of the dock window, the link to
# the sampling worker, the start steps, the settings file after an edge of the menu, the rules
# and the readings of the Settings window, the pointer state, and the start of the connection to
# the system bus (GIO of GLib, which GTK 3 also needs). The tests use them.
pkg_check_modules(LOADBAR_GIO REQUIRED IMPORTED_TARGET gio-2.0)
add_library(loadbar_linux_app STATIC src/app/linux/dock.cpp src/app/linux/worker_link.cpp
    src/app/linux/startup.cpp src/app/linux/edge_choice.cpp src/app/linux/settings_rules.cpp
    src/app/linux/readings.cpp src/app/linux/pointer.cpp src/app/linux/bus_start.cpp)
target_link_libraries(loadbar_linux_app PUBLIC loadbar_linux_ui loadbar_linux_desktop
    PkgConfig::LOADBAR_GIO)

# The application: GTK 3 with its X11 backend only. GTK 3.22 added the newest functions that the
# code calls (the GdkMonitor functions and gtk_menu_popup_at_pointer). The X11 calls set the strut
# of the dock window. docs/toolchain.md has the versions of the tested build.
pkg_check_modules(LOADBAR_GTK REQUIRED IMPORTED_TARGET gtk+-3.0>=3.22 gdk-x11-3.0>=3.22 x11)
add_executable(loadbar src/app/linux/main.cpp src/app/linux/application.cpp
    src/app/linux/settings_window.cpp src/app/linux/x11.cpp)
target_link_libraries(loadbar PRIVATE loadbar_linux_app PkgConfig::LOADBAR_GTK)
loadbar_copy_font(loadbar)

# cmake --install <build folder> --prefix <folder> installs bin/loadbar and the font with its
# license in share/loadbar/fonts. The program finds the font at ../share/loadbar/fonts from the
# folder of the executable, so a BINDIR or a DATADIR with another relation gives the fallback font.
# The check compares the full folders of CMAKE_INSTALL_PREFIX as text. Two relative folders keep
# their relation with each --prefix of cmake --install; an absolute folder does not move.
include(GNUInstallDirs)
get_filename_component(loadbar_font_root "${CMAKE_INSTALL_FULL_BINDIR}/../share" ABSOLUTE)
get_filename_component(loadbar_data_root "${CMAKE_INSTALL_FULL_DATADIR}" ABSOLUTE)
if(NOT loadbar_font_root STREQUAL loadbar_data_root)
    message(WARNING "The installed loadbar looks for its font in "
        "${loadbar_font_root}/loadbar/fonts (share in the parent folder of CMAKE_INSTALL_BINDIR), "
        "but CMAKE_INSTALL_DATADIR puts the font in ${loadbar_data_root}/loadbar/fonts. The "
        "installed loadbar then uses the fallback font.")
endif()
install(TARGETS loadbar RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
install(FILES LICENSE DESTINATION "${CMAKE_INSTALL_DATADIR}/doc/loadbar")
install(FILES resources/fonts/GeistMono.ttf resources/fonts/OFL.txt
    DESTINATION "${CMAKE_INSTALL_DATADIR}/loadbar/fonts")

enable_testing()
# The folder of the files of the test runs. A multi-configuration generator (for example Ninja
# Multi-Config) builds each configuration in the same build folder, so each configuration gets
# its own folder there. The tests of two configurations can then run at the same time.
get_property(loadbar_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if(loadbar_multi_config)
    set(LOADBAR_TEST_FOLDER "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>")
else()
    set(LOADBAR_TEST_FOLDER "${CMAKE_CURRENT_BINARY_DIR}")
endif()
add_executable(loadbar_model_tests tests/model_main.cpp tests/placement.cpp tests/design.cpp
    tests/readout.cpp tests/optimization_model.cpp tests/low_power_layout.cpp)
target_link_libraries(loadbar_model_tests PRIVATE loadbar_model)
add_test(NAME loadbar-model COMMAND loadbar_model_tests)
set_tests_properties(loadbar-model PROPERTIES TIMEOUT 60)

# The tests write their fake /proc and /sys trees under the test folder.
add_executable(loadbar_linux_tests tests/linux/main.cpp tests/linux/fixture.cpp
    tests/linux/proc.cpp tests/linux/discovery.cpp tests/linux/collector.cpp
    tests/linux/temperature.cpp tests/linux/worker.cpp)
target_link_libraries(loadbar_linux_tests PRIVATE loadbar_linux_telemetry)
add_test(NAME loadbar-linux-telemetry
    COMMAND loadbar_linux_tests "${LOADBAR_TEST_FOLDER}/linux-fixtures")
set_tests_properties(loadbar-linux-telemetry PROPERTIES TIMEOUT 60)

# The renderer draws on Cairo image surfaces, so these tests need no display. The tests write
# their files under the test folder. The fallback font tests read the system fonts through
# fontconfig. CTest sets HOME, XDG_CACHE_HOME, XDG_CONFIG_HOME and XDG_DATA_HOME to folders
# under the test folder and removes FONTCONFIG_FILE, FONTCONFIG_PATH and FONTCONFIG_SYSROOT, so
# fontconfig reads the configuration of the system and not the font folders, the settings or the
# font cache of the user. The test program replaces three Cairo functions, to make Cairo fail
# at a known call, and three fontconfig functions, to count the configurations; it finds the
# real functions with dlsym. It also replaces the global operator new and operator delete, to
# make one C++ allocation fail (tests/linux/allocation_failure.hpp).
add_executable(loadbar_linux_desktop_tests tests/linux/desktop_main.cpp tests/linux/fixture.cpp
    tests/linux/allocation_failure.cpp tests/linux/render_cases.cpp tests/linux/renderer.cpp
    tests/linux/settings_file.cpp tests/linux/instance_lock.cpp tests/linux/dock.cpp
    tests/linux/application.cpp tests/linux/settings_rules.cpp tests/linux/pointer.cpp
    tests/linux/bus_start.cpp)
target_link_libraries(loadbar_linux_desktop_tests PRIVATE loadbar_linux_app ${CMAKE_DL_LIBS})
loadbar_copy_font(loadbar_linux_desktop_tests)
add_test(NAME loadbar-linux-desktop
    COMMAND loadbar_linux_desktop_tests "${LOADBAR_TEST_FOLDER}/linux-desktop-fixtures")
set(LOADBAR_TEST_HOME "${LOADBAR_TEST_FOLDER}/linux-desktop-home")
set(LOADBAR_TEST_ENVIRONMENT "HOME=${LOADBAR_TEST_HOME}"
    "XDG_CACHE_HOME=${LOADBAR_TEST_HOME}/.cache" "XDG_CONFIG_HOME=${LOADBAR_TEST_HOME}/.config"
    "XDG_DATA_HOME=${LOADBAR_TEST_HOME}/.local/share")
set_tests_properties(loadbar-linux-desktop PROPERTIES TIMEOUT 60
    ENVIRONMENT "${LOADBAR_TEST_ENVIRONMENT}"
    ENVIRONMENT_MODIFICATION
    "FONTCONFIG_FILE=unset:;FONTCONFIG_PATH=unset:;FONTCONFIG_SYSROOT=unset:")

# Read-only probe of the real machine. Not built by default and not installed:
# cmake --build --preset <preset> --target loadbar_linux_probe
add_executable(loadbar_linux_probe EXCLUDE_FROM_ALL tests/linux/probe.cpp)
target_link_libraries(loadbar_linux_probe PRIVATE loadbar_linux_telemetry)

# PNG files of invented bar states. Not built by default and not installed:
# cmake --build --preset <preset> --target loadbar_linux_render
add_executable(loadbar_linux_render EXCLUDE_FROM_ALL tests/linux/render_tool.cpp
    tests/linux/render_cases.cpp)
target_link_libraries(loadbar_linux_render PRIVATE loadbar_linux_ui loadbar_linux_desktop)
loadbar_copy_font(loadbar_linux_render)
