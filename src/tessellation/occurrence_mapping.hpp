#pragma once

#include <geometry/approximation.hpp>
#include <selection/occurrence_selector.hpp>

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <vector>

namespace nodehammer::tessellation {

/// Map the working scene's zero-based preorder to the immutable detector.
/// Only selection and hull replacement change occurrence order or count.
/// A Boolean wedge prunes nodes without renumbering surviving occurrences.
struct OccurrenceMapping {
    selection::SelectionOrdinals selected;
    std::vector<geometry::HullReplacement> hulls;

    struct Source {
        std::uint64_t ordinal;
        bool hull;
    };

    [[nodiscard]] Source resolve(std::uint64_t ordinal) const {
        // Undo the topology changes in reverse order. A hull root keeps its
        // own ordinal, and only subsequent placements skip its descendants.
        const auto next =
            std::ranges::lower_bound(hulls, ordinal, {}, &geometry::HullReplacement::ordinal);
        const bool hull = next != hulls.end() && next->ordinal == ordinal;
        if (next != hulls.begin()) {
            ordinal += std::prev(next)->removedThrough;
        }
        return {selected.sourceOrdinal(ordinal), hull};
    }
};

} // namespace nodehammer::tessellation
