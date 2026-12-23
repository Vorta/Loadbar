// Linux only. The guard leaves an empty translation unit for the Windows clang-tidy target,
// which reads every .cpp file under src/ and tests/ with Windows flags.
#if defined(__linux__)
#include "fixture.hpp"

#include <cstdio>
#include <exception>
#include <filesystem>
#include <iostream>

void run_linux_proc_tests();
void run_linux_discovery_tests();
void run_linux_collector_tests();
void run_linux_temperature_tests();
void run_linux_worker_tests();

// The only argument is the fixture folder. Its name must be "linux-fixtures", because the runner
// removes and creates it again.
int main(int argc, char **argv) {
    try {
        const auto base = argc == 2 ? std::filesystem::absolute(argv[1]) : std::filesystem::path{};
        if (base.filename() != "linux-fixtures") {
            std::fputs("Usage: loadbar_linux_tests <folder>/linux-fixtures\n", stderr);
            return 2;
        }
        std::filesystem::remove_all(base);
        std::filesystem::create_directories(base);
        loadbar::linux_test::set_fixture_base(base);
        run_linux_proc_tests();
        run_linux_discovery_tests();
        run_linux_collector_tests();
        run_linux_temperature_tests();
        run_linux_worker_tests();
        std::filesystem::remove_all(base);
        std::cout << "Linux telemetry tests passed\n";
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
