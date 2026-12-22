#pragma once

#include "model/model.hpp"
#include "model/settings.hpp"
#include "model/snapshot.hpp"

#include <string>
#include <vector>

// The rows of the list "Current readings" of the Settings window, without a display.
namespace loadbar::linux_os {
// The two columns of the list: "Metric / logical processor" and "Reading, status and source".
struct Readings {
    std::vector<std::wstring> keys;
    std::vector<std::wstring> values;
};
// The rows of update_details on Windows, in the same order: the CPU, RAM and GPU temperatures
// (GPU only when it shows), each logical processor, each gauge that shows (a hidden GPU or network
// gives one row with "Hidden — sampling paused"), the three values and the temperature of each
// disk (one row for a hidden disk, and the disk discovery when there is no disk), and the detail
// of the device discovery. `catalog` is empty before the first delivery.
[[nodiscard]] Readings readings(const Snapshot &snapshot, const Settings &settings,
                                const Catalog *catalog, Clock::time_point now);
} // namespace loadbar::linux_os
