#pragma once

#include <viewer/scene_visibility.hpp>

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <span>
#include <vector>

namespace nodehammer::viewer {

// Both the transient colour buffer and the immutable shadow buffer use this
// stride. The shadow pass ignores the LOD fades and selection strength.
struct InstanceGpu {
    glm::mat4 transform;
    glm::vec4 lod{0.f};
};

inline bool aabbOutsideFrustum(const glm::vec3 &min, const glm::vec3 &max,
                               const std::array<glm::vec4, 6> &planes) {
    for (const auto &plane : planes) {
        const glm::vec3 positive{
            plane.x >= 0.f ? max.x : min.x,
            plane.y >= 0.f ? max.y : min.y,
            plane.z >= 0.f ? max.z : min.z,
        };
        if (glm::dot(glm::vec3{plane}, positive) + plane.w < 0.f) {
            return true;
        }
    }
    return false;
}

// Contiguous ranges let the colour pass reuse static transforms without
// changing draw order. Only accept a whole block if every bound is inside
// every plane. Intersecting blocks use the usual per-instance frustum test.
struct InstanceRanges {
    static constexpr size_t blockSize = 64;
    static constexpr size_t minInstances = 4096;
    struct Run {
        int first;
        int count;
    };
    std::vector<MeshBounds> blocks;
    std::vector<Run> runs;
    uint32_t count{};

    void build(std::span<const glm::vec3> mins, std::span<const glm::vec3> maxs) {
        assert(mins.size() == maxs.size());
        blocks.clear();
        runs.clear();
        count = 0;
        if (mins.size() < minInstances) {
            return;
        }
        blocks.reserve((mins.size() + blockSize - 1) / blockSize);
        for (size_t i = 0; i < mins.size(); ++i) {
            if (i % blockSize == 0) {
                blocks.emplace_back();
            }
            auto &b = blocks.back();
            b.min = glm::min(b.min, mins[i]);
            b.max = glm::max(b.max, maxs[i]);
        }
    }

    bool collect(std::span<const glm::vec3> mins, std::span<const glm::vec3> maxs,
                 const std::array<glm::vec4, 6> &planes) {
        runs.clear();
        count = 0;
        if (blocks.empty()) {
            return false;
        }
        assert(mins.size() == maxs.size());
        assert(blocks.size() == (mins.size() + blockSize - 1) / blockSize);
        // Keep the worst case bounded for both small groups and very
        // fragmented views. The compacted draw remains a cheaper fallback.
        const auto max_runs = std::min<size_t>(256, mins.size() / 128);
        const auto add = [&](int first, int length) {
            count += static_cast<uint32_t>(length);
            if (!runs.empty() && runs.back().first + runs.back().count == first) {
                runs.back().count += length;
            } else {
                runs.push_back({first, length});
            }
        };
        for (size_t i = 0; i < blocks.size(); ++i) {
            const auto &b = blocks[i];
            if (aabbOutsideFrustum(b.min, b.max, planes)) {
                continue;
            }
            const size_t first = i * blockSize;
            const auto end = std::min(first + blockSize, mins.size());
            // Swapping the corners tests the *least* positive point for
            // each plane, proving the entire block is inside.
            if (!aabbOutsideFrustum(b.max, b.min, planes)) {
                add(static_cast<int>(first), static_cast<int>(end - first));
            } else {
                for (size_t j = first; j < end; ++j) {
                    if (!aabbOutsideFrustum(mins[j], maxs[j], planes)) {
                        add(static_cast<int>(j), 1);
                    }
                }
            }
            // Avoid turning scattered hits into thousands of tiny draws.
            if (runs.size() > max_runs) {
                runs.clear();
                count = 0;
                return false;
            }
        }
        return true;
    }
};

} // namespace nodehammer::viewer
