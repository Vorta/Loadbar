# Linux build: the shared model and its platform-free tests. Linux telemetry, the Cairo/Pango
# renderer and the X11 dock window get their own source lists here when they exist.

# Every Linux target links loadbar_model, so this compile with the real flags of each
# configuration stops any build that does not make 64-bit x86-64 Linux code.
target_sources(loadbar_model PRIVATE cmake/linux_target_check.cpp)

enable_testing()
add_executable(loadbar_model_tests tests/model_main.cpp tests/placement.cpp tests/design.cpp
    tests/readout.cpp tests/optimization_model.cpp)
target_link_libraries(loadbar_model_tests PRIVATE loadbar_model)
add_test(NAME loadbar-model COMMAND loadbar_model_tests)
set_tests_properties(loadbar-model PROPERTIES TIMEOUT 60)
