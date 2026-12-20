#include <diagnostic_codes.hpp>
#include <ir/node_tree.hpp>
#include <selection/predicate.hpp>
#include <selection/selector.hpp>

#include <glm/gtc/matrix_inverse.hpp>

#include <format>
#include <queue>
#include <unordered_set>

namespace nodehammer::selection {

namespace {

// Compiled form of one SelectionRule: predicates are already turned into callables.
struct CompiledRule {
    config::SelectionAction action{};
    std::optional<Predicate> scopePred; // nullopt when rule.scope is absent
    Predicate pred;
};

std::vector<CompiledRule> compileRules(const std::vector<config::SelectionRule> &rules) {
    std::vector<CompiledRule> out;
    out.reserve(rules.size());
    for (const auto &r : rules) {
        CompiledRule cr;
        cr.action = r.action;
        cr.pred = compilePredicate(r.predicate);
        if (r.scope.has_value()) {
            cr.scopePred = makePathGlobPredicate(*r.scope);
        }
        out.push_back(std::move(cr));
    }
    return out;
}

// Transitively collect all SemanticShapeIds referenced by the given root shapes,
// following left/right operands of boolean shapes.
std::unordered_set<ir::semantic::ShapeId>
collectReferencedShapes(const ir::expanded::Scene &scene,
                        const std::unordered_set<ir::semantic::ShapeId> &roots) {
    std::unordered_set<ir::semantic::ShapeId> visited = roots;
    std::queue<ir::semantic::ShapeId> q;
    for (const auto &id : roots) {
        q.push(id);
    }
    while (!q.empty()) {
        const auto id = q.front();
        q.pop();
        if (!scene.shapes.contains(id)) {
            continue;
        }
        std::visit(
            [&](const auto &s) {
                using T = std::decay_t<decltype(s)>;
                if constexpr (std::is_same_v<T, ir::semantic::BooleanUnion> ||
                              std::is_same_v<T, ir::semantic::BooleanIntersection> ||
                              std::is_same_v<T, ir::semantic::BooleanSubtraction>) {
                    if (visited.insert(s.left).second) {
                        q.push(s.left);
                    }
                    if (visited.insert(s.right).second) {
                        q.push(s.right);
                    }
                }
            },
            scene.shapes.at(id).data);
    }
    return visited;
}

} // namespace

// ── SelectionEngine ───────────────────────────────────────────────────────────

SelectionEngine::SelectionEngine(std::vector<config::SelectionRule> rules, bool hoistOrphans)
    : rules_(std::move(rules)), hoistOrphans_(hoistOrphans) {}

SelectionResult SelectionEngine::evaluate(const ir::expanded::Scene &scene,
                                          std::span<const ir::expanded::NodeId> reachable) const {
    SelectionResult result;
    if (reachable.empty()) {
        return result;
    }

    const auto compiledRules = compileRules(rules_);

    // Build views and dispositions once, parallel to the checked BFS order.
    std::vector<NodeView> views;
    views.reserve(reachable.size());
    for (const auto id : reachable) {
        const auto &node = scene.nodes.at(id);
        std::string_view matName, volumeName;
        if (auto lvIt = scene.logVols.find(node.logVolId); lvIt != scene.logVols.end()) {
            volumeName = lvIt->second.name;
            if (auto matIt = scene.materials.find(lvIt->second.materialId);
                matIt != scene.materials.end()) {
                matName = matIt->second.name;
            }
        }
        NodeView view;
        view.name = node.name;
        view.path = node.originalPath;
        view.materialName = matName;
        view.volumeName = volumeName;
        view.isLeaf = node.children.empty();
        view.tags = &node.tags;
        views.push_back(view);
    }
    std::vector<config::SelectionAction> disposition(views.size(), config::SelectionAction::KeepIf);

    // Apply rules in declaration order so the last matching rule wins.
    for (const auto &cr : compiledRules) {
        for (std::size_t i = 0; i < views.size(); ++i) {
            const auto &view = views.at(i);
            if (cr.scopePred.has_value() && !(*cr.scopePred)(view)) {
                continue;
            }
            if (cr.pred(view)) {
                disposition.at(i) = cr.action;
            }
        }
    }

    // Parents precede their children, so a forced drop propagates in one pass.
    // When hoisting, prune() resolves the orphan instead.
    for (std::size_t i = 0; i < views.size(); ++i) {
        const auto id = reachable[i];
        const auto &node = scene.nodes.at(id);
        if (disposition.at(i) == config::SelectionAction::DropIf) {
            result.dropped.insert(id);
        } else if (!hoistOrphans_ && node.parentId && result.dropped.contains(*node.parentId)) {
            result.diags.warn(codes::kWarnSelectionOrphan,
                              std::format("node '{}' kept but parent '{}' dropped -- forcing drop",
                                          node.name, scene.nodes.at(*node.parentId).name),
                              node.name);
            result.dropped.insert(id);
        } else {
            result.kept.insert(id);
        }
    }

    return result;
}

SelectionResult SelectionEngine::dryRun(const ir::expanded::Scene &scene) const {
    return evaluate(scene, ir::checkedReachableNodes(scene));
}

DiagnosticList SelectionEngine::prune(ir::expanded::Scene &scene) const {
    const auto reachable = ir::checkedReachableNodes(scene);
    auto selResult = evaluate(scene, reachable);

    if (hoistOrphans_ && !selResult.dropped.empty()) {
        selResult.dropped.erase(scene.rootId);
        selResult.kept.insert(scene.rootId);

        // Record each dropped node's nearest kept ancestor once. Since the
        // order was checked before mutation, the parent's target is known.
        ankerl::unordered_dense::map<ir::expanded::NodeId, ir::expanded::NodeId> targets;
        targets.reserve(selResult.dropped.size());
        for (const auto id : reachable) {
            auto &node = scene.nodes.at(id);
            if (!node.parentId) {
                continue;
            }
            const auto parent = *node.parentId;
            const auto target = targets.find(parent);
            const auto newParent = target == targets.end() ? parent : target->second;
            if (selResult.dropped.contains(id)) {
                targets.emplace(id, newParent);
                continue;
            }
            if (newParent == parent) {
                continue;
            }

            // Rebase localTransform to the new parent's world frame.
            const glm::dmat4 &worldParent = scene.nodes.at(newParent).worldTransform;
            node.localTransform = glm::affineInverse(worldParent) * node.worldTransform;
            node.parentId = newParent;
            // Register with the new parent; the old parent will be pruned away.
            scene.nodes.at(newParent).children.push_back(id);
        }
    }

    // Root-dropped guard. Fatal rather than reported: `prune` promises the
    // scene with the rules applied, and the scene it would hand back is the one
    // with the rules *not* applied — a result that contradicts the call. The
    // caller's own scene is left untouched, since nothing has been removed yet.
    if (selResult.dropped.contains(scene.rootId)) {
        throw Error{codes::kFatalSelectionRootDropped,
                    "root node is in the dropped set; pruning is a no-op",
                    scene.nodes.at(scene.rootId).name, selResult.diags};
    }

    // 1. Remove dropped nodes.
    for (const auto &id : selResult.dropped) {
        scene.nodes.erase(id);
    }

    // 2. Remove dropped IDs from surviving parents' children lists.
    for (auto &[id, node] : scene.nodes) {
        std::erase_if(node.children, [&](ir::expanded::NodeId childId) {
            return selResult.dropped.contains(childId);
        });
    }

    // 3. Garbage-collect unreferenced logVols. Logical volumes can carry source-level
    // daughter prototypes even when the corresponding placement nodes were pruned/hoisted,
    // so keep the transitive daughter logVol closure for every surviving node logVol.
    std::unordered_set<ir::semantic::LogVolId> referencedLogVols;
    for (const auto &[id, node] : scene.nodes) {
        if (!referencedLogVols.insert(node.logVolId).second) {
            continue;
        }
        std::queue<ir::semantic::LogVolId> q;
        q.push(node.logVolId);
        while (!q.empty()) {
            const auto lvId = q.front();
            q.pop();
            if (!scene.logVols.contains(lvId)) {
                continue;
            }
            for (const auto &daughter : scene.logVols.at(lvId).daughters) {
                if (referencedLogVols.insert(daughter.logVolId).second) {
                    q.push(daughter.logVolId);
                }
            }
        }
    }
    std::erase_if(scene.logVols,
                  [&](const auto &kv) { return !referencedLogVols.contains(kv.first); });

    // 4. Garbage-collect shapes (transitive: follow boolean operand references).
    std::unordered_set<ir::semantic::ShapeId> rootShapes;
    for (const auto &[id, lv] : scene.logVols) {
        rootShapes.insert(lv.shapeId);
    }
    const auto referencedShapes = collectReferencedShapes(scene, rootShapes);
    std::erase_if(scene.shapes,
                  [&](const auto &kv) { return !referencedShapes.contains(kv.first); });

    // 5. Garbage-collect unreferenced materials.
    std::unordered_set<ir::semantic::MaterialId> referencedMaterials;
    for (const auto &[id, lv] : scene.logVols) {
        referencedMaterials.insert(lv.materialId);
    }
    std::erase_if(scene.materials,
                  [&](const auto &kv) { return !referencedMaterials.contains(kv.first); });

    return selResult.diags;
}

} // namespace nodehammer::selection
