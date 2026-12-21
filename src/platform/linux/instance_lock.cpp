// Linux only. The guard leaves an empty translation unit for the Windows clang-tidy target,
// which reads every .cpp file under src/ and tests/ with Windows flags.
#if defined(__linux__)
#include "platform/linux/instance_lock.hpp"

#include <cerrno>
#include <cstdlib>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>

namespace loadbar::linux_os {
Result<Path> lock_path(const char *runtime_dir) {
    if (!runtime_dir || runtime_dir[0] != '/') {
        return std::unexpected(
            Error{L"Find the lock folder: XDG_RUNTIME_DIR is not an absolute path", 0});
    }
    return Path(runtime_dir) / "loadbar.lock";
}
Result<Path> lock_path() {
    return lock_path(std::getenv("XDG_RUNTIME_DIR"));
}
Result<std::optional<InstanceLock>> acquire_instance(const Path &path) {
    // O_NOFOLLOW refuses a symbolic link in place of the lock file. The constructor of
    // FileDescriptor does not change errno.
    FileDescriptor file(
        ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW | O_NOCTTY, 0600));
    const int open_error = errno;
    if (!file) {
        return std::unexpected(Error{L"Open " + wide(path.native()), open_error});
    }
    // A flock belongs to the open file description. A second open of the same file, also in
    // this process, cannot take the lock while the first holds it.
    while (::flock(file.get(), LOCK_EX | LOCK_NB) != 0) {
        const int lock_error = errno;
        if (lock_error == EWOULDBLOCK) {
            return std::optional<InstanceLock>{};
        }
        if (lock_error != EINTR) {
            return std::unexpected(Error{L"Lock " + wide(path.native()), lock_error});
        }
    }
    // The XDG Base Directory Specification lets the system remove a file of $XDG_RUNTIME_DIR
    // that was not used for 6 hours, unless the file has the sticky bit. If fchmod fails, the
    // lock stays: the lock is held, and the bit only protects the file against that cleanup.
    ::fchmod(file.get(), 0600 | S_ISVTX);
    return std::optional<InstanceLock>{InstanceLock(std::move(file))};
}
} // namespace loadbar::linux_os
#endif
