#include <viewer/calo_projection.hpp>
#include <viewer/event_render_data.hpp>
#include <viewer/event_track_path.hpp>

#include "event/event_data.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <type_traits>

namespace nodehammer::viewer {
namespace {

using namespace nodehammer::detail;
using Point = glm::dvec3;
constexpr Point kZ{0., 0., 1.};

Point point(const Vec3 &p) { return {p[0], p[1], p[2]}; }

Point unit(Point v) {
    const double scale = std::max({std::abs(v.x), std::abs(v.y), std::abs(v.z)});
    return scale > 0 ? glm::normalize(v / scale) : kZ;
}

Point direction(const EventDirection &d) {
    const double phi = d.phi.value();
    if (d.theta) {
        const double r = std::sin(*d.theta);
        return {r * std::cos(phi), r * std::sin(phi), std::cos(*d.theta)};
    }
    const double eta = d.eta.value();
    const double r = 1. / std::cosh(eta);
    return {r * std::cos(phi), r * std::sin(phi), std::tanh(eta)};
}

// Rotate +Z to the supplied normal along the shortest arc. The -Z pole
// uses a half-turn about Y, as specified by CaloPlane.
glm::dmat3 basis(Point n) {
    const double r = std::hypot(n.x, n.y);
    if (r == 0.) {
        const double sign = n.z < 0. ? -1. : 1.;
        return {{sign, 0., 0.}, {0., 1., 0.}, {0., 0., sign}};
    }
    const double x = n.x / r, y = n.y / r;
    const double xy = x * y * (n.z - 1.);
    return {{y * y + n.z * x * x, xy, -n.x}, {xy, x * x + n.z * y * y, -n.y}, n};
}

double nominalDistance(Point n, const EventDisplayOptions &opt) {
    const double r = std::hypot(n.x, n.y);
    const double barrel = r > 0. ? opt.barrel_radius / r : std::numeric_limits<double>::infinity();
    const double endcap =
        n.z != 0. ? opt.endcap_z / std::abs(n.z) : std::numeric_limits<double>::infinity();
    return std::min(barrel, endcap);
}

// A producer's placement takes precedence. A missing surface only affects
// this ray, which still gets a tower on the nominal barrel or endcap.
Point project(Point n, const CaloDisplay &display, const EventDisplayOptions &opt,
              EventRenderData &data) {
    if (display.z && n.z != 0.) {
        return n * (*display.z / n.z);
    }
    if (display.radius) {
        return n * *display.radius;
    }
    if (opt.projection && opt.calo.use_detector && !data.projection_mismatch) {
        const auto depth = opt.projection->distance(n);
        if (depth && *depth > 0. && *depth < 1.e18) {
            ++data.surface_towers;
            return n * (*depth / opt.world_scale);
        }
    }
    ++data.fallback_towers;
    return n * nominalDistance(n, opt);
}

// A fixed reference energy keeps lengths comparable across events. Both
// asinh and log1p approach the linear scale at low energy.
double towerLength(const CaloStyle &style, double energy, Point ray, double side) {
    constexpr double reference = 10.; // GeV
    double x = std::abs(energy) / reference;
    if (style.quantity == CaloQuantity::TransverseEnergy) {
        x *= std::hypot(ray.x, ray.y);
    }
    switch (style.scale) {
    case CaloScale::Linear:
        break;
    case CaloScale::SquareRoot:
        x = std::sqrt(x);
        break;
    case CaloScale::Logarithmic:
        x = std::log1p(x);
        break;
    case CaloScale::Asinh:
        x = std::asinh(x);
        break;
    }
    const double length = reference * style.length_per_gev * x;
    return std::min<double>(style.max_length, std::max(side, length));
}

TrackDisplay trackDisplay(const EventTrack &track, TrackPathKind path) {
    double charge = track.charge.value_or(0.);
    double p = track.momentum.value_or(0.);
    if (const auto *fit = std::get_if<PhoenixTrackParameters>(&track.reference);
        fit && fit->qOverP != 0.) {
        // A signed inverse rigidity is useful for color even without a
        // declared pivot. Assume unit charge only when its magnitude is absent.
        charge = track.charge.value_or(std::copysign(1., fit->qOverP));
        if (!track.momentum) {
            p = std::abs(charge / fit->qOverP);
        }
    }
    const auto estimate = [&](const auto &parameters) {
        if (const auto *global = std::get_if<TrackParameters>(&parameters);
            global && global->momentum) {
            const auto &[x, y, z] = *global->momentum;
            p = std::hypot(x, y, z);
        }
    };
    if (!(p > 0.)) {
        estimate(track.reference);
    }
    if (!(p > 0.) && track.states) {
        for (const auto &state : *track.states) {
            estimate(state.parameters);
            if (p > 0.) {
                break;
            }
        }
    }
    return {path,
            charge < 0   ? -1.f
            : charge > 0 ? 1.f
                         : 0.f,
            p > 0. && std::isfinite(p) ? static_cast<float>(std::clamp(std::log10(p), -1., 2.))
                                       : -2.f};
}

struct Builder {
    EventRenderData data;
    const EventDisplayOptions &opt;
    std::size_t row{};

