# Linux build: the shared model, the Linux telemetry and their tests. The Cairo/Pango renderer
# and the X11 dock window get their own source lists here when they exist.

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

enable_testing()
add_executable(loadbar_model_tests tests/model_main.cpp tests/placement.cpp tests/design.cpp
    tests/readout.cpp tests/optimization_model.cpp)
target_link_libraries(loadbar_model_tests PRIVATE loadbar_model)
add_test(NAME loadbar-model COMMAND loadbar_model_tests)
set_tests_properties(loadbar-model PROPERTIES TIMEOUT 60)

# The tests write their fake /proc and /sys trees under the build folder.
add_executable(loadbar_linux_tests tests/linux/main.cpp tests/linux/fixture.cpp
    tests/linux/proc.cpp tests/linux/discovery.cpp tests/linux/collector.cpp
    tests/linux/temperature.cpp tests/linux/worker.cpp)
target_link_libraries(loadbar_linux_tests PRIVATE loadbar_linux_telemetry)
add_test(NAME loadbar-linux-telemetry
    COMMAND loadbar_linux_tests "${CMAKE_CURRENT_BINARY_DIR}/linux-fixtures")
set_tests_properties(loadbar-linux-telemetry PROPERTIES TIMEOUT 60)

# Read-only probe of the real machine. Not built by default and not installed:
# cmake --build --preset <preset> --target loadbar_linux_probe
add_executable(loadbar_linux_probe EXCLUDE_FROM_ALL tests/linux/probe.cpp)
target_link_libraries(loadbar_linux_probe PRIVATE loadbar_linux_telemetry)
