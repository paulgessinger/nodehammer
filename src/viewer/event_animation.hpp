#pragma once

#include <glm/common.hpp>
#include <glm/geometric.hpp>
#include <glm/mat4x4.hpp>
#include <glm/vec4.hpp>

#include <cmath>
#include <optional>

namespace nodehammer::viewer {

/// Screen-space light for the final composite. Negative progress disables it.
struct CollisionLight {
    glm::vec4 beam{};
    float progress{-1.f};
};

/// Stylized radial sweep about the nominal interaction point, in detector space.
/// The source event and its timing, if provided, remain untouched.
struct CollisionFrame {
    float inverse_radius{};
    float progress{};

    // Project the origin and beam axis. Differentiating xy/w at the origin
    // avoids projecting a beam endpoint behind a perspective camera.
    [[nodiscard]] CollisionLight project(const glm::mat4 &vp, float aspect) const {
        const auto &origin = vp[3];
        if (inverse_radius <= 0.f || origin.w <= 1.e-6f) {
            return {};
        }
        const glm::vec2 center = glm::vec2(origin) / origin.w;
        auto direction = glm::vec2(vp[2]) - center * vp[2].w;
        direction.x *= aspect;
        const float length = glm::length(direction);
        // Almost end-on, tiny framing changes would spin the beams around
        // the screen. Use concentric bunches within 4% of a viewport height.
        const bool end_on = length <= 0.08f * origin.w * inverse_radius;
        return {{center, end_on ? glm::vec2{} : direction / length}, progress};
    }
};

/// Start the clock on the first rendered frame, independent of load latency.
/// A new event replaces the previous animation even if the keys are identical.
class EventAnimation {
  public:
    static constexpr double duration = 2.4;
    bool autoplay{};

    void play(bool enabled) {
        playing_ = enabled;
        start_.reset();
    }
    [[nodiscard]] bool playing() const { return playing_; }

    CollisionFrame frame(double now, const glm::vec3 &min, const glm::vec3 &max) {
        if (!playing_) {
            return {};
        }
        if (!start_) {
            start_ = now;
        }
        const double elapsed = now - *start_;
        const float radius = glm::length(glm::max(glm::abs(min), glm::abs(max)));
        if (elapsed >= duration || !std::isfinite(radius) || radius < 1.e-6f) {
            play(false);
            return {};
        }
        return {1.f / radius, static_cast<float>(elapsed / duration)};
    }

  private:
    bool playing_{};
    std::optional<double> start_;
};

} // namespace nodehammer::viewer