    void add(EventShape shape, Point center, Point size, const glm::dmat3 &axes = glm::dmat3{1.},
             double energy = 0., bool state_marker = false) {
        // A finite measurement may still be outside the float GPU domain.
        // Keep its source row but never let it corrupt the camera bounds.
        if (!(size.x > 0. && size.y > 0. && size.z > 0.)) {
            return;
        }
        center *= opt.world_scale;
        size *= opt.world_scale;
        // Leave headroom for squared lengths in the camera and picker.
        constexpr double limit = 1.e18;
        if (!glm::all(glm::lessThan(glm::abs(center) + size, Point{limit})) ||
            !glm::all(glm::greaterThan(size, Point{std::numeric_limits<float>::min()})) ||
            std::abs(energy) > std::numeric_limits<float>::max()) {
            return;
        }
        const glm::mat4 transform{glm::vec4(axes[0] * size.x, 0.), glm::vec4(axes[1] * size.y, 0.),
                                  glm::vec4(axes[2] * size.z, 0.), glm::vec4(center, 1.)};
        const glm::vec3 half = 0.5f * glm::vec3(glm::abs(transform[0]) + glm::abs(transform[1]) +
                                                glm::abs(transform[2]));
        const glm::vec3 mid{transform[3]};
        auto &layer = data.layers.back();
        if (layer.batches.empty()) {
            layer.bounds = {mid - half, mid + half};
        } else {
            layer.bounds.min = glm::min(layer.bounds.min, mid - half);
            layer.bounds.max = glm::max(layer.bounds.max, mid + half);
        }
        ++data.instance_count;
        auto &batches = layer.batches;
        auto it = std::find_if(batches.begin(), batches.end(), [&](const auto &b) {
            return b.shape == shape && b.state_markers == state_marker;
        });
        if (it == batches.end()) {
            batches.push_back({shape, {}, state_marker});
            it = batches.end() - 1;
            if (batches.size() == 1) {
                it->instances.reserve(layer.rows);
            }
        }
        it->instances.push_back({transform, row, static_cast<float>(energy)});
    }

    void segment(Point a, Point b, double width) {
        const Point delta = b - a;
        const double length = glm::length(delta);
        if (length > 0.) {
            add(EventShape::Cylinder, (a + b) * 0.5, {width, width, length}, basis(delta / length));
        }
    }

    void draw(const EventHit &hit) {
        data.has_elements |= hit.element.has_value();
        if (const auto *p = std::get_if<Vec3>(&hit.shape)) {
            add(EventShape::Sphere, point(*p), Point{opt.hit_diameter});
        } else if (const auto *circle = std::get_if<EventDriftCircle>(&hit.shape)) {
            const auto center = point(circle->center);
            const auto diameter = 2 * circle->radius;
            if (diameter == 0.) {
                add(EventShape::Sphere, center, Point{0.25});
            } else {
                add(EventShape::Ring, center, {diameter, diameter, diameter * 0.08},
                    basis(unit(point(circle->axis))));
            }
        } else if (const auto *line = std::get_if<EventSegment>(&hit.shape)) {
            segment(point(line->start), point(line->end), opt.hit_diameter * 0.5);
        } else if (const auto *box = std::get_if<EventBox>(&hit.shape)) {
            add(EventShape::Box, point(box->center), point(box->dimensions));
        }
    }

    void draw(const EventVertex &v) {
        add(EventShape::Sphere, point(v.position), Point{opt.vertex_diameter});
    }

