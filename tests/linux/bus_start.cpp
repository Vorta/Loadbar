// Linux only. The guard leaves an empty translation unit for the Windows clang-tidy target,
// which reads every .cpp file under src/ and tests/ with Windows flags.
#if defined(__linux__)
#include "fixture.hpp"

#include "app/linux/bus_start.hpp"
#include "app/linux/pointer.hpp"

#include <chrono>
#include <cstddef>
#include <optional>
#include <string>
#include <thread>
#include <utility>

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace {
using namespace loadbar;
using namespace loadbar::linux_os;
using loadbar::linux_test::require;
using namespace std::chrono_literals;

// A bus that does not answer: a socket that listens and accepts no client. The kernel completes the
// connection of a client, and the client then waits for the authentication. The kernel gives the
// socket a free abstract name, so there is no file.
class SilentBus {
  public:
    SilentBus() : socket_(::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0)) {
        sockaddr_un name{};
        name.sun_family = AF_UNIX;
        socklen_t size = sizeof(name.sun_family);
        auto *const address = reinterpret_cast<sockaddr *>(&name);
        require(socket_ >= 0 && ::bind(socket_, address, size) == 0 && ::listen(socket_, 4) == 0,
                "Make the socket of the silent bus");
        size = sizeof(name);
        require(::getsockname(socket_, address, &size) == 0, "Read the name of the silent bus");
        // The name starts after a null byte and has no null byte at its end.
        address_ = "unix:abstract=" +
                   std::string(name.sun_path + 1, size - offsetof(sockaddr_un, sun_path) - 1);
    }
    ~SilentBus() {
        ::close(socket_);
    }
    SilentBus(const SilentBus &) = delete;
    SilentBus &operator=(const SilentBus &) = delete;
    [[nodiscard]] const char *address() const noexcept {
        return address_.c_str();
    }

  private:
    int socket_;
    std::string address_;
};
struct Results {
    int count{};
    bool connected{};
    std::string error;
};
void add_result(GDBusConnection *bus, const char *error, gpointer data) noexcept {
    auto &results = *static_cast<Results *>(data);
    ++results.count;
    results.connected = bus != nullptr;
    results.error = error;
}
void wait_for_result(const Results &results) {
    while (results.count == 0) {
        g_main_context_iteration(nullptr, TRUE);
    }
}

// A wait that only the limit of 20 s of OpenCalls ends makes the test fail.
void silent_bus_tests() {
    const SilentBus bus;
    Results results;
    auto start = Clock::now();
    {
        std::optional<OpenCalls> open(std::in_place, 20s);
        const BusStart connection(*open, bus.address(), 50ms, add_result, &results);
        require(Clock::now() - start < 10s && results.count == 0,
                "A bus that does not answer does not block the start");
        wait_for_result(results);
        const auto time = Clock::now() - start;
        require(time >= 50ms && time < 10s && !results.connected &&
                    results.error == "no answer in the time limit",
                "A bus that does not answer gives an error at the limit");
        // The end of OpenCalls waits for the callback of the connection.
        start = Clock::now();
        open.reset();
        require(Clock::now() - start < 10s, "The limit cancels the connection");
        require(results.count == 1, "The cancelled connection gives no second result");
    }

    results = {};
    start = Clock::now();
    {
        OpenCalls open(20s);
        const BusStart connection(open, bus.address(), 50ms, add_result, &results);
    }
    require(Clock::now() - start < 10s, "The end cancels the connection");
    std::this_thread::sleep_for(60ms);
    require(g_main_context_iteration(nullptr, FALSE) == FALSE && results.count == 0,
            "The end before the limit gives no result and leaves no timer");
}
void missing_bus_tests() {
    std::string address;
    {
        const SilentBus bus;
        address = bus.address();
    }
    Results results;
    OpenCalls open(20s);
    const BusStart connection(open, address.c_str(), 1s, add_result, &results);
    wait_for_result(results);
    require(!results.connected && !results.error.empty() &&
                results.error != "no answer in the time limit",
            "A bus that is not there gives the error of GIO");
    std::this_thread::sleep_for(1s);
    require(g_main_context_iteration(nullptr, FALSE) == FALSE && results.count == 1,
            "The limit gives no second result");
}
} // namespace

void run_linux_bus_start_tests() {
    silent_bus_tests();
    missing_bus_tests();
}
#endif
