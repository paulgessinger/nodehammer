#pragma once

#include <ir/semantic/element_catalog.hpp>
#include <viewer/event_render_data.hpp>
#include <viewer/outline_data.hpp>

#include <map>
#include <optional>
#include <span>
#include <vector>

namespace nodehammer::viewer {

// The built-in demo predates annotated geometry. Only the exact bundled
// fixture may supply its synthetic ordinals.
struct EventDetector {
    std::uint64_t geometry_hash{};
    float world_scale{};
    std::vector<ir::semantic::ElementBinding> bindings;
    [[nodiscard]] bool matches(std::uint64_t hash, float scale) const {
        return hash == geometry_hash && scale == world_scale;
    }
};

/// Only matching geometry can supply the event's display scale.
[[nodiscard]] std::optional<float> eventDetectorScale(const EventScene &event,
                                                      const ir::semantic::Scene &scene);

/// Check the exact input revision and units before resolving any element.
/// A mismatch disables outlines without hiding independent world-space data.
[[nodiscard]] bool matchEventDetector(const EventScene &event, const ir::semantic::Scene &scene,
                                      const EventDetector *demo, std::uint64_t geometry_hash,
                                      float world_scale, std::string &note);

[[nodiscard]] ir::semantic::ElementCatalog
eventCatalog(std::shared_ptr<const ir::semantic::Scene> scene, const EventDetector *demo);

/// Only the current event's contributors are retained. Local meshes are
/// shared across events for the lifetime of one detector catalog.
class EventOutlines {
  public:
    explicit EventOutlines(ir::semantic::ElementCatalog catalog);
    void prepare(const EventRenderData &data);
    [[nodiscard]] bool matchesSource(const ir::semantic::Scene &scene) const {
        return &catalog_.scene() == &scene;
    }
    [[nodiscard]] std::vector<OutlineInstance> visible(const EventRenderData &data) const;
    [[nodiscard]] std::optional<EventBounds> visibleBounds(const EventRenderData &data) const;
    [[nodiscard]] std::span<const EventSelection> contributors(std::uint64_t ordinal) const;
    /// Direct element of a hit, cell or one specific track state in the prepared event.
    [[nodiscard]] std::optional<std::uint64_t>
    placement(const EventRenderData &data, EventSelection row, std::size_t state = 0) const;
    /// First state on this track that contributed to the selected placement.
    [[nodiscard]] std::optional<std::size_t>
    stateAt(const EventRenderData &data, EventSelection row, std::uint64_t ordinal) const;

    [[nodiscard]] const auto &meshes() const { return meshes_; }
    [[nodiscard]] std::size_t unresolved() const { return unresolved_; }
    [[nodiscard]] std::size_t size() const { return targets_.size(); }
    [[nodiscard]] glm::vec3 min() const { return min_; }
    [[nodiscard]] glm::vec3 max() const { return max_; }

  private:
    struct Target {
        OutlineInstance instance;
        EventBounds bounds;
        std::vector<EventSelection> contributors;
    };
    template <class Visit> void visitVisible(const EventRenderData &data, Visit visit) const;
    [[nodiscard]] const EventLayer *linkedLayer(const EventRenderData &data,
                                                EventSelection row) const;
    [[nodiscard]] std::optional<std::uint64_t>
    ordinalFor(const std::optional<DetectorElementKey> &key) const;
    ir::semantic::ElementCatalog catalog_;
    EventScene prepared_;
    std::map<ir::semantic::ShapeId, std::size_t> mesh_indices_;
    std::vector<OutlineMesh> meshes_;
    std::map<std::uint64_t, std::size_t> placements_;
    std::vector<Target> targets_;
    std::size_t unresolved_{};
    glm::vec3 min_{}, max_{};
};

/// Frame visible layers and contributing sensors, or the full event when all are hidden.
[[nodiscard]] std::optional<EventBounds> eventFrameBounds(const EventRenderData &data,
                                                          const EventOutlines *outlines);

} // namespace nodehammer::viewer
