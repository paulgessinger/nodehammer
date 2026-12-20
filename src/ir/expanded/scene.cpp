#include <algorithm>
#include <ir/expanded/scene.hpp>
#include <ir/node_tree.hpp>
namespace nodehammer::ir::expanded {
void Scene::reseedIdCounters() {
    semantic::GeometryCatalogs::reseedIdCounters();
    for (const auto &[id, node] : nodes) {
        (void)node;
        nextNodeId_ = std::max(nextNodeId_, id.value + 1);
    }
}
void Scene::computeWorldTransforms() {
    for (const auto id : checkedReachableNodes(*this)) {
        auto &node = nodes.at(id);
        node.worldTransform = node.parentId
                                  ? nodes.at(*node.parentId).worldTransform * node.localTransform
                                  : node.localTransform;
    }
}

void Scene::computeOriginalPaths() {
    for (const auto id : checkedReachableNodes(*this)) {
        auto &node = nodes.at(id);
        node.originalPath = node.parentId ? nodes.at(*node.parentId).originalPath + "/" + node.name
                                          : "/" + node.name;
    }
}

std::size_t Scene::deduplicateLogVols() {
    const auto remap = deduplicateVolumeDefinitions();
    for (auto &[id, node] : nodes) {
        (void)id;
        if (auto it = remap.find(node.logVolId); it != remap.end())
            node.logVolId = it->second;
    }
    return remap.size();
}
} // namespace nodehammer::ir::expanded
