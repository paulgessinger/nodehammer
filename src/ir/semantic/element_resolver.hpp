#pragma once
#include <ir/semantic.hpp>
#include <nodehammer/element_identification.hpp>

#include <algorithm>

namespace nodehammer::detail {
struct ElementResolver {
    ir::semantic::DetectorAnnotations catalog;

    static bool usesDefault(const ElementIdentification &decision) {
        return std::holds_alternative<ElementIdentification::Default>(decision.decision_);
    }

    void add(std::uint64_t ordinal, ElementIdentification decision) {
        if (auto *key = std::get_if<DetectorElementKey>(&decision.decision_)) {
            catalog.readouts[key->readout].push_back({key->id, ordinal});
        }
    }

    void finish(ir::semantic::Scene &scene) {
        if (!catalog.readouts.empty()) {
            for (auto &[name, entries] : catalog.readouts) {
                const auto byId = &ir::semantic::DetectorAnnotations::Entry::id;
                if (!std::ranges::is_sorted(entries, {}, byId)) {
                    std::ranges::sort(entries, {}, byId);
                }
            }
            scene.detector = std::move(catalog);
        }
    }
};
} // namespace nodehammer::detail
