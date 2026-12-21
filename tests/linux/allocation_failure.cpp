// Linux only. The guard leaves an empty translation unit for the Windows clang-tidy target,
// which reads every .cpp file under src/ and tests/ with Windows flags.
#if defined(__linux__)
#include "allocation_failure.hpp"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <iterator>
#include <new>

namespace {
// The count of this thread. Other threads (for example the fontconfig thread of Pango) are not
// counted.
thread_local bool counting = false;
thread_local long calls = 0;
thread_local long failing = 0;
// Counts the call. True when this call fails.
bool fails() noexcept {
    if (!counting) {
        return false;
    }
    ++calls;
    return calls == failing;
}
void *allocate(std::size_t size) noexcept {
    return std::malloc(std::max<std::size_t>(size, 1));
}
void *allocate(std::size_t size, std::align_val_t alignment) noexcept {
    void *memory = nullptr;
    const auto bytes = std::max(static_cast<std::size_t>(alignment), sizeof(void *));
    return ::posix_memalign(&memory, bytes, std::max<std::size_t>(size, 1)) == 0 ? memory : nullptr;
}
void *checked(void *memory) {
    if (!memory) {
        throw std::bad_alloc();
    }
    return memory;
}
} // namespace

namespace loadbar::linux_test {
void arm_allocation_failure(long failing_call) noexcept {
    calls = 0;
    failing = failing_call;
    counting = true;
}
long disarm_allocation_failure() noexcept {
    counting = false;
    failing = 0;
    return calls;
}
std::size_t open_descriptors() {
    // The iterator holds one descriptor of its own while it reads; each count has it.
    const std::filesystem::directory_iterator first("/proc/self/fd");
    return static_cast<std::size_t>(std::distance(first, std::filesystem::directory_iterator()));
}
} // namespace loadbar::linux_test

// The global allocation functions of the test program: malloc and free, and one failure on
// request.
void *operator new(std::size_t size) {
    if (fails()) {
        throw std::bad_alloc();
    }
    return checked(allocate(size));
}
void *operator new[](std::size_t size) {
    if (fails()) {
        throw std::bad_alloc();
    }
    return checked(allocate(size));
}
void *operator new(std::size_t size, const std::nothrow_t &) noexcept {
    return fails() ? nullptr : allocate(size);
}
void *operator new[](std::size_t size, const std::nothrow_t &) noexcept {
    return fails() ? nullptr : allocate(size);
}
void *operator new(std::size_t size, std::align_val_t alignment) {
    if (fails()) {
        throw std::bad_alloc();
    }
    return checked(allocate(size, alignment));
}
void *operator new[](std::size_t size, std::align_val_t alignment) {
    if (fails()) {
        throw std::bad_alloc();
    }
    return checked(allocate(size, alignment));
}
void *operator new(std::size_t size, std::align_val_t alignment, const std::nothrow_t &) noexcept {
    return fails() ? nullptr : allocate(size, alignment);
}
void *operator new[](std::size_t size, std::align_val_t alignment,
                     const std::nothrow_t &) noexcept {
    return fails() ? nullptr : allocate(size, alignment);
}
void operator delete(void *memory) noexcept {
    std::free(memory);
}
void operator delete[](void *memory) noexcept {
    std::free(memory);
}
void operator delete(void *memory, std::size_t) noexcept {
    std::free(memory);
}
void operator delete[](void *memory, std::size_t) noexcept {
    std::free(memory);
}
void operator delete(void *memory, const std::nothrow_t &) noexcept {
    std::free(memory);
}
void operator delete[](void *memory, const std::nothrow_t &) noexcept {
    std::free(memory);
}
void operator delete(void *memory, std::align_val_t) noexcept {
    std::free(memory);
}
void operator delete[](void *memory, std::align_val_t) noexcept {
    std::free(memory);
}
void operator delete(void *memory, std::size_t, std::align_val_t) noexcept {
    std::free(memory);
}
void operator delete[](void *memory, std::size_t, std::align_val_t) noexcept {
    std::free(memory);
}
void operator delete(void *memory, std::align_val_t, const std::nothrow_t &) noexcept {
    std::free(memory);
}
void operator delete[](void *memory, std::align_val_t, const std::nothrow_t &) noexcept {
    std::free(memory);
}
#endif
