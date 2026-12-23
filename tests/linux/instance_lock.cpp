// Linux only. The guard leaves an empty translation unit for the Windows clang-tidy target,
// which reads every .cpp file under src/ and tests/ with Windows flags.
#if defined(__linux__)
#include "allocation_failure.hpp"
#include "fixture.hpp"

#include "platform/linux/instance_lock.hpp"

#include <cerrno>
#include <filesystem>
#include <optional>

#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {
using namespace loadbar::linux_os;
using loadbar::linux_test::require;
using loadbar::linux_test::Tree;

// The result of acquire_instance in a child process: 0 for the lock, 1 for a lock that another
// process holds, 2 for an error. The tests start no thread before this call, so the child can
// call the function after fork().
int child_result(const std::filesystem::path &path) {
    const pid_t child = ::fork();
    require(child >= 0, "Start a child process");
    if (child == 0) {
        const auto lock = acquire_instance(path);
        ::_exit(!lock ? 2 : lock->has_value() ? 0 : 1);
    }
    int status{};
    while (::waitpid(child, &status, 0) < 0) {
        require(errno == EINTR, "Wait for the child process");
    }
    require(WIFEXITED(status), "The child process ends normally");
    return WEXITSTATUS(status);
}
void path_tests() {
    require(lock_path("/run/user/1000").value() == "/run/user/1000/loadbar.lock",
            "XDG_RUNTIME_DIR gives the lock file");
    require(!lock_path(nullptr) && !lock_path("") && !lock_path("run/user/1000"),
            "An unset, empty or relative XDG_RUNTIME_DIR gives an error");
}
void lock_tests() {
    const Tree tree("lock");
    const auto path = tree.root() / "loadbar.lock";
    auto first = acquire_instance(path);
    require(first && first->has_value(), "The first holder gets the lock");
    struct stat status{};
    require(::stat(path.c_str(), &status) == 0 && (status.st_mode & 07777U) == (0600U | S_ISVTX),
            "The lock file has mode 0600 and the sticky bit");
    const auto second = acquire_instance(path);
    require(second && !second->has_value(), "A second holder gets no lock and no error");
    require(child_result(path) == 1, "A second process gets no lock and no error");
    first->reset();
    require(child_result(path) == 0, "A second process gets the released lock");
    // The lock file has the sticky bit already.
    const auto third = acquire_instance(path);
    require(third && third->has_value(), "This process gets the released lock again");
    require(::stat(path.c_str(), &status) == 0 && (status.st_mode & 07777U) == (0600U | S_ISVTX),
            "The lock file keeps mode 0600 and the sticky bit");
    tree.link("link.lock", "loadbar.lock");
    const auto linked = acquire_instance(tree.root() / "link.lock");
    require(!linked && linked.error().code == ELOOP, "A symbolic link is not a lock file");
    const auto missing = acquire_instance(tree.root() / "missing" / "loadbar.lock");
    require(!missing && missing.error().code == ENOENT, "A missing folder gives ENOENT");
}
// Each C++ allocation of an entry point fails one time (allocation_failure.hpp). The call
// gives an exception or an error value, or the result of a call with no failure. A lock that a
// call gives is released in the call, so each run leaves the open file descriptors as they were.
void allocation_tests() {
    using loadbar::linux_test::Ending;
    using loadbar::linux_test::sweep;
    std::optional<Result<Path>> found;
    sweep(
        "lock_path",
        [&] {
            found.emplace(lock_path("/run/user/1000"));
            return found->has_value();
        },
        [&](bool, Ending ending) {
            require(ending != Ending::success || **found == "/run/user/1000/loadbar.lock",
                    "A good lock_path gives the lock file");
            found.reset();
        });
    const Tree tree("lock-allocation");
    const auto path = tree.root() / "loadbar.lock";
    sweep(
        "acquire_instance (free)",
        [&] {
            const auto lock = acquire_instance(path);
            return lock && lock->has_value();
        },
        [&](bool failed, Ending) {
            if (failed) {
                const auto again = acquire_instance(path);
                require(again && again->has_value(),
                        "After a failed acquire_instance, a new call gets the lock");
            }
        });
    const auto holder = acquire_instance(path);
    require(holder && holder->has_value(), "The first holder gets the lock");
    sweep(
        "acquire_instance (held)",
        [&] {
            const auto lock = acquire_instance(path);
            return lock && !lock->has_value();
        },
        [](bool, Ending) {});
}
} // namespace

void run_linux_instance_lock_tests() {
    path_tests();
    lock_tests();
    allocation_tests();
}
#endif