    void draw(const EventTrack &track) {
        if (!data.has_elements && track.states) {
            data.has_elements = std::ranges::any_of(
                *track.states, [](const auto &state) { return state.element.has_value(); });
        }
        const auto path =
            trackPath(track, opt.field_z, opt.barrel_radius, opt.endcap_z, opt.all_states);
        data.layers.back().tracks.push_back(trackDisplay(track, path.kind));
        const auto before = data.instance_count;
        for (std::size_t i = 1; i < path.points.size(); ++i) {
            segment(point(path.points[i - 1]), point(path.points[i]), opt.track_diameter);
        }
        // Pathless rows retain their only pick targets in the default view.
        const bool has_path = data.instance_count != before;
        const auto mark = [&](const Vec3 &p, bool state) {
            add(EventShape::Sphere, point(p), Point{opt.track_diameter * 3.5}, glm::dmat3{1.}, 0.,
                state);
        };
        if (track.trajectory.size() == 1) {
            mark(track.trajectory.front(), false);
        }
        const bool measurements = measurementStatesOnly(track, opt.all_states);
        if (!measurements) {
            if (const auto *p = std::get_if<TrackParameters>(&track.reference)) {
                mark(p->position, has_path);
            }
        }
        if (track.states) {
            for (const auto &state : *track.states) {
                if (measurements && !acceptedMeasurement(state.flags)) {
                    continue;
                }
                if (const auto *p = std::get_if<TrackParameters>(&state.parameters)) {
                    mark(p->position, has_path);
                }
            }
        }
    }

    template <typename T> void tower(const T &t, double default_side) {
        if (!t.position && !t.direction.phi) {
            return;
        }
        const Point ray = t.direction.phi ? direction(t.direction) : unit(point(*t.position));
        Point center = t.position ? point(*t.position) : project(ray, t.display, opt, data);
        Point axis = ray;
        if constexpr (std::is_same_v<T, EventCaloCluster>) {
            if (t.intrinsicTheta && t.intrinsicPhi) {
                axis = direction({.phi = t.intrinsicPhi, .theta = t.intrinsicTheta});
            }
        }
        const double side = t.display.side.value_or(default_side);
        if (t.display.length) {
            add(EventShape::Box, center, {side, side, *t.display.length}, basis(axis), t.energy);
            return;
        }
        data.has_scaled_towers = true;
        data.has_projected_towers |= !t.position;
        const double length = towerLength(opt.calo, t.energy, ray, side);
        // Grow from a projected surface, but preserve measured centroids.
        if (!t.position && opt.calo.direction == CaloDirection::Outward) {
            if (glm::dot(axis, center) < 0.) {
                axis = -axis;
            }
            center += axis * (0.5 * length);
        }
        add(EventShape::Box, center, {side, side, length}, basis(axis), t.energy);
    }

    void draw(const EventCaloDeposit &t) {
        data.has_elements |= t.element.has_value();
        tower(t, opt.cell_side);
    }
    void draw(const EventCaloCluster &t) { tower(t, opt.cluster_side); }

    void draw(const EventIrregularCell &cell) {
        // Conservative envelope until the renderer accepts arbitrary cell meshes.
        auto lo = point(cell.corners.front()), hi = lo;
        for (const auto &corner : cell.corners) {
            lo = glm::min(lo, point(corner));
            hi = glm::max(hi, point(corner));
        }
        add(EventShape::Box, (hi + lo) * 0.5, hi - lo, glm::dmat3{1.}, cell.energy.value_or(0.));
    }

    void draw(const EventJet &jet) {
        const Point origin{jet.originX.value_or(0.), jet.originY.value_or(0.),
                           jet.originZ.value_or(0.)};
        const auto axis = direction(jet.direction);
        const double length = nominalDistance(axis, opt) * 0.85;
        add(EventShape::Cone, origin + axis * (0.5 * length),
            {0.18 * length, 0.18 * length, length}, basis(axis), jet.energy.value_or(0.));
    }

    void arrow(Point axis, double start, double length, double shaft_fraction) {
        const double head = std::min(length * 0.4, opt.barrel_radius * 0.08);
        const double shaft = length - head;
        const Point shoulder = axis * (start + shaft);
        segment(axis * start, shoulder, head * shaft_fraction);
        // The cone mesh has its tip at local -Z.
        add(EventShape::Cone, shoulder + axis * (0.5 * head), {head * 0.85, head * 0.85, head},
            basis(-axis));
    }

    void draw(const EventMissingEnergy &met) {
        const double magnitude = std::hypot(met.etx, met.ety);
        if (!(magnitude > 0.)) {
            return;
        }
        // Keep small vectors readable and use the same GeV scale for every event.
        constexpr double reference = 50.;
        const double fraction = 0.1 + 0.9 / (1. + reference / magnitude);
        // A thinner shaft leaves more of the vertex region visible.
        arrow(unit({met.etx, met.ety, 0.}), 0., opt.barrel_radius * fraction, 0.12);
    }

    void draw(const EventParticle &particle) {
        if (!particle.eta || !particle.phi) {
            return;
        }
        // Mark only direction. Neither a vertex nor a trajectory is implied.
        const Point axis = direction({.phi = particle.phi, .eta = particle.eta});
        const double length = 0.2 * std::min(opt.barrel_radius, opt.endcap_z);
        arrow(axis, nominalDistance(axis, opt) - length, length, 0.24);
    }

