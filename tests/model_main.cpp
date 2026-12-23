// Runs the platform-free model suites. The Linux build uses it; Windows runs the same suites
// from tests.cpp together with its telemetry and resource tests.
#include <cstdio>
#include <exception>
#include <iostream>

void run_placement_tests();
void run_design_tests();
void readout_tests();
void run_optimization_model_tests();
void run_low_power_layout_tests();

int main() {
    try {
        run_placement_tests();
        run_design_tests();
        readout_tests();
        run_optimization_model_tests();
        run_low_power_layout_tests();
        std::cout << "Model tests passed\n";
        return 0;
    } catch (const std::exception &error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    } catch (...) {
        std::fputs("Unknown test failure\n", stderr);
        return 2;
    }
}
