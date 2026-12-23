#pragma once

#include "platform/linux/system.hpp"

#include <optional>
#include <utility>

// The single-instance lock of the Linux build: one Loadbar process for each $XDG_RUNTIME_DIR.
namespace loadbar::linux_os {
// $XDG_RUNTIME_DIR/loadbar.lock. A null argument is a variable that is not set. A value that is
// not set or is not an absolute path gives an error, and the caller decides what to do.
[[nodiscard]] Result<Path> lock_path(const char *runtime_dir);
// The same path from the environment of the process.
[[nodiscard]] Result<Path> lock_path();
// Holds an exclusive flock on the lock file until the object is destroyed or the process ends.
// A child process of fork() shares the lock until it ends or calls exec (O_CLOEXEC).
class InstanceLock {
  public:
    explicit InstanceLock(FileDescriptor file) noexcept : file_(std::move(file)) {}

  private:
    FileDescriptor file_;
};
// Opens or makes the lock file and takes the lock. Then it gives the file mode 0600 and the
// sticky bit, so that a cleanup of $XDG_RUNTIME_DIR keeps it; a failed fchmod keeps the lock. An
// empty result means that another process (or another InstanceLock of this process) holds the lock.
// An error means that the lock state is not known. Limit: if a user or a program removes the
// lock file while Loadbar holds the lock, a second Loadbar can start.
[[nodiscard]] Result<std::optional<InstanceLock>> acquire_instance(const Path &path);
} // namespace loadbar::linux_os
