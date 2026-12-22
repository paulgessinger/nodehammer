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
    ElementCatalog(std::shared_ptr<const Scene> scene, std::vector<ElementBinding> bindings);

    [[nodiscard]] const Scene &scene() const { return *scene_; }
    [[nodiscard]] std::optional<ElementPlacement> resolve(const DetectorElementKey &key) const;

  private:
    struct Entry {
        std::uint64_t id, ordinal;
    };
    std::shared_ptr<const Scene> scene_;
    ankerl::unordered_dense::map<std::string, std::vector<Entry>> readouts_;
    SourceOccurrenceIndex::ChildOffsets childOffsets_;
};

} // namespace nodehammer::ir::semantic
