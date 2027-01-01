#pragma once

#include <viewer/scene_visibility.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <span>
#include <vector>

namespace nodehammer::viewer {

/// A rotated sweep start or a segment count not divisible by four can
/// leave the proxy's axis-aligned vertices outside the source mesh bounds.
/// Frustum and occlusion tests must enclose both representations.
inline void includeTubeProxy(MeshBounds &bounds, float radius) {
    bounds.min.x = std::min(bounds.min.x, -radius);
    bounds.min.y = std::min(bounds.min.y, -radius);
    bounds.max.x = std::max(bounds.max.x, radius);
    bounds.max.y = std::max(bounds.max.y, radius);
}

/// Largest stretch of a radial vector in the local XY plane. Axial length
/// must not inflate the diameter, even with non-uniform scale or shear.
inline float radialScale(const glm::mat4 &world) {
    const glm::vec3 x{world[0]}, y{world[1]};
    const float a = glm::dot(x, x), b = glm::dot(x, y), c = glm::dot(y, y);
    return std::sqrt(0.5f * (a + c + std::sqrt((a - c) * (a - c) + 4 * b * b)));
}

/// Each clip-space axis spans two units across the viewport.
inline float focalLengthPixels(const glm::mat4 &projection, float width, float height) {
    return 0.5f * std::max(std::abs(projection[0][0]) * width, std::abs(projection[1][1]) * height);
}

/// One decision for a range of placements. Enclose the placement boxes in
/// three cylinders, one about each world axis. This avoids the empty corners
/// of a large group AABB without walking its instances on each camera move.
struct TubeLod {
    glm::vec3 center{};
    glm::vec3 half{};
    glm::vec3 radii{};
    float diameter{};
    bool coarse{};

    void build(float radius, std::span<const glm::mat4> transforms, std::span<const glm::vec3> mins,
               std::span<const glm::vec3> maxs) {
        MeshBounds box;
        for (size_t i = 0; i < transforms.size(); ++i) {
            box.min = glm::min(box.min, mins[i]);
            box.max = glm::max(box.max, maxs[i]);
        }
        center = 0.5f * (box.min + box.max);
        half = 0.5f * (box.max - box.min);
        float scale = 0.f;
        glm::vec3 radius_sq{};
        for (size_t i = 0; i < transforms.size(); ++i) {
            scale = std::max(scale, radialScale(transforms[i]));
            const auto e = glm::max(center - mins[i], maxs[i] - center);
            const auto sq = e * e;
            radius_sq = glm::max(radius_sq, glm::vec3{sq.y + sq.z, sq.x + sq.z, sq.x + sq.y});
        }
        radii = glm::sqrt(radius_sq);
        diameter = 2.f * radius * scale;
        coarse = false;
    }

    [[nodiscard]] float diameterPixels(const glm::mat4 &view, float focal_pixels, bool perspective,
                                       float near_plane) const {
        float depth = 1.f;
        if (perspective) {
            const auto direction = glm::abs(glm::vec3{view[0].z, view[1].z, view[2].z});
            float extent = glm::dot(half, direction);
            for (int i = 0; i < 3; ++i) {
                const float axial = direction[i];
                const float radial = std::sqrt(std::max(0.f, 1.f - axial * axial));
                extent = std::min(extent, half[i] * axial + radii[i] * radial);
            }
            depth = -(view * glm::vec4{center, 1.f}).z - extent;
            if (depth <= near_plane) {
                return std::numeric_limits<float>::infinity();
            }
        }
        // Same focal-length / depth estimate as wire LOD, in physical pixels.
        return diameter * focal_pixels / depth;
    }

    bool update(bool moving, const glm::mat4 &view, float focal_pixels, bool perspective,
                float near_plane) {
        // Leave a gap between thresholds to avoid toggling near the boundary.
        const float pixels =
            moving ? diameterPixels(view, focal_pixels, perspective, near_plane) : 0.f;
        coarse = pixels > 0.f && pixels < (coarse ? 3.f : 2.7f);
        return coarse;
    }
};

/// A mesh can span both sides of a detector. Keep nearby placements detailed
/// without imposing their LOD on the opposite side. No transform reordering:
/// intersect the visible instance runs with contiguous ranges of equal LOD.
struct TubeLodRanges {
    static constexpr int minSize = 1024;
    static constexpr int maxRanges = 64;
    int stride{};
    std::vector<TubeLod> ranges;

    void build(float radius, std::span<const glm::mat4> transforms, std::span<const glm::vec3> mins,
               std::span<const glm::vec3> maxs) {
        // At most maxRanges - 1 extra draw calls even for scattered visibility.
        ranges.clear();
        const int size = static_cast<int>(transforms.size());
        stride = std::max(minSize, (size + maxRanges - 1) / maxRanges);
        for (size_t i = 0; i < transforms.size(); i += static_cast<size_t>(stride)) {
            const auto n = std::min(static_cast<size_t>(stride), transforms.size() - i);
            ranges.emplace_back().build(radius, transforms.subspan(i, n), mins.subspan(i, n),
                                        maxs.subspan(i, n));
        }
    }

    void update(bool moving, const glm::mat4 &view, float focal_pixels, bool perspective,
                float near_plane) {
        for (auto &range : ranges) {
            range.update(moving, view, focal_pixels, perspective, near_plane);
        }
    }

    template <class Draw> void visit(int first, int count, Draw draw) const {
        if (count == 0) {
            return;
        }
        // A scene can opt into occlusion without requesting a proxy mesh.
        if (ranges.empty()) {
            draw(first, count, false);
            return;
        }
        const int end = first + count;
        int start = first;
        bool coarse = ranges.at(static_cast<size_t>(first / stride)).coarse;
        for (int i = (first / stride + 1) * stride; i < end; i += stride) {
            const bool next = ranges.at(static_cast<size_t>(i / stride)).coarse;
            if (next != coarse) {
                draw(start, i - start, coarse);
                start = i;
                coarse = next;
            }
        }
        draw(start, end - start, coarse);
    }
};

} // namespace nodehammer::viewer
