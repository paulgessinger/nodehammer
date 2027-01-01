#include "detector_tree.hpp"

#include <algorithm>
#include <cctype>

namespace nodehammer::viewer {
namespace {
bool matches(std::string_view value, std::string_view text) {
    return std::search(value.begin(), value.end(), text.begin(), text.end(),
                       [](unsigned char a, unsigned char b) {
                           return std::tolower(a) == std::tolower(b);
                       }) != value.end();
}
} // namespace

DetectorTree::DetectorTree(std::shared_ptr<const ir::render::Scene> rendered,
                           std::shared_ptr<const ir::semantic::Scene> source)
    : rendered_(std::move(rendered)), source_(std::move(source)) {
    if (!rendered_ || rendered_->nodes.empty()) {
        return;
    }
    const auto &nodes = rendered_->nodes;
    if (source_ && std::ranges::all_of(
                       nodes, [](const auto &it) { return it.second.sourceOrdinal.has_value(); })) {
        buildSource();
    } else {
        // App::setScene and older render files can have no semantic source.
        // Never interpret a post-selection semanticNodeId as a source ordinal.
        source_.reset();
        buildRender();
    }
    recount();
    collapseAll();
}

void DetectorTree::buildSource() {
    nodes_ = std::make_unique<tessellation::OccurrenceNodes>(*source_);
    if (!nodes_->size()) {
        return;
    }
    const auto &tree = nodes_->tree();
    struct Target {
        std::uint64_t ordinal;
        bool merged, contributors{};
    };
    std::vector<Target> targets;
    for (const auto &[id, node] : rendered_->nodes) {
        if (node.meshBindings.empty()) {
            continue;
        }
        targets.push_back(
            {*node.sourceOrdinal, node.mergedDescendants, !node.mergedOrdinals.empty()});
        for (auto child : node.mergedOrdinals) {
            targets.push_back({child, false});
        }
    }
    if (targets.empty()) {
        return;
    }
    std::ranges::sort(targets, {}, &Target::ordinal);
    std::vector<std::uint64_t> catalog;
    if (source_->detector) {
        for (const auto &[name, entries] : source_->detector->readouts) {
            for (const auto &entry : entries) {
                catalog.push_back(entry.ordinal);
            }
        }
    }
    std::ranges::sort(catalog);
    auto sensor = catalog.begin();
    // A compact row per retained placement. Skip unrepresented subtrees in
    // constant time, even when the source has billions of physical copies.
    rows_.reserve(targets.size() + catalog.size());
    struct Frame {
        ir::semantic::LogVolId volume;
        std::size_t row, next, owner;
    };
    std::vector<Frame> stack;
    ir::semantic::OccurrenceId path;
    std::uint64_t ordinal = 0;
    auto target = targets.begin();
    const auto visit = [&](const ir::semantic::DaughterPlacement &placement,
                           std::optional<ir::semantic::PlacementKey> key) {
        const auto volume = placement.logVolId;
        const auto owner = stack.empty() ? none : stack.back().owner;
        const auto end = ordinal + nodes_->subtreeSize(volume);
        const bool retained = target != targets.end() && target->ordinal < end;
        if (!retained && owner == none) {
            ordinal = end;
            return false;
        }
        while (sensor != catalog.end() && *sensor < ordinal) {
            ++sensor;
        }
        const auto name = tree.displayNameFor(path, placement.name);
        const auto &tags = tree.tagsFor(path, volume, key);
        const auto flag = tags.find("sensitive");
        const bool sensitive = flag == tags.end() ? sensor != catalog.end() && *sensor == ordinal
                                                  : flag->second == "true" || flag->second == "1";
        // Gas inside a rendered tube may have been filtered out. Keep tagged
        // children and follow catalog paths through omitted intermediate volumes.
        if (!retained && !sensitive && (sensor == catalog.end() || *sensor >= end)) {
            ordinal = end;
            return false;
        }
        const bool drawn = retained && target->ordinal == ordinal;
        if (sensitive && owner != none) {
            merged_sensors_[rows_.at(owner).ordinal].push_back(ordinal);
        }
        has_sensitive_ |= sensitive && (drawn || owner != none);
        bool merged = false;
        bool contributors = false;
        // Several render nodes can refer to one physical placement (split wires).
        while (target != targets.end() && target->ordinal == ordinal) {
            merged |= target->merged;
            contributors |= target->contributors;
            ++target;
        }
        const auto parent = stack.empty() ? none : stack.back().row;
        const auto index = rows_.size();
        rows_.push_back({.name = name,
                         .ordinal = ordinal,
                         .parent = parent,
                         .owner = owner,
                         .sensitive = sensitive,
                         .merged = merged,
                         .drawable = drawn});
        ++ordinal;
        stack.push_back({volume, index, 0, contributors ? index : owner});
        return true;
    };
    visit(source_->root, {});
    while (!stack.empty()) {
        auto &frame = stack.back();
        const auto &children = source_->logVols.at(frame.volume).daughters;
        if (frame.next == children.size() || (target == targets.end() && frame.owner == none)) {
            rows_.at(frame.row).end = rows_.size();
            stack.pop_back();
            if (!path.empty()) {
                path.pop_back();
            }
            continue;
        }
        const auto i = frame.next++;
        path.push_back(i);
        if (!visit(children.at(i), ir::semantic::PlacementKey{frame.volume, i})) {
            path.pop_back();
        }
    }
}

void DetectorTree::buildRender() {
    struct Frame {
        ir::render::NodeId id;
        std::size_t parent;
        bool close{};
    };
    std::vector<Frame> stack{{rendered_->rootId, none}};
    while (!stack.empty()) {
        const auto [id, parent, close] = stack.back();
        stack.pop_back();
        if (close) {
            rows_.at(parent).end = rows_.size();
            continue;
        }
        const auto node = rendered_->nodes.find(id);
        const auto index = rows_.size();
        if (node == rendered_->nodes.end() || !fallback_.emplace(id, index).second) {
            continue;
        }
        const auto &n = node->second;
        rows_.push_back({.name = n.name,
                         .ordinal = index,
                         .parent = parent,
                         .merged = n.mergedDescendants,
                         .drawable = !n.meshBindings.empty()});
        stack.push_back({id, index, true});
        for (auto it = n.children.rbegin(); it != n.children.rend(); ++it) {
            stack.push_back({*it, index});
        }
    }
}

std::size_t DetectorTree::find(std::uint64_t ordinal) const {
    const auto it = std::ranges::lower_bound(rows_, ordinal, {}, &Row::ordinal);
    return it != rows_.end() && it->ordinal == ordinal
               ? static_cast<std::size_t>(it - rows_.begin())
               : none;
}

std::size_t DetectorTree::find(const ir::render::Node &node) const {
    if (source_) {
        return node.sourceOrdinal ? find(*node.sourceOrdinal) : none;
    }
    const auto it = fallback_.find(node.id);
    return it != fallback_.end() ? it->second : none;
}

bool DetectorTree::sensitive(std::uint64_t ordinal) const {
    const auto i = find(ordinal);
    return i != none && rows_.at(i).sensitive;
}

std::span<const std::uint64_t> DetectorTree::mergedSensors(std::uint64_t owner) const {
    const auto it = merged_sensors_.find(owner);
    if (it == merged_sensors_.end()) {
        return {};
    }
    return it->second;
}

bool DetectorTree::hidden(const ir::render::Node &node) const {
    const auto i = find(node);
    return i != none && rows_.at(i).hidden;
}

bool DetectorTree::highlighted(const ir::render::Node &node) const {
    if (selection_ == none) {
        return false;
    }
    const auto i = find(node);
    const auto owner = rows_.at(selection_).owner;
    if (owner != none && !hasOutline()) {
        return i == owner;
    }
    return selection_ <= i && i < rows_.at(selection_).end;
}

void DetectorTree::recount() {
    for (auto &row : rows_) {
        if (row.owner != none) {
            row.hidden = rows_.at(row.owner).hidden;
        }
        row.total = row.drawable && row.owner == none ? 1 : 0;
        row.visible = row.hidden ? 0 : row.total;
    }
    for (auto it = rows_.rbegin(); it != rows_.rend(); ++it) {
        if (it->parent != none) {
            auto &parent = rows_.at(it->parent);
            parent.total += it->total;
            parent.visible += it->visible;
        }
    }
}

void DetectorTree::toggle(std::size_t index) {
    const auto &row = rows_.at(index);
    if (!row.total) {
        return;
    }
    const bool hide = row.visible != 0;
    for (auto i = index; i < row.end; ++i) {
        rows_.at(i).hidden = hide;
    }
    recount();
}

void DetectorTree::isolate(std::size_t index) {
    const auto &row = rows_.at(index);
    if (!row.total) {
        return;
    }
    for (std::size_t i = 0; i < rows_.size(); ++i) {
        rows_.at(i).hidden = i < index || i >= row.end;
    }
    recount();
}

void DetectorTree::showAll() {
    for (auto &row : rows_) {
        row.hidden = false;
    }
    recount();
}

void DetectorTree::restore(const DetectorTree &previous) {
    if (!source_ || !previous.source_) {
        return;
    }
    // Both trees are in source preorder. A config change can filter, split
    // or merge branches, so render node IDs and row indices are not stable.
    auto old = previous.rows_.begin();
    for (auto &row : rows_) {
        while (old != previous.rows_.end() && old->ordinal < row.ordinal) {
            ++old;
        }
        if (old != previous.rows_.end() && old->ordinal == row.ordinal) {
            row.expanded = old->expanded;
            row.hidden = row.merged && old->total ? !old->visible : old->hidden;
        } else if (row.parent != none) {
            row.hidden = rows_.at(row.parent).hidden;
        }
    }
    dirty_ = true;
    recount();
    select(previous.selection_ == none ? none
                                       : find(previous.rows_.at(previous.selection_).ordinal));
}

void DetectorTree::select(std::size_t index, bool reveal) {
    details_ = {};
    outline = {};
    selection_ = index;
    resetInspector = index != none;
    revealSelection = reveal && index != none;
    if (selection_ == none) {
        return;
    }
    const auto &row = rows_.at(index);
    if (reveal) {
        for (auto i = row.parent; i != none; i = rows_.at(i).parent) {
            rows_.at(i).expanded = true;
        }
        dirty_ = true;
    }
    if (!nodes_) {
        for (auto i = index; i != none; i = rows_.at(i).parent) {
            details_.path = "/" + std::string(rows_.at(i).name) + details_.path;
        }
        return;
    }
    const auto node = nodes_->at(ir::expanded::NodeId{row.ordinal + 1});
    details_ = inspectDetector(*source_, node, row.ordinal);
    const bool mergedSensor = row.owner != none && row.sensitive;
    if (mergedSensor || (row.drawable && (row.owner != none || row.sensitive))) {
        const auto shape = source_->logVols.at(node.logVolId).shapeId;
        outline = makeOutlineMesh(*source_, shape);
        instance = {glm::mat4{node.worldTransform}, 0, true};
    }
}

std::optional<MeshBounds> DetectorTree::bounds() const {
    if (selection_ == none) {
        return {};
    }
    MeshBounds box;
    if (hasOutline()) {
        for (const auto &edge : outline.edges) {
            for (auto p : {edge.a, edge.b}) {
                const glm::vec3 world{instance.world * glm::vec4{p, 1}};
                box.min = glm::min(box.min, world);
                box.max = glm::max(box.max, world);
            }
        }
    } else {
        ankerl::unordered_dense::map<ir::render::MeshAssetId, MeshBounds> local;
        for (const auto &[id, node] : rendered_->nodes) {
            if (node.meshBindings.empty() || !highlighted(node)) {
                continue;
            }
            for (const auto &binding : node.meshBindings) {
                const auto &mesh = rendered_->meshAssets.at(binding.meshId);
                if (mesh.vertices.empty()) {
                    continue;
                }
                auto [it, added] = local.try_emplace(binding.meshId);
                if (added) {
                    it->second = meshBounds(mesh);
                }
                glm::vec3 lo, hi;
                transformAabb(node.worldTransform, it->second.min, it->second.max, lo, hi);
                box.min = glm::min(box.min, lo);
                box.max = glm::max(box.max, hi);
            }
        }
    }
    if (!glm::all(glm::lessThanEqual(box.min, box.max))) {
        return {};
    }
    return box;
}

void DetectorTree::expand(std::size_t index) {
    auto &row = rows_.at(index);
    row.expanded = !row.expanded;
    dirty_ = true;
}

void DetectorTree::collapseAll() {
    for (auto &row : rows_) {
        row.expanded = row.parent == none;
    }
    dirty_ = true;
}

const std::vector<DetectorTree::Line> &DetectorTree::lines(std::string_view search) {
    if (!dirty_ && search == search_) {
        return lines_;
    }
    search_ = search;
    dirty_ = false;
    lines_.clear();
    std::vector<std::size_t> ends;
    for (std::size_t i = 0; i < rows_.size();) {
        const auto &row = rows_.at(i);
        if (search.empty()) {
            while (!ends.empty() && i >= ends.back()) {
                ends.pop_back();
            }
            lines_.push_back({i, ends.size()});
            if (row.expanded && i + 1 < row.end) {
                ends.push_back(row.end);
                ++i;
            } else {
                i = row.end;
            }
        } else {
            if (matches(row.name, search)) {
                lines_.push_back({i, 0});
            }
            ++i;
        }
    }
    return lines_;
}

} // namespace nodehammer::viewer
