#pragma once

#include <glm/vec2.hpp>

#include <chrono>
#include <cstddef>
#include <optional>
#include <span>

namespace nodehammer::viewer {

struct TouchMotion {
    glm::vec2 orbit{}, pan{}; ///< Deltas in logical screen pixels.
    float zoom{1.f};          ///< Multiplier for the camera distance.
};

struct TouchTap {
    glm::vec2 position{};
    bool double_tap{};
};

/// One stream of scene touches. Pass all live contacts after each change.
/// Contact order is immaterial: two fingers track their midpoint and separation.
class TouchNavigation {
  public:
    using Clock = std::chrono::steady_clock;

    void begin(std::span<const glm::vec2> active, Clock::time_point now = Clock::now());
    TouchMotion move(std::span<const glm::vec2> active);
    std::optional<TouchTap> end(std::span<const glm::vec2> remaining, glm::vec2 released,
                                Clock::time_point now = Clock::now());
    void cancel() { *this = {}; }

  private:
    void rebase(std::span<const glm::vec2> active);

    std::size_t count_{};
    glm::vec2 anchor_{};
    float separation_{};
    bool dragging_{};
    std::optional<Clock::time_point> tap_start_;
    struct PreviousTap {
        glm::vec2 position;
        Clock::time_point time;
    };
    std::optional<PreviousTap> previous_tap_;
};

} // namespace nodehammer::viewer
