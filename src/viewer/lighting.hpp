#pragma once

#include <viewer/config.hpp>
#include <viewer/render_quality.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <optional>

namespace nodehammer::viewer {

/// Transform world directions back into the fixed studio environment. The rig
/// rotates about the beam (+Z), then tilts around its local +Y axis.
[[nodiscard]] inline glm::mat3 studioLookupRotation(float azimuth_deg, float tilt_deg) {
    auto rig = glm::rotate(glm::mat4{1.f}, glm::radians(azimuth_deg), glm::vec3{0, 0, 1});
    rig = glm::rotate(rig, glm::radians(tilt_deg), glm::vec3{0, 1, 0});
    return glm::transpose(glm::mat3{rig});
}

/// Direction from the detector toward a light centered in the removed sector.
/// Positive elevation tilts the light toward the +Z endcap.
[[nodiscard]] inline std::optional<glm::vec3> wedgeLightDirection(bool enabled, float start_deg,
                                                                  float end_deg, float tilt_deg) {
    if (!enabled || !std::isfinite(start_deg) || !std::isfinite(end_deg) ||
        !std::isfinite(tilt_deg)) {
        return std::nullopt;
    }
    const double start = std::fmod(static_cast<double>(start_deg), 360.0);
    const double end = std::fmod(static_cast<double>(end_deg), 360.0);
    const double span = std::fmod(end - start + 720.0, 360.0);
    // Match WedgeCutJob's one-microradian tolerance at both ends.
    if (glm::radians(std::min(span, 360.0 - span)) < 1e-6) {
        return std::nullopt;
    }
    const double phi = glm::radians(start + 0.5 * span);
    const double tilt = glm::radians(static_cast<double>(tilt_deg));
    return glm::vec3{
        glm::dvec3{std::cos(phi) * std::cos(tilt), std::sin(phi) * std::cos(tilt), std::sin(tilt)}};
}

/// Both lights see the same geometry, including any live cut.
struct ShadowCut {
    float start{};
    float end{};
    bool clip{};
    bool instance_cut{};
    bool operator==(const ShadowCut &) const = default;
};

/// Within one geometry generation, only the light direction and the live
/// cut affect a light's depth map.
struct ShadowKey {
    glm::vec3 direction;
    ShadowCut cut{};
    bool operator==(const ShadowKey &) const = default;
};

struct SceneLighting {
    glm::mat3 lookup{1.f};
    float gain{1.f};
    std::optional<glm::vec3> studio_key;
    glm::vec4 wedge{0.f};
    std::optional<ShadowKey> studio_shadow;
    std::optional<ShadowKey> wedge_shadow;
};

[[nodiscard]] inline SceneLighting
sceneLighting(const Config &cfg, const RenderQualitySettings &quality, bool cut_ready) {
    SceneLighting result;
    if (!cfg.enable_pbr) {
        return result;
    }
    if (quality.sky_model == SkyModel::Studio) {
        result.lookup = studioLookupRotation(quality.studio_rotation_deg, quality.studio_tilt_deg);
        result.gain = quality.studio_intensity;
        // The studio's direct key turns with the rig, independent of the
        // atmospheric sun. Keep it oblique to the endcaps and the barrel.
        result.studio_key =
            glm::normalize(glm::transpose(result.lookup) * glm::vec3{0.4f, 0.7f, 0.6f});
    }
    const bool cut = cfg.boolean_cut || cfg.angle_cut;
    const auto wedge = wedgeLightDirection(
        cut && quality.wedge_light && quality.wedge_light_intensity > 0.f, cfg.angle_cut_start_deg,
        cfg.angle_cut_end_deg, quality.wedge_light_tilt_deg);
    if (wedge) {
        result.wedge = {*wedge, quality.wedge_light_intensity};
    }
    if (quality.cast_shadows && quality.debug_view == DebugView::Off) {
        // A baked cut already includes its caps and needs no clipping.
        ShadowCut live_cut;
        if (cut && !cut_ready) {
            live_cut.start = cfg.angle_cut_start_deg;
            live_cut.end = cfg.angle_cut_end_deg;
            live_cut.clip = cfg.boolean_cut || cfg.shader_angle_cut;
            live_cut.instance_cut = true;
        }
        if (result.studio_key && result.gain > 0.f) {
            result.studio_shadow = ShadowKey{*result.studio_key, live_cut};
        }
        if (wedge) {
            result.wedge_shadow = ShadowKey{*wedge, live_cut};
        }
    }
    return result;
}

struct ShadowProjection {
    glm::mat4 world_to_light;
    float texel_world;
    float depth_span;
};

/// Camera-independent orthographic projection. XY spans [-1, 1], with no
/// texture-origin conversion. Depth increases toward the light from 0 to 1.
[[nodiscard]] inline ShadowProjection shadowProjection(glm::vec3 bounds_min, glm::vec3 bounds_max,
                                                       glm::vec3 to_light, int map_size) {
    const auto center = (bounds_min + bounds_max) * 0.5f;
    const auto size = glm::abs(bounds_max - bounds_min);
    const auto toward = glm::length(to_light) > 0.f ? glm::normalize(to_light) : glm::vec3{1, 0, 0};
    // Keep +Z upright for the rotating wedge. At the poles use +Y instead.
    const auto horizontal = glm::cross(glm::vec3{0, 0, 1}, toward);
    const auto right = glm::length(horizontal) > 1e-6f
                           ? glm::normalize(horizontal)
                           : glm::normalize(glm::cross(glm::vec3{0, 1, 0}, toward));
    const auto up = glm::cross(toward, right);

    // The projected width of a box along each unit axis is the sum of
    // its absolute edge projections. Leave a small border for filtering.
    const auto span = [&](glm::vec3 axis) { return glm::dot(glm::abs(axis), size); };
    const float side = 1.02f * std::max({span(right), span(up), 1e-4f});
    const float depth_span = span(toward) + 0.02f * side;
    const auto x = right * (2.f / side);
    const auto y = up * (2.f / side);
    const auto z = toward / depth_span;
    const glm::mat4 rows{glm::vec4{x, -glm::dot(x, center)}, glm::vec4{y, -glm::dot(y, center)},
                         glm::vec4{z, 0.5f - glm::dot(z, center)}, glm::vec4{0, 0, 0, 1}};
    return {glm::transpose(rows), side / static_cast<float>(std::max(map_size, 1)), depth_span};
}

} // namespace nodehammer::viewer
