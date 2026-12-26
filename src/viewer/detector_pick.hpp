#pragma once

#include <viewer/config.hpp>
#include <viewer/scene_visibility.hpp>

#include <functional>
#include <optional>

namespace nodehammer::tessellation {
class OccurrenceNodes;
}

namespace nodehammer::viewer {

/// Clicks are in top-left viewport coordinates. Pass the offscreen target
/// dimensions and its fragment origin for wire and hull LOD sampling.
class DetectorPicker {
  public:
    using Filter = std::function<bool(const ir::render::Node &)>;

    /// Called only on mesh candidates intersecting the ray. A merged instance
    /// picks its owner, the smallest independently drawable detector branch.
    [[nodiscard]] std::optional<ir::render::NodeId>
    pick(const ir::render::Scene &scene, const Camera &camera, const Config &cfg, glm::vec2 pixel,
         glm::vec2 viewport, bool cut_ready, const Filter &accept,
         const RenderQualitySettings &quality = {}, glm::vec2 render_size = {},
         bool origin_top_left = true);

    /// Return the original placement ordinal, testing only contributors of a
    /// visible merge. The source and occurrence index must belong together.
    [[nodiscard]] std::optional<std::uint64_t> pickSensitive(
        const ir::render::Scene &scene, const Camera &camera, const Config &cfg, glm::vec2 pixel,
        glm::vec2 viewport, bool cut_ready, const Filter &visible,
        const std::function<bool(std::uint64_t)> &sensitive, const ir::semantic::Scene &source,
        const tessellation::OccurrenceNodes &sourceNodes, const RenderQualitySettings &quality = {},
        glm::vec2 render_size = {}, bool origin_top_left = true);

    /// Local bounds shared by instances. Clear caches when retiring a scene.
    [[nodiscard]] std::optional<MeshBounds> bounds(const ir::render::Scene &scene,
                                                   ir::render::MeshAssetId id);
    void clear();

  private:
    struct Sensor {
        ir::render::MeshAsset mesh;
        MeshBounds bounds;
    };
    const ir::render::Scene *scene_{};
    const ir::semantic::Scene *source_{};
    ankerl::unordered_dense::map<ir::render::MeshAssetId, MeshBounds> bounds_;
    ankerl::unordered_dense::map<ir::semantic::ShapeId, Sensor> sensors_;
};

} // namespace nodehammer::viewer
