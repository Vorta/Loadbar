#pragma once

#include "fixture.hpp"

#include <cstddef>
#include <format>
#include <iostream>
#include <string>
#include <string_view>

// Fails one C++ allocation of a call, for each allocation of the call one time. The test program
// replaces the global operator new and operator delete (allocation_failure.cpp). Allocations of C
// code (malloc in GLib, Pango, Cairo and fontconfig) are not counted and do not fail.
namespace loadbar::linux_test {
// Starts to count the operator new calls of this thread: call `failing` (1 for the first) fails
// one time. A throwing form throws std::bad_alloc, and a nothrow form gives null. 0 makes no call
// fail.
void arm_allocation_failure(long failing) noexcept;
// Stops the count and gives the number of operator new calls since arm_allocation_failure().
long disarm_allocation_failure() noexcept;
// The number of open file descriptors of the process (/proc/self/fd).
[[nodiscard]] std::size_t open_descriptors();

// How a call ended.
enum class Ending { success, error, exception };
// Calls `call` one time for each C++ allocation that it makes: in run n, allocation n fails.
// `call` gives true when it ends as a call with no failure ends (the success), and false for
// another error value (for Renderer::draw: false). An exception is the third ending. After each
// run, `check(failed, ending)` checks the state and the result; `failed` is false for the last
// run, which made fewer than n allocations and so had no failure. That run must succeed. Each run
// must leave the open file descriptors as they were. Writes one line with the count of the
// failure points and their endings, and gives that count.
template <class Call, class Check> long sweep(std::string_view name, Call &&call, Check &&check) {
    long errors{}, exceptions{};
    std::string good;
    for (long n = 1;; ++n) {
        const auto descriptors = open_descriptors();
        Ending ending = Ending::exception;
        arm_allocation_failure(n);
        try {
            ending = call() ? Ending::success : Ending::error;
        } catch (...) {
            ending = Ending::exception;
        }
        const bool failed = disarm_allocation_failure() >= n;
        require(open_descriptors() == descriptors,
                "A failed allocation leaves the open file descriptors as they were");
        check(failed, ending);
        if (!failed) {
            require(ending == Ending::success, "A call with no failed allocation succeeds");
            // The points that gave the good result are numbered from 1 in the order of the call.
            std::cout << std::format("{}: {} failure points: {} exceptions, {} error values, {} "
                                     "with the good result{}\n",
                                     name, n - 1, exceptions, errors, n - 1 - exceptions - errors,
                                     good.empty() ? "" : " (points" + good + ")");
            return n - 1;
        }
        if (ending == Ending::exception) {
            ++exceptions;
        } else if (ending == Ending::error) {
            ++errors;
        } else {
            good += std::format(" {}", n);
        }
    }
}
} // namespace loadbar::linux_test
