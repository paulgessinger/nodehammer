#include <viewer/event_outlines.hpp>

#include <event/event_data.hpp>
#include <viewer/event_inspector.hpp>

#include <algorithm>
#include <format>
#include <limits>
#include <optional>
#include <utility>

namespace nodehammer::viewer {

std::optional<float> eventDetectorScale(const EventScene &event, const ir::semantic::Scene &scene) {
    if (event.valid() && scene.detector && !scene.detector->revision.empty() &&
        event.detectorRevision() == scene.detector->revision) {
        return static_cast<float>(scene.detector->worldUnitsPerMillimeter);
    }
    return std::nullopt;
}

bool matchEventDetector(const EventScene &event, const ir::semantic::Scene &scene,
                        const EventDetector *demo, std::uint64_t geometry_hash, float world_scale,
                        std::string &note) {
    note.clear();
    if (demo) {
        if (!demo->matches(geometry_hash, world_scale)) {
            note = "Sensor outlines need the bundled odd.nhb.zst and cm units.";
        }
    } else if (!scene.detector || scene.detector->revision.empty()) {
        note = "No detector catalog in this geometry.";
    } else if (const auto revision = event.valid() ? event.detectorRevision() : std::nullopt;
               !revision) {
        note = "Event has no detector revision.";
    } else if (*revision != scene.detector->revision) {
        note = "Event and detector revisions differ.";
    } else if (static_cast<float>(scene.detector->worldUnitsPerMillimeter) != world_scale) {
        note = std::format("Sensor outlines require {} detector units per mm.",
                           scene.detector->worldUnitsPerMillimeter);
    }
    return note.empty();
}

ir::semantic::ElementCatalog eventCatalog(std::shared_ptr<const ir::semantic::Scene> scene,
                                          const EventDetector *demo) {
    if (demo) {
        return ir::semantic::ElementCatalog{std::move(scene), demo->bindings};
    }
    return ir::semantic::ElementCatalog{std::move(scene)};
}

EventOutlines::EventOutlines(ir::semantic::ElementCatalog catalog) : catalog_(std::move(catalog)) {}

void EventOutlines::prepare(const EventRenderData &data) {
    prepared_ = data.source;
    placements_.clear();
    targets_.clear();
    unresolved_ = 0;
    min_ = glm::vec3{std::numeric_limits<float>::max()};
    max_ = -min_;
    if (!data.source.valid() || !data.has_elements) {
        return;
    }
    // Resolve each distinct key once, then coalesce aliases on the same
    // physical placement. A missing key or empty solid stays unresolved.
    std::map<std::pair<std::string_view, std::uint64_t>, std::optional<std::size_t>> keys;
    const auto resolve = [&](const DetectorElementKey &key) -> std::optional<std::size_t> {
        const auto p = catalog_.resolve(key);
        if (!p) {
            return {};
        }
        if (auto it = placements_.find(p->ordinal); it != placements_.end()) {
            return it->second;
        }
        auto mesh = mesh_indices_.find(p->shape);
        if (mesh == mesh_indices_.end()) {
            const auto index = meshes_.size();
            meshes_.push_back(makeOutlineMesh(catalog_.scene(), p->shape));
            mesh = mesh_indices_.emplace(p->shape, index).first;
        }
        const auto &edges = meshes_.at(mesh->second).edges;
        if (edges.empty()) {
            return {};
        }
        const glm::mat4 world{p->world};
        auto lo = glm::vec3{std::numeric_limits<float>::max()};
        auto hi = -lo;
        for (const auto &edge : edges) {
            for (const auto &corner : {edge.a, edge.b}) {
                const glm::vec3 point{world * glm::vec4{corner, 1.f}};
                if (!glm::all(glm::lessThan(glm::abs(point), glm::vec3{1.e18f}))) {
                    return {};
                }
                lo = glm::min(point, lo);
                hi = glm::max(point, hi);
            }
        }
        min_ = glm::min(lo, min_);
        max_ = glm::max(hi, max_);
        const auto index = targets_.size();
        targets_.push_back({{world, mesh->second, false}, {lo, hi}, {}});
        placements_.emplace(p->ordinal, index);
        return index;
    };
    const auto add = [&](const std::optional<DetectorElementKey> &key, EventSelection contributor) {
        if (!key) {
            return;
        }
        const auto [it, inserted] = keys.try_emplace({key->readout, key->id});
        if (inserted) {
            it->second = resolve(*key);
            if (!it->second) {
                ++unresolved_;
            }
        }
        if (it->second) {
            auto &rows = targets_.at(*it->second).contributors;
            if (rows.empty() || rows.back() != contributor) {
                rows.push_back(contributor);
            }
        }
    };
    const auto &event = detail::EventAccess::get(data.source);
    for (std::size_t i = 0; i < data.layers.size(); ++i) {
        const auto &layer = data.layers[i];
        const auto collect = [&](const auto &rows) {
            for (std::size_t j = 0; j < rows.size(); ++j) {
                add(rows[j].element, {i, j});
            }
        };
        if (layer.kind == EventKind::Hit) {
            collect(event.hits.at(layer.collection).rows);
        } else if (layer.kind == EventKind::Cell) {
            collect(event.caloCells.at(layer.collection).rows);
        } else if (layer.kind == EventKind::Track) {
            const auto &tracks = event.tracks.at(layer.collection).rows;
            for (std::size_t j = 0; j < tracks.size(); ++j) {
                if (tracks[j].states) {
                    for (const auto &state : *tracks[j].states) {
                        add(state.element, {i, j});
                    }
                }
            }
        }
    }
}

std::span<const EventSelection> EventOutlines::contributors(std::uint64_t ordinal) const {
    if (const auto it = placements_.find(ordinal); it != placements_.end()) {
        return targets_.at(it->second).contributors;
    }
    return {};
}

const EventLayer *EventOutlines::linkedLayer(const EventRenderData &data,
                                             EventSelection row) const {
    if (placements_.empty() || !data.source.valid() || !prepared_.valid() ||
        &detail::EventAccess::get(data.source) != &detail::EventAccess::get(prepared_) ||
        row.layer >= data.layers.size()) {
        return nullptr;
    }
    const auto &layer = data.layers.at(row.layer);
    return row.row < layer.rows ? &layer : nullptr;
}

std::optional<std::uint64_t>
EventOutlines::ordinalFor(const std::optional<DetectorElementKey> &key) const {
    if (key) {
        const auto p = catalog_.resolve(*key);
        if (p && placements_.contains(p->ordinal)) {
            return p->ordinal;
        }
    }
    return {};
}

std::optional<std::uint64_t> EventOutlines::placement(const EventRenderData &data,
                                                      EventSelection row, std::size_t state) const {
    const auto *layer = linkedLayer(data, row);
    if (!layer) {
        return {};
    }
    const auto &event = detail::EventAccess::get(data.source);
    const auto index = layer->collection;
    if (layer->kind == EventKind::Hit) {
        return ordinalFor(event.hits.at(index).rows.at(row.row).element);
    }
    if (layer->kind == EventKind::Cell) {
        return ordinalFor(event.caloCells.at(index).rows.at(row.row).element);
    }
    if (layer->kind == EventKind::Track) {
        const auto &states = event.tracks.at(index).rows.at(row.row).states;
        if (states && state < states->size()) {
            return ordinalFor(states->at(state).element);
        }
    }
    return {};
}

std::optional<std::size_t> EventOutlines::stateAt(const EventRenderData &data, EventSelection row,
                                                  std::uint64_t ordinal) const {
    const auto *layer = linkedLayer(data, row);
    if (!layer || layer->kind != EventKind::Track || !placements_.contains(ordinal)) {
        return {};
    }
    const auto &event = detail::EventAccess::get(data.source);
    const auto &states = event.tracks.at(layer->collection).rows.at(row.row).states;
    if (states) {
        for (std::size_t i = 0; i < states->size(); ++i) {
            if (ordinalFor(states->at(i).element) == ordinal) {
                return i;
            }
        }
    }
    return {};
}

template <class Visit>
void EventOutlines::visitVisible(const EventRenderData &data, Visit visit) const {
    if (targets_.empty()) {
        return;
    }
    const auto selected = selectedEventRows(data, true);
    for (const auto &target : targets_) {
        auto instance = target.instance;
        bool shown = false;
        for (const auto &row : target.contributors) {
            if (data.rowVisibility(row.layer) == EventVisibility::Selected &&
                !selected.contains({row.layer, row.row})) {
                continue;
            }
            if (eventRowVisible(data, row)) {
                shown = true;
                if (selected.empty() || selected.contains({row.layer, row.row})) {
                    instance.selected = !selected.empty();
                    break;
                }
            }
        }
        if (shown) {
            visit(instance, target.bounds);
        }
    }
}

std::vector<OutlineInstance> EventOutlines::visible(const EventRenderData &data) const {
    std::vector<OutlineInstance> result;
    visitVisible(data, [&](const auto &instance, const auto &) { result.push_back(instance); });
    return result;
}

namespace {
void includeBounds(std::optional<EventBounds> &bounds, const EventBounds &other) {
    if (bounds) {
        bounds->min = glm::min(bounds->min, other.min);
        bounds->max = glm::max(bounds->max, other.max);
    } else {
        bounds = other;
    }
}
} // namespace

std::optional<EventBounds> EventOutlines::visibleBounds(const EventRenderData &data) const {
    std::optional<EventBounds> bounds;
    visitVisible(data, [&](const auto &, const auto &box) { includeBounds(bounds, box); });
    return bounds;
}

std::optional<EventBounds> eventFrameBounds(const EventRenderData &data,
                                            const EventOutlines *outlines) {
    auto bounds = data.visibleLayerBounds();
    if (outlines) {
        if (const auto sensors = outlines->visibleBounds(data)) {
            includeBounds(bounds, *sensors);
        }
    }
    // Preserve a useful reset pose if every collection is switched off.
    if (!bounds) {
        if (data.instance_count) {
            bounds = EventBounds{data.min, data.max};
        }
        if (outlines && outlines->size()) {
            includeBounds(bounds, {outlines->min(), outlines->max()});
        }
    }
    return bounds;
}

} // namespace nodehammer::viewer
