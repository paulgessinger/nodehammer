#pragma once

#include <ir/render.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

namespace nodehammer::viewer {

// Shared by the render pass and CPU detector picking.
struct MeshBounds {
    glm::vec3 min{std::numeric_limits<float>::max()};
    glm::vec3 max{std::numeric_limits<float>::lowest()};
};

inline MeshBounds meshBounds(const ir::render::MeshAsset &mesh) {
    MeshBounds bounds;
    for (const auto &v : mesh.vertices) {
        bounds.min = glm::min(bounds.min, v.position);
        bounds.max = glm::max(bounds.max, v.position);
    }
    return bounds;
}

/// Transform an AABB by a 4x4 affine matrix using Arvo's trick — cheaper
/// than transforming all 8 corners. Each output axis is built from the
/// positive/negative contributions of each row of the matrix.
inline void transformAabb(const glm::mat4 &m, const glm::vec3 &lmin, const glm::vec3 &lmax,
                          glm::vec3 &wmin, glm::vec3 &wmax) {
    glm::vec3 tr = glm::vec3(m[3]);
    wmin = tr;
    wmax = tr;
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            const float a = m[j][i] * lmin[j];
            const float b = m[j][i] * lmax[j];
            wmin[i] += std::min(a, b);
            wmax[i] += std::max(a, b);
        }
    }
}

inline constexpr float kTau = 2.f * std::numbers::pi_v<float>;

inline float normalizeAngle(float angle) {
    angle = std::fmod(angle, kTau);
    if (angle < 0.f) {
        angle += kTau;
    }
    return angle;
}

inline float angleSpan(float start, float end) {
    const float span = normalizeAngle(end) - normalizeAngle(start);
    return span >= 0.f ? span : span + kTau;
}

inline bool aabbFullyInsideAngleCut(const glm::vec3 &min, const glm::vec3 &max, float start,
                                    float end) {
    if (std::abs(normalizeAngle(start) - normalizeAngle(end)) < 0.0001f) {
        return false;
    }
    if (min.x <= 0.f && max.x >= 0.f && min.y <= 0.f && max.y >= 0.f) {
        return false;
    }

    const float cut_width = angleSpan(start, end);
    float first = kTau, last = 0.f;
    const glm::vec2 corners[4] = {
        {min.x, min.y},
        {min.x, max.y},
        {max.x, min.y},
        {max.x, max.y},
    };
    for (const auto &corner : corners) {
        const auto offset = angleSpan(start, std::atan2(corner.y, corner.x));
        if (offset > cut_width ||
            (cut_width > 0.5f * kTau && (offset == 0.f || offset == cut_width))) {
            return false;
        }
        first = std::min(first, offset);
        last = std::max(last, offset);
    }
    // A box not containing the axis spans less than half a turn. A larger
    // spread means the footprint wraps across the cut start and covers
    // the kept sector, even though all four corners would be discarded.
    return last - first < 0.5f * kTau;
}

class HullFade {
  public:
    HullFade(const glm::mat4 &view, const glm::mat4 &viewProj, float width, float pixels,
             float band)
        : view_proj(viewProj), cam_right(view[0][0], view[1][0], view[2][0]), fb_width_f(width),
          lod_lo(std::max(0.f, pixels - std::max(1.f, band))),
          lod_hi(pixels + std::max(1.f, band)) {}

    // Per-instance LOD cross-fade factor from projected screen size. `cam_right`
    // is the camera's world-space right axis (first row of the view rotation);
    // projecting the instance center and a point offset by its bounding radius
    // along that axis and measuring the clip-space delta yields a pixel radius
    // that is correct for both perspective and orthographic cameras (w = 1 for
    // ortho). Large on screen (close) -> 0 (draw detailed slabs); small (far) ->
    // 1 (draw hull proxy); the band in between draws both and dithers.
    //
    // The size comes from the mesh-space bounding *sphere* (per-group local
    // center/radius) transformed by the instance matrix -- NOT the world AABB.
    // A sphere is rotation-invariant, so two identical stacks at different
    // azimuths get the same projected size and switch together. Deriving the
    // size from the world AABB instead inflates it by up to ~sqrt(2) for slabs
    // rotated off the world axes, which splits a ring of calo staves across the
    // switch band (some hull, some detail at the same distance).
    [[nodiscard]] float operator()(const glm::mat4 &m, const glm::vec3 &local_center,
                                   float local_radius) const {
        const glm::vec3 center = glm::vec3(m * glm::vec4{local_center, 1.f});
        // Largest axis scale of the instance transform; scales the mesh-space
        // radius into world space without re-AABB'ing the rotated box.
        const float scale = std::max({glm::length(glm::vec3(m[0])), glm::length(glm::vec3(m[1])),
                                      glm::length(glm::vec3(m[2]))});
        const float radius = local_radius * scale;
        const glm::vec4 c0 = view_proj * glm::vec4{center, 1.f};
        const glm::vec4 c1 = view_proj * glm::vec4{center + radius * cam_right, 1.f};
        const float w0 = std::max(1e-4f, std::abs(c0.w));
        const float w1 = std::max(1e-4f, std::abs(c1.w));
        const float screen_px = std::abs(c1.x / w1 - c0.x / w0) * 0.5f * fb_width_f;
        return 1.f - glm::smoothstep(lod_lo, lod_hi, screen_px);
    }

  private:
    glm::mat4 view_proj;
    glm::vec3 cam_right;
    float fb_width_f;
    float lod_lo;
    float lod_hi;
};

} // namespace nodehammer::viewer
