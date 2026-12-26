#pragma once

#include <config/config_ast.hpp>
#include <diagnostics.hpp>
#include <ir/semantic.hpp>

#include <vector>

namespace nodehammer::selection {
class SelectionOrdinals;
}

namespace nodehammer::ir::semantic {

/// Select physical occurrences directly from shared geometry, without expanding
/// the scene. Replace the scene with the selected shared result in-place.
DiagnosticList select(Scene &scene, const std::vector<config::SelectionRule> &rules, bool hoist);

/// Project a selection into an owned shared scene without expanding or first
/// copying the entire source. The viewer keeps the annotated original, so a
/// reduced working copy omits its catalog without reporting a loss on export.
Scene selectCopy(const Scene &scene, const std::vector<config::SelectionRule> &rules, bool hoist,
                 DiagnosticList &diags, selection::SelectionOrdinals *ordinals = nullptr);

} // namespace nodehammer::ir::semantic
