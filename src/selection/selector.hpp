#pragma once

#include <ankerl/unordered_dense.h>
#include <config/config_ast.hpp>
#include <diagnostics.hpp>
#include <ir/expanded/scene.hpp>

#include <span>
#include <vector>

namespace nodehammer::selection {

// ── SelectionResult ───────────────────────────────────────────────────────────

struct SelectionResult {
    ankerl::unordered_dense::set<ir::expanded::NodeId> kept;
    ankerl::unordered_dense::set<ir::expanded::NodeId> dropped;
    DiagnosticList diags;
};

// ── SelectionEngine ───────────────────────────────────────────────────────────

/// Evaluates [[selection_rules]] against an expanded scene, with a shared-scene
/// pruning overload that selects occurrences without expanding the scene.
///
/// Rule semantics:
///   - Default disposition: every node is KEPT (no rules = no filtering).
///   - Rules are evaluated in declaration order; LAST matching rule wins.
///   - KeepIf: predicate true → node is kept.
///   - DropIf: predicate true → node is dropped.
///   - scope (optional path glob): if set, the rule is only evaluated for nodes
///     whose path matches the scope. Nodes outside the scope are unaffected.
///
/// Invariants enforced by dryRun:
///   - Descendant invariant: if a node is dropped, all descendants are dropped.
///     When a descendant was explicitly kept by a later rule, NH0400 is emitted.
///   - Root-dropped guard: if the root node ends up in the dropped set, prune()
///     is a no-op and emits NH0401.
class SelectionEngine {
  public:
    explicit SelectionEngine(std::vector<config::SelectionRule> rules, bool hoistOrphans = false);

    /// Compute which nodes would be kept or dropped without modifying the scene.
    [[nodiscard]] SelectionResult dryRun(const ir::expanded::Scene &scene) const;

    /// Remove dropped nodes from the scene in-place and garbage-collect
    /// unreferenced logVols, shapes, and materials.
    ///
    /// If the root node is in the dropped set the scene is left unchanged and
    /// an NH0401 error is emitted.  Returns accumulated diagnostics.
    DiagnosticList prune(ir::expanded::Scene &scene) const;
    /// Select directly from shared geometry via selection/shared_scene.hpp.
    [[nodiscard]] DiagnosticList prune(ir::semantic::Scene &scene) const;

  private:
    std::vector<config::SelectionRule> rules_;
    bool hoistOrphans_{false};

    /// Core evaluation logic shared by dryRun() and prune().
    [[nodiscard]] SelectionResult evaluate(const ir::expanded::Scene &scene,
                                           std::span<const ir::expanded::NodeId> reachable) const;
};

} // namespace nodehammer::selection
