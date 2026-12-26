#pragma once

#include <ir/semantic/occurrence_index.hpp>
#include <nodehammer/event_builder.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace nodehammer::ir::semantic {

struct ElementBinding {
    DetectorElementKey key;
    std::uint64_t ordinal{}; // Zero-based source preorder, including the root.
};

struct ElementPlacement {
    std::uint64_t ordinal{};
    ShapeId shape;
    glm::dmat4 world{1.0}; // In geometry units.
};

// One catalog pins the immutable source that defines its ordinals. Keys are
// unique within a readout. Several keys may address the same placement.
class ElementCatalog {
  public:
    /// Use the persistent bindings on an annotated source. Avoid duplicating
    /// potentially large readout columns in the viewer.
    explicit ElementCatalog(std::shared_ptr<const Scene> scene);
    ElementCatalog(std::shared_ptr<const Scene> scene, std::vector<ElementBinding> bindings);

    [[nodiscard]] const Scene &scene() const { return *scene_; }
    [[nodiscard]] std::optional<ElementPlacement> resolve(const DetectorElementKey &key) const;

  private:
    using Entry = DetectorAnnotations::Entry;
    std::shared_ptr<const Scene> scene_;
    std::optional<DetectorAnnotations::Readouts> overrides_;
    SourceOccurrenceIndex::ChildOffsets childOffsets_;
};

} // namespace nodehammer::ir::semantic
