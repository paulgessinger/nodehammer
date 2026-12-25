#include <viewer/event_outlines.hpp>

#include <event/event_data.hpp>
#include <viewer/event_inspector.hpp>

#include <algorithm>
#include <format>
#include <limits>
#include <optional>
#include <set>
#include <utility>

namespace nodehammer::viewer {
namespace {

// Only a selected parent needs its links followed. A link never makes a
// filtered child visible. Unresolved subset markers have no source row.
using Rows = std::set<std::pair<std::size_t, std::size_t>>;
Rows selectedRows(const EventRenderData &data) {
    Rows rows;
    if (!data.selection) {
        return rows;
    }
    const auto [index, row] = *data.selection;
    const auto &parent = data.layers.at(index);
    rows.emplace(index, row);
    const auto add = [&](EventKind kind, const auto &ref) {
        if (ref.unresolvedCollectionId) {
            return;
        }
        for (std::size_t i = 0; i < data.layers.size(); ++i) {
            const auto &layer = data.layers[i];
            if (layer.kind == kind && layer.name == ref.collection && ref.row < layer.rows) {
                rows.emplace(i, ref.row);
                break;
            }
        }
    };
    const auto &event = detail::EventAccess::get(data.source);
    if (parent.kind == EventKind::Track) {
        const auto &track = event.tracks.at(parent.collection).rows.at(row);
        if (track.hits) {
            for (const auto &ref : *track.hits) {
                add(EventKind::Hit, ref);
            }
        }
        if (track.states) {
            for (const auto &state : *track.states) {
                if (state.hit) {
                    add(EventKind::Hit, *state.hit);
                }
            }
        }
    } else if (parent.kind == EventKind::Cluster) {
        const auto &cluster = event.caloClusters.at(parent.collection).rows.at(row);
        if (cluster.hits) {
            for (const auto &ref : *cluster.hits) {
                add(EventKind::Cell, ref);
            }
        }
    }
    return rows;
}

} // namespace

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
    std::map<std::uint64_t, std::size_t> placements;
    const auto resolve = [&](const DetectorElementKey &key) -> std::optional<std::size_t> {
        const auto p = catalog_.resolve(key);
        if (!p) {
            return {};
        }
        if (auto it = placements.find(p->ordinal); it != placements.end()) {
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
        placements.emplace(p->ordinal, index);
        targets_.push_back({{world, mesh->second, false}, {}});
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

std::vector<OutlineInstance> EventOutlines::visible(const EventRenderData &data) const {
    std::vector<OutlineInstance> result;
    if (targets_.empty()) {
        return result;
    }
    const auto selected = selectedRows(data);
    for (const auto &target : targets_) {
        auto instance = target.instance;
        bool shown = false;
        for (const auto &row : target.contributors) {
            if (eventRowVisible(data, row)) {
                shown = true;
                if (selected.empty() || selected.contains({row.layer, row.row})) {
                    instance.selected = !selected.empty();
                    break;
                }
            }
        }
        if (shown) {
            result.push_back(instance);
        }
    }
    return result;
}

} // namespace nodehammer::viewer
