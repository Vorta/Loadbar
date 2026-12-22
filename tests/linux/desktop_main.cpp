// Linux only. The guard leaves an empty translation unit for the Windows clang-tidy target,
// which reads every .cpp file under src/ and tests/ with Windows flags.
#if defined(__linux__)
#include "fixture.hpp"

#include <cstdio>
#include <exception>
#include <filesystem>
#include <iostream>

void run_linux_settings_file_tests();
void run_linux_instance_lock_tests();
void run_linux_renderer_tests();
void run_linux_dock_tests();
void run_linux_application_tests();
void run_linux_settings_rules_tests();
void run_linux_pointer_tests();
void run_linux_bus_start_tests();

// The only argument is the fixture folder. Its name must be "linux-desktop-fixtures", because
// the runner removes and creates it again.
int main(int argc, char **argv) {
    try {
        const auto base = argc == 2 ? std::filesystem::absolute(argv[1]) : std::filesystem::path{};
        if (base.filename() != "linux-desktop-fixtures") {
            std::fputs("Usage: loadbar_linux_desktop_tests <folder>/linux-desktop-fixtures\n",
                       stderr);
            return 2;
        }
        std::filesystem::remove_all(base);
        std::filesystem::create_directories(base);
        loadbar::linux_test::set_fixture_base(base);
        run_linux_settings_file_tests();
        run_linux_instance_lock_tests();
        run_linux_renderer_tests();
        run_linux_dock_tests();
        run_linux_application_tests();
        run_linux_settings_rules_tests();
        run_linux_pointer_tests();
        run_linux_bus_start_tests();
        std::filesystem::remove_all(base);
        std::cout << "Linux desktop tests passed\n";
        return 0;
    } catch (const std::exception &error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    } catch (...) {
        std::fputs("Unknown test failure\n", stderr);
        return 1;
    }
}
#endif
