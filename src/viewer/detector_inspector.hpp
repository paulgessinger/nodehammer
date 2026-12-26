#pragma once

#include <ir/expanded/scene.hpp>

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace nodehammer::viewer {

struct DetectorDetails {
    std::string path;
    std::vector<std::pair<std::string, std::string>> fields;
};

/// Inspect one original placement, before filtering, cuts or mesh merging.
/// The ordinal is zero-based in the source preorder. Cache the result until
/// selection changes, since an element catalog is indexed by ID, not placement.
[[nodiscard]] DetectorDetails inspectDetector(const ir::semantic::Scene &source,
                                              const ir::expanded::Node &node,
                                              std::uint64_t ordinal);

} // namespace nodehammer::viewer
