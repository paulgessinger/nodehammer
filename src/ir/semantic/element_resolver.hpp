#pragma once
#include <ir/semantic.hpp>
#include <nodehammer/element_identification.hpp>

#include <algorithm>
#include <optional>

namespace nodehammer::detail {
struct ElementResolver {
    ir::semantic::DetectorAnnotations catalog;

    static bool usesDefault(const ElementIdentification &decision) {
        return std::holds_alternative<ElementIdentification::Default>(decision.decision_);
    }

    void add(std::uint64_t ordinal, ElementIdentification decision,
             std::optional<DetectorElementKey> fallback = {}) {
        if (auto *key = std::get_if<DetectorElementKey>(&decision.decision_)) {
            catalog.readouts[key->readout].push_back({key->id, ordinal});
        } else if (fallback && usesDefault(decision)) {
            catalog.readouts[fallback->readout].push_back({fallback->id, ordinal});
        }
    }

    void finish(ir::semantic::Scene &scene) {
        if (!catalog.readouts.empty()) {
            for (auto &[name, entries] : catalog.readouts) {
                std::ranges::sort(entries, {}, &ir::semantic::DetectorAnnotations::Entry::id);
            }
            scene.detector = std::move(catalog);
        }
    }
};
} // namespace nodehammer::detail
