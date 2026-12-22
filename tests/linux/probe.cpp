// Linux only. The guard leaves an empty translation unit for the Windows clang-tidy target,
// which reads every .cpp file under src/ and tests/ with Windows flags.
#if defined(__linux__)
#include "telemetry/linux/collector.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <exception>
#include <format>
#include <iostream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

// Read-only diagnostic of the real machine: it reads /proc and /sys, prints text and writes
// nothing. It needs no root. Usage: loadbar_linux_probe --read-only [samples]
namespace {
namespace os = loadbar::linux_os;
using loadbar::Gauge;
using loadbar::Metric;
using loadbar::Status;
using std::chrono::system_clock;

std::string text(std::wstring_view value) {
    return os::utf8(value);
}
std::string unit_text(loadbar::Unit unit) {
    switch (unit) {
    case loadbar::Unit::percent:
        return "%";
    case loadbar::Unit::bytes:
        return " B";
    case loadbar::Unit::bytes_per_second:
        return " B/s";
    case loadbar::Unit::celsius:
        return " °C";
    }
    return {};
}
// The exact value for a valid metric, else its status and reason.
std::string describe(const Metric &metric) {
    if (metric.status == Status::valid) {
        return std::format("{:.2f}{}", metric.value, unit_text(metric.unit));
    }
    const auto status = text(loadbar::status_text(metric.status));
    return metric.detail.empty() ? status : status + " (" + text(metric.detail) + ")";
}
std::string describe(const loadbar::TemperatureReading &reading) {
    auto result = describe(reading.metric);
    if (reading.metric.status == Status::valid && !reading.sensor.empty()) {
        result += " [" + text(reading.sensor) + "]";
    }
    return result;
}
const Metric &gauge(const loadbar::Snapshot &snapshot, Gauge kind) {
    return snapshot.gauges[static_cast<std::size_t>(kind)];
}
void print_catalog(const loadbar::Catalog &catalog) {
    std::cout << "Logical processors: " << catalog.processors.size() << '\n';
    for (const auto &processor : catalog.processors) {
        const auto number = processor.id.group * 64 + processor.id.number;
        std::string kind = "no class";
        if (processor.efficiency_class) {
            kind = std::format("class {}", *processor.efficiency_class);
        }
        if (processor.low_power) {
            kind += ", low-power";
        }
        std::cout << std::format("  cpu{} core {} {}\n", number, processor.core, kind);
    }
    for (const auto &disk : catalog.disks) {
        std::cout << "Disk: " << text(disk.label) << " id " << text(disk.id) << '\n';
    }
    for (const auto &network : catalog.networks) {
        const auto *mark = network.preferred ? " (default route)" : "";
        std::cout << "Interface: " << text(network.label) << mark << '\n';
    }
    if (!catalog.detail.empty()) {
        std::cout << "Detail: " << text(catalog.detail) << '\n';
    }
}
void print_sample(const loadbar::Snapshot &snapshot) {
    // In CPU number order, as other tools print them; the snapshot has the core order.
    std::vector<std::pair<unsigned, std::string>> cpus;
    double sum = 0;
    std::size_t valid_count = 0;
    for (const auto &processor : snapshot.processors) {
        const auto number = processor.id.group * 64 + processor.id.number;
        const auto &metric = processor.utilization;
        const bool valid = metric.status == Status::valid;
        if (valid) {
            sum += metric.value;
            ++valid_count;
        }
        cpus.emplace_back(number, valid ? std::format("{:.1f}", metric.value) : "-");
    }
    std::ranges::sort(cpus);
    std::cout << "CPU %:";
    for (const auto &[number, value] : cpus) {
        std::cout << ' ' << number << '=' << value;
    }
    // The mean of the valid values only; a CPU in warm-up or offline has no value.
    std::string mean = "not available";
    if (valid_count != 0) {
        mean = std::format("{:.2f}", sum / static_cast<double>(valid_count));
    }
    std::cout << "; mean " << mean << '\n';
    if (!snapshot.processors.empty() &&
        snapshot.processors.front().utilization.status != Status::valid) {
        std::cout << "  first CPU: " << describe(snapshot.processors.front().utilization) << '\n';
    }
    const auto ram = describe(gauge(snapshot, Gauge::ram));
    const auto used = describe(snapshot.ram_used_bytes);
    std::cout << std::format("RAM: {}, used {} of {} B\n", ram, used, snapshot.ram_total_bytes);
    for (const auto &disk : snapshot.disks) {
        const auto read = describe(disk.read), write = describe(disk.write);
        const auto active = describe(disk.active), heat = describe(disk.temperature);
        const auto line = std::format("Disk {}: read {}, write {}, active {}, temperature {}",
                                      text(disk.label), read, write, active, heat);
        std::cout << line << '\n';
    }
    const auto down = describe(gauge(snapshot, Gauge::download));
    const auto up = describe(gauge(snapshot, Gauge::upload));
    const auto network = text(snapshot.network_label);
    std::cout << std::format("Network {}: down {}, up {}\n", network, down, up);
    std::cout << "CPU temperature: " << describe(snapshot.cpu_temperature) << '\n';
    const auto gpu = describe(gauge(snapshot, Gauge::gpu_3d));
    std::cout << "GPU: " << gpu << "; temperature " << describe(snapshot.gpu_temperature) << '\n';
    std::cout << "RAM temperature: " << describe(snapshot.ram_temperature) << '\n';
}
} // namespace

int main(int argc, char **argv) {
    const std::string_view mode = argc >= 2 ? argv[1] : "";
    unsigned samples = 3;
    if (argc == 3) {
        const auto parsed = os::parse_number(argv[2], {2, 60});
        samples = parsed ? static_cast<unsigned>(*parsed) : 0;
    }
    if (mode != "--read-only" || argc > 3 || samples == 0) {
        std::fputs("Usage: loadbar_linux_probe --read-only [samples 2-60]\n", stderr);
        return 2;
    }
    try {
        os::Inventory inventory;
        os::TemperatureCadence cadence;
        os::Collector collector(inventory, cadence);
        const loadbar::Settings settings;
        collector.configure(settings);
        print_catalog(collector.catalog());
        const auto start = loadbar::Clock::now();
        for (unsigned index = 0; index < samples; ++index) {
            std::this_thread::sleep_until(start + std::chrono::seconds(index));
            auto snapshot = collector.sample_counters();
            collector.sample_temperatures(snapshot);
            const auto wall = std::chrono::floor<std::chrono::seconds>(system_clock::now());
            std::cout << std::format("\nSample {} at {:%T} UTC\n", index + 1, wall);
            print_sample(snapshot);
        }
        std::cout << "\nThe first sample primes the rates. Availability only; no accuracy gate.\n";
        return 0;
    } catch (const std::exception &error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
#endif
