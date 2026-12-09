#pragma once

#include "model/model.hpp"

#include <algorithm>
#include <array>
#include <span>

namespace loadbar {
inline constexpr auto kMonitorStartupGrace = std::chrono::seconds(5);
inline constexpr std::array kDesktopRetryDelays{
    std::chrono::milliseconds(1000), std::chrono::milliseconds(2000),
    std::chrono::milliseconds(4000), std::chrono::milliseconds(8000),
    std::chrono::milliseconds(16000)};

struct DesktopRetry {
    std::optional<Clock::time_point> deadline;
    std::size_t attempts{};

    [[nodiscard]] std::optional<Clock::time_point>
    next(Clock::time_point now, std::optional<Clock::time_point> grace,
         std::span<const std::chrono::milliseconds> delays) noexcept {
        using namespace std::chrono_literals;
        if (grace && now < *grace) {
            return std::min(now + 500ms, *grace);
        }
        if (attempts >= delays.size()) {
            return std::nullopt;
        }
        return now + delays[attempts++];
    }

    [[nodiscard]] bool due(Clock::time_point now) const noexcept {
        return deadline && now >= *deadline;
    }
};
} // namespace loadbar
