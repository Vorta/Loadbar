// Linux only. The guard leaves an empty translation unit for the Windows clang-tidy target,
// which reads every .cpp file under src/ and tests/ with Windows flags.
#if defined(__linux__)
#include "app/linux/edge_choice.hpp"

#include "platform/linux/settings_file.hpp"

#include <utility>

namespace loadbar::linux_os {
namespace {
// Writes the settings of the run after a good selection into the choice.
void save_edge(EdgeChoice &choice, const Settings &settings, const std::optional<Path> &file) {
    if (!file) {
        choice.unsaved = true;
        if (choice.placement != EdgePlacement::same) {
            choice.message = "The settings file is not written, because the start could not use "
                             "it. The new edge holds until Loadbar stops.";
        }
    } else if (const auto written = write_settings(*file, settings); !written) {
        choice.unsaved = true;
        choice.message = "Cannot write the settings file: " + utf8(error_text(written.error())) +
                         ". The edge holds until Loadbar stops.";
    }
}
} // namespace

EdgeChoice choose_edge(Settings &settings, Edge edge, const std::optional<Path> &file,
                       const PlaceBar &place) {
    if (edge == settings.edge) {
        EdgeChoice choice{EdgePlacement::same, {}, {}, false};
        save_edge(choice, settings, file);
        return choice;
    }
    const Edge previous = settings.edge;
    settings.edge = edge;
    // The old strut goes and the new one comes in the same placement.
    auto error = place();
    if (error.empty()) {
        EdgeChoice choice{EdgePlacement::placed, {}, {}, false};
        save_edge(choice, settings, file);
        return choice;
    }
    // The old edge comes back, and the file keeps its settings, so the next start uses that edge.
    settings.edge = previous;
    auto message = std::move(error) + ". The new edge is not applied: Loadbar keeps the old edge "
                                      "and does not write the settings file.";
    auto again = place();
    const auto placement = again.empty() ? EdgePlacement::restored : EdgePlacement::hidden;
    return {placement, std::move(message), std::move(again), false};
}
} // namespace loadbar::linux_os
#endif
