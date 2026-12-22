#pragma once

#include <ankerl/unordered_dense.h>
#include <diagnostic_codes.hpp>
#include <diagnostics.hpp>

#include <cstddef>
#include <format>
#include <vector>

namespace nodehammer::ir {

// Only physical nodes form a tree. Logical volumes, shapes and mesh assets can
// be shared freely. Check each edge before enqueuing it, so even malformed
// inputs need at most one queue entry per node and no recursive calls.
template <typename Scene> auto checkedReachableNodes(const Scene &scene) {
    using NodeId = decltype(scene.rootId);
    std::vector<NodeId> order;
    if (scene.nodes.empty() && scene.rootId.value == 0) {
        return order;
    }
    const auto root = scene.nodes.find(scene.rootId);
    if (root == scene.nodes.end() || root->second.parentId) {
        throw Error{codes::kFatalInvalidNodeTree,
                    std::format("root node {} is missing or has a parent", scene.rootId.value)};
    }

    ankerl::unordered_dense::set<NodeId> seen;
    seen.reserve(scene.nodes.size());
    order.reserve(scene.nodes.size());
    seen.insert(scene.rootId);
    order.push_back(scene.rootId);
    for (std::size_t i = 0; i < order.size(); ++i) {
        const auto id = order.at(i);
        const auto &node = scene.nodes.at(id);
        if (node.id != id) {
            throw Error{codes::kFatalInvalidNodeTree,
                        std::format("node {} stored under key {}", node.id.value, id.value)};
        }
        for (const auto childId : node.children) {
            const auto child = scene.nodes.find(childId);
            if (child == scene.nodes.end()) {
                throw Error{
                    codes::kFatalInvalidNodeTree,
                    std::format("node {} references missing child {}", id.value, childId.value)};
            }
            if (!seen.insert(childId).second) {
                throw Error{codes::kFatalInvalidNodeTree,
                            std::format("cycle or repeated child at node {}", childId.value)};
            }
            if (child->second.parentId != id) {
                throw Error{codes::kFatalInvalidNodeTree,
                            std::format("parent of node {} disagrees with child list of node {}",
                                        childId.value, id.value)};
            }
            order.push_back(childId);
        }
    }
    return order;
}

// Selection intentionally ignores unreachable nodes. At ingest, any such
// component (including a closed cycle with consistent parent links) is invalid.
template <typename Scene> void validateNodeTree(const Scene &scene) {
    const auto order = checkedReachableNodes(scene);
    if (order.size() != scene.nodes.size()) {
        throw Error{codes::kFatalInvalidNodeTree,
                    std::format("node tree is disconnected: root {} reaches {} of {} nodes",
                                scene.rootId.value, order.size(), scene.nodes.size())};
    }
}

} // namespace nodehammer::ir