    // Expose source-only collections to the event tree and inspector. Never
    // walk their rows or manufacture positions during display preparation.
    template <class C> void inspectionLayers(const std::vector<C> &items, EventKind kind) {
        for (std::size_t i = 0; i < items.size(); ++i) {
            auto &layer = data.layers.emplace_back();
            layer.kind = kind;
            layer.collection = i;
            layer.name = items[i].name;
            layer.rows = items[i].rows.size();
            layer.inspect_only = true;
        }
    }

    template <class C>
    void collections(const std::vector<C> &items, EventKind kind, glm::vec3 color) {
        const bool cells = kind == EventKind::Cell || kind == EventKind::PlanarCell ||
                           kind == EventKind::IrregularCell;
        for (std::size_t i = 0; i < items.size(); ++i) {
            const auto &item = items[i];
            auto &layer = data.layers.emplace_back();
            layer.name = item.name;
            layer.kind = kind;
            layer.collection = i;
            layer.color = color;
            layer.has_energy = cells || kind == EventKind::Cluster;
            layer.energy_cut = cells ? opt.cell_cut : 0.f;
            auto append = [&](const auto &rows, auto emit) {
                layer.rows = rows.size();
                for (row = 0; row < rows.size(); ++row) {
                    const auto before = data.instance_count;
                    emit(rows[row]);
                    if (before != data.instance_count) {
                        ++layer.drawable_rows;
                    }
                }
            };
            if constexpr (std::is_same_v<C, EventCaloPlane>) {
                const auto axes = basis(unit(point(item.normal)));
                data.has_scaled_towers |= !item.cells.empty();
                append(item.cells, [&](const auto &cell) {
                    const double side = cell.cellSize;
                    const Point base =
                        axes * Point{cell.position[0], cell.position[1], item.distance};
                    const double length = towerLength(opt.calo, cell.energy, unit(base), side);
                    const Point center = base + axes[2] * (0.5 * length);
                    add(EventShape::Box, center, {side, side, length}, axes, cell.energy);
                });
            } else {
                append(item.rows, [&](const auto &entry) { draw(entry); });
                if constexpr (std::is_same_v<C, EventCollection<EventParticle>> ||
                              std::is_same_v<C, EventCollection<EventMissingEnergy>>) {
                    layer.inspect_only = layer.drawable_rows == 0;
                }
            }
        }
    }
};

} // namespace

std::optional<EventBounds> EventRenderData::visibleLayerBounds() const {
    std::optional<EventBounds> bounds;
    for (std::size_t i = 0; i < layers.size(); ++i) {
        const auto &layer = layers[i];
        if (layer.batches.empty() || rowVisibility(i) == EventVisibility::Hidden) {
            continue;
        }
        if (!bounds) {
            bounds = layer.bounds;
        } else {
            bounds->min = glm::min(bounds->min, layer.bounds.min);
            bounds->max = glm::max(bounds->max, layer.bounds.max);
        }
    }
    return bounds;
}

EventVisibility EventRenderData::rowVisibility(std::size_t index) const {
    const auto &layer = layers.at(index);
    if (!layer.visible) {
        return EventVisibility::Hidden;
    }
    if (layer.kind == EventKind::Hit) {
        return style.hit_opacity > 0.f ? style.hits : EventVisibility::Hidden;
    }
    if (layer.kind == EventKind::Track) {
        if (style.track_opacity <= 0.f) {
            return EventVisibility::Hidden;
        }
        if (style.isolate_track && selection &&
            layers.at(selection->layer).kind == EventKind::Track) {
            return EventVisibility::Selected;
        }
    }
    return EventVisibility::All;
}

EventBatchStyle EventRenderData::batchStyle(std::size_t index, const EventBatch &batch) const {
    EventBatchStyle result{.visibility = rowVisibility(index)};
    const auto kind = layers.at(index).kind;
    if (kind == EventKind::Hit) {
        result.opacity = style.hit_opacity;
        // A hit box carries physical dimensions, unlike point and strip markers.
        if (batch.shape != EventShape::Box && batch.shape != EventShape::Ring) {
            result.scale = style.hit_scale;
            result.min_pixels = style.min_hit_pixels;
        }
    } else if (kind == EventKind::Track) {
        if (batch.state_markers ||
            (batch.shape == EventShape::Sphere && style.states == EventVisibility::Hidden)) {
            result.visibility = std::max(result.visibility, style.states);
        }
        result.scale = style.track_scale;
        result.min_pixels = style.min_track_pixels * (batch.state_markers ? 3.f : 1.f);
        result.opacity = style.track_opacity;
    } else if (batch.shape == EventShape::Cylinder &&
               (kind == EventKind::MissingEnergy || kind == EventKind::Muon ||
                kind == EventKind::Electron || kind == EventKind::Photon)) {
        // Keep thin shafts legible at detector scale without extending the arrow.
        result.min_pixels = 1.5f;
    }
    return result;
}

EventRenderData prepareEvent(const EventScene &event, const EventDisplayOptions &options) {
    if (!event.valid()) {
        throw std::invalid_argument("Cannot prepare an empty event handle");
    }
    for (const auto scale :
         {options.world_scale, options.barrel_radius, options.endcap_z, options.hit_diameter,
          options.track_diameter, options.vertex_diameter, options.cell_side, options.cluster_side,
          options.calo.length_per_gev, options.calo.max_length}) {
        if (!(scale > 0.f) || !std::isfinite(scale)) {
            throw std::invalid_argument("Event display scales must be finite and positive");
        }
    }
    if (!std::isfinite(options.cell_cut) || options.cell_cut < 0.f) {
        throw std::invalid_argument("Event energy cut must be finite and non-negative");
    }
    if (!std::isfinite(options.field_z)) {
        throw std::invalid_argument("Event display field must be finite");
    }
    Builder builder{{}, options};
    builder.data.world_scale = options.world_scale;
    builder.data.field_z = options.field_z;
    builder.data.all_states = options.all_states;
    builder.data.calo = options.calo;
    builder.data.projection = options.projection;
    builder.data.projection_mismatch =
        options.projection && !options.projection->matches(event.detectorRevision());
    builder.data.source = event;
    const auto &src = nodehammer::detail::EventAccess::get(event);
    builder.collections(src.hits, EventKind::Hit, {0.2f, 0.95f, 1.f});
    builder.collections(src.tracks, EventKind::Track, {1.f, 0.72f, 0.08f});
    builder.collections(src.vertices, EventKind::Vertex, {1.f, 0.24f, 0.48f});
    builder.collections(src.caloCells, EventKind::Cell, {1.f, 0.39f, 0.08f});
    builder.collections(src.planarCaloCells, EventKind::PlanarCell, {0.9f, 0.5f, 0.12f});
    builder.collections(src.irregularCaloCells, EventKind::IrregularCell, {0.94f, 0.52f, 0.25f});
    builder.collections(src.caloClusters, EventKind::Cluster, {1.f, 0.1f, 0.34f});
    builder.collections(src.jets, EventKind::Jet, {0.48f, 0.28f, 1.f});
    builder.inspectionLayers(src.caloContributions, EventKind::CaloContribution);
    builder.collections(src.missingEnergy, EventKind::MissingEnergy, {1.f, 0.08f, 0.82f});
    builder.collections(src.muons, EventKind::Muon, {0.1f, 1.f, 0.3f});
    builder.collections(src.electrons, EventKind::Electron, {0.12f, 0.42f, 1.f});
    builder.collections(src.photons, EventKind::Photon, {1.f, 1.f, 0.14f});
    builder.inspectionLayers(src.reconstructedParticles, EventKind::ReconstructedParticle);
    builder.inspectionLayers(src.mcParticles, EventKind::MCParticle);
    // At preparation time all layers are enabled. The session reapplies the
    // user's visibility choices only after we have saved the full bounds.
    if (const auto bounds = builder.data.visibleLayerBounds()) {
        builder.data.min = bounds->min;
        builder.data.max = bounds->max;
    }
    return std::move(builder.data);
}

const char *eventKindName(EventKind kind) {
    switch (kind) {
    case EventKind::Hit:
        return "Hits";
    case EventKind::Track:
        return "Tracks";
    case EventKind::Vertex:
        return "Vertices";
    case EventKind::Cell:
        return "Cells";
    case EventKind::Cluster:
        return "Clusters";
    case EventKind::PlanarCell:
        return "Planar cells";
    case EventKind::IrregularCell:
        return "Irregular cells";
    case EventKind::Jet:
        return "Jets";
    case EventKind::CaloContribution:
        return "Calo contributions";
    case EventKind::MissingEnergy:
        return "Missing energy";
    case EventKind::Muon:
        return "Muons";
    case EventKind::Electron:
        return "Electrons";
    case EventKind::Photon:
        return "Photons";
    case EventKind::ReconstructedParticle:
        return "Reconstructed particles";
    case EventKind::MCParticle:
        return "MC particles";
    }
    return "Unknown";
}

} // namespace nodehammer::viewer
