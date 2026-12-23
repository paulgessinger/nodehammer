#pragma once

#include <viewer/config.hpp>

#include <glm/glm.hpp>

#include <cmath>
#include <numbers>

namespace nodehammer::viewer {

/// Enabled event clipping works per fragment, including when the detector
/// wedge was cut during tessellation. Share the same sector with picking.
struct EventWedge {
    bool active;
    bool large;
    glm::vec2 start;
    glm::vec2 end;

    explicit EventWedge(const Config &cfg)
        : active(!cfg.event_full_azimuth && (cfg.boolean_cut || cfg.angle_cut)) {
        const auto normalized = [](float radians) {
            constexpr float tau = 2.f * std::numbers::pi_v<float>;
            const float angle = std::fmod(radians, tau);
            return angle < 0.f ? angle + tau : angle;
        };
        const float a = glm::radians(cfg.angle_cut_start_deg);
        const float b = glm::radians(cfg.angle_cut_end_deg);
        large = normalized(normalized(b) - normalized(a)) > std::numbers::pi_v<float>;
        start = {std::cos(a), std::sin(a)};
        end = {std::cos(b), std::sin(b)};
    }

    [[nodiscard]] bool clips(glm::vec2 p) const {
        if (!active) {
            return false;
        }
        const float side_start = start.x * p.y - start.y * p.x;
        const float side_end = end.x * p.y - end.y * p.x;
        return large ? (side_start >= 0.f || side_end <= 0.f)
                     : (side_start >= 0.f && side_end <= 0.f);
    }
};

} // namespace nodehammer::viewer
