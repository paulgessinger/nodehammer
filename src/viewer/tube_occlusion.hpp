#pragma once

#include <viewer/scene_visibility.hpp>

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <span>
#include <vector>

namespace nodehammer::viewer {

// One conservative world-space bound per contiguous block. An indirect draw can
// cover just part of a block at a frustum gap or an LOD boundary. Testing the
// entire block in that case can only keep extra geometry.
struct TubeBlock {
    glm::vec4 min;
    glm::vec4 max;
};

// Storage layout shared with tube_occlusion.glsl. Source and destination are
// instance indices, not byte offsets. No indirect base-instance feature needed.
struct TubeJob {
    uint32_t first;
    uint32_t end;
    uint32_t source;
    uint32_t destination;
    uint32_t bounds;
    uint32_t index_count;
};

struct TubeOcclusionPlan {
    // Match the shader's block size and workgroup width.
    static constexpr uint32_t blockSize = 16;
    static constexpr uint32_t blocksPerJob = 128;
    // Two passes cost more than they save in close-ups with few placements,
    // and at detector scale where even the nearest tubes are subpixel.
    static constexpr uint32_t minInstances = 32768;
    static constexpr float minDiameterPixels = 0.5f;
    // Bound scratch space and draw count. Fall back as a unit on overflow.
    static constexpr uint32_t maxInstances = 512 * 1024;
    static constexpr uint32_t maxJobs = 2048;

    std::vector<TubeJob> jobs;
    uint32_t instances{};
    bool overflow{};

    static uint32_t appendBounds(std::vector<TubeBlock> &blocks, std::span<const glm::vec3> mins,
                                 std::span<const glm::vec3> maxs) {
        assert(mins.size() == maxs.size());
        const auto base = static_cast<uint32_t>(blocks.size());
        for (size_t i = 0; i < mins.size(); i += blockSize) {
            MeshBounds box;
            const auto end = std::min(i + blockSize, mins.size());
            for (size_t j = i; j < end; ++j) {
                box.min = glm::min(box.min, mins[j]);
                box.max = glm::max(box.max, maxs[j]);
            }
            blocks.push_back({glm::vec4(box.min, 0.f), glm::vec4(box.max, 0.f)});
        }
        return base;
    }

    void reset() {
        jobs.clear();
        instances = 0;
        overflow = false;
    }

    // Jobs partition visible runs without reordering placements. A lane's
    // history key is its first source instance, unique even for split blocks.
    void add(uint32_t first, uint32_t count, uint32_t source, uint32_t bounds,
             uint32_t index_count) {
        if (overflow || count > maxInstances - instances) {
            overflow = true;
            return;
        }
        const uint32_t end = first + count;
        while (first < end) {
            if (jobs.size() == maxJobs) {
                overflow = true;
                return;
            }
            const auto next = std::min(end, (first / blockSize + blocksPerJob) * blockSize);
            jobs.push_back({first, next, source, instances, bounds, index_count});
            instances += next - first;
            first = next;
        }
    }

    [[nodiscard]] bool eligible() const { return !overflow && instances >= minInstances; }
};

} // namespace nodehammer::viewer
