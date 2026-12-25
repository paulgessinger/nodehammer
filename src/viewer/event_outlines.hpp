#pragma once

#include <ir/semantic/element_catalog.hpp>
#include <viewer/event_render_data.hpp>
#include <viewer/outline_data.hpp>

#include <map>
#include <vector>

namespace nodehammer::viewer {

// Temporary, in-memory producer data. A fixture fingerprint guards this demo
// until geometry annotations and a persistent revision ID are available.
struct EventDetector {
    std::uint64_t geometry_hash{};
    float world_scale{};
    std::vector<ir::semantic::ElementBinding> bindings;
    [[nodiscard]] bool matches(std::uint64_t hash, float scale) const {
        return hash == geometry_hash && scale == world_scale;
    }
};

/// Only the current event's contributors are retained. Local meshes are
/// shared across events for the lifetime of one detector catalog.
class EventOutlines {
  public:
    explicit EventOutlines(ir::semantic::ElementCatalog catalog);
    void prepare(const EventRenderData &data);
    [[nodiscard]] std::vector<OutlineInstance> visible(const EventRenderData &data) const;

    [[nodiscard]] const auto &meshes() const { return meshes_; }
    [[nodiscard]] std::size_t unresolved() const { return unresolved_; }
    [[nodiscard]] std::size_t size() const { return targets_.size(); }
    [[nodiscard]] glm::vec3 min() const { return min_; }
    [[nodiscard]] glm::vec3 max() const { return max_; }

  private:
    struct Target {
        OutlineInstance instance;
        std::vector<EventSelection> contributors;
    };
    ir::semantic::ElementCatalog catalog_;
    std::map<ir::semantic::ShapeId, std::size_t> mesh_indices_;
    std::vector<OutlineMesh> meshes_;
    std::vector<Target> targets_;
    std::size_t unresolved_{};
    glm::vec3 min_{}, max_{};
};

} // namespace nodehammer::viewer
