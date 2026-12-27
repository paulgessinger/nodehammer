#include <viewer/event_inspector.hpp>
#include <viewer/event_track_path.hpp>

#include "event/event_data.hpp"

#include <cmath>
#include <format>
#include <string_view>
#include <type_traits>

namespace nodehammer::viewer {
namespace {

using namespace nodehammer::detail;

std::string xyz(const Vec3 &p, std::string_view unit = " mm") {
    return std::format("({:.6g}, {:.6g}, {:.6g}){}", p[0], p[1], p[2], unit);
}

// Bound previews even for large covariance arrays and nested vendor metadata.
std::string preview(const EventValue &value, unsigned depth = 0) {
    return std::visit(
        [depth](const auto &v) -> std::string {
            using T = std::decay_t<decltype(v)>;
            constexpr bool object = std::is_same_v<T, EventValue::Object>;
            if constexpr (object || std::is_same_v<T, EventValue::Array>) {
                if (depth >= 3) {
                    return "...";
                }
                std::string text = object ? "{" : "[";
                for (std::size_t i = 0; i < v.size(); ++i) {
                    if (i != 0) {
                        text += ", ";
                    }
                    if (i == 4) {
                        text += "...";
                        break;
                    }
                    if constexpr (object) {
                        text += v[i].first + "=" + preview(v[i].second, depth + 1);
                    } else {
                        text += preview(v[i], depth + 1);
                    }
                }
                return text + (object ? "}" : "]");
            } else if constexpr (std::is_same_v<T, std::nullptr_t>) {
                return "null";
            } else {
                return std::format("{}", v);
            }
        },
        value.value);
}

template <class T> std::string target(const EventRef<T> &ref) {
    return std::format("{}[{}]",
                       ref.unresolvedCollectionId ? std::format("#{}", *ref.unresolvedCollectionId)
                                                  : ref.collection,
                       ref.row);
}

std::string flags(const StateFlags &state) {
    std::string text;
    const auto append = [&](bool set, std::string_view name) {
        if (set) {
            if (!text.empty()) {
                text += ", ";
            }
            text += name;
        }
    };
    append(state.measurement, "measurement");
    append(state.outlier, "outlier");
    append(state.hole, "hole");
    append(state.material, "material");
    return text.empty() ? "none" : text;
}

const char *location(StateLocation value) {
    switch (value) {
    case StateLocation::Unspecified:
        return "Unspecified";
    case StateLocation::Perigee:
        return "Perigee";
    case StateLocation::InteractionPoint:
        return "Interaction point";
    case StateLocation::FirstHit:
        return "First hit";
    case StateLocation::LastHit:
        return "Last hit";
    case StateLocation::Calorimeter:
        return "Calorimeter";
    case StateLocation::Vertex:
        return "Vertex";
    }
    return "Unknown";
}

std::string summary(const EventHit &hit) {
    if (hit.element) {
        return std::format("Element {}", hit.element->id);
    }
    if (const auto *position = std::get_if<Vec3>(&hit.shape)) {
        return xyz(*position);
    }
    if (const auto *box = std::get_if<EventBox>(&hit.shape)) {
        return xyz(box->center);
    }
    if (const auto *circle = std::get_if<EventDriftCircle>(&hit.shape)) {
        return std::format("Drift radius {:.4g} mm", circle->radius);
    }
    return "Segment";
}

std::string summary(const EventTrack &track) {
    if (track.pt) {
        return std::format("pT {:.4g} GeV/c", *track.pt);
    }
    if (track.states) {
        return track.states->size() == 1 ? "1 state"
                                         : std::format("{} states", track.states->size());
    }
    return track.trajectory.size() == 1
               ? "1 trajectory point"
               : std::format("{} trajectory points", track.trajectory.size());
}

std::string summary(const EventVertex &vertex) { return xyz(vertex.position); }

std::string summary(const EventMissingEnergy &met) {
    return std::format("({:.4g}, {:.4g}) GeV", met.etx, met.ety);
}

template <class T> std::string summary(const T &row) {
    if constexpr (requires { row.pdg; }) {
        if (row.pdg) {
            return std::format("PDG {}", *row.pdg);
        }
    }
    if constexpr (requires { row.energy; }) {
        if (const std::optional<double> energy = row.energy) {
            return std::format("{:.4g} GeV", *energy);
        }
    }
    if constexpr (requires { row.pt; }) {
        if (row.pt) {
            return std::format("pT {:.4g} GeV/c", *row.pt);
        }
    }
    if constexpr (std::is_same_v<T, EventParticle>) {
        if (row.eta && row.phi) {
            return std::format("eta {:.4g}, phi {:.4g}", *row.eta, *row.phi);
        }
    }
    return {};
}

struct Inspector {
    EventFields fields;

    void number(std::string_view label, std::optional<double> value, std::string_view unit = {}) {
        if (value) {
            fields.emplace_back(label, std::format("{:.6g}{}", *value, unit));
        }
    }

    void element(const std::optional<DetectorElementKey> &key) {
        if (key) {
            fields.emplace_back("Element", std::format("{}[{}]", key->readout, key->id));
        }
    }

    void direction(const EventDirection &d) {
        number("Phi", d.phi, " rad");
        number("Eta", d.eta);
        number("Theta", d.theta, " rad");
    }

    void parameters(const TrackParameters &p, bool reference = false) {
        fields.emplace_back(reference ? "Reference position" : "Position", xyz(p.position));
        if (p.momentum) {
            fields.emplace_back(reference ? "Reference momentum" : "Momentum",
                                xyz(*p.momentum, " GeV/c"));
        }
        if (p.direction) {
            fields.emplace_back(reference ? "Reference direction" : "Direction",
                                xyz(*p.direction, ""));
        }
        number(reference ? "Reference time" : "Time", p.time, " ns");
    }

    void read(const EventTrackState &state) {
        const auto &f = state.flags;
        if (f.measurement || f.outlier || f.hole || f.material ||
            !std::holds_alternative<HelixParameters>(state.parameters)) {
            fields.emplace_back("Flags", flags(f));
        }
        if (state.location != StateLocation::Unspecified) {
            fields.emplace_back("Location", location(state.location));
        }
        if (state.hit) {
            fields.emplace_back("Hit", target(*state.hit));
        }
        element(state.element);
        if (const auto *p = std::get_if<TrackParameters>(&state.parameters)) {
            parameters(*p);
        } else if (const auto *helix = std::get_if<HelixParameters>(&state.parameters)) {
            // A local helix pivot is not a fitted position.
            if (helix->location) {
                fields.emplace_back("EDM4hep location", std::to_string(*helix->location));
            }
            if (helix->referencePoint) {
                fields.emplace_back("Reference point", xyz(*helix->referencePoint));
            }
            number("d0", helix->d0, " mm");
            number("z0", helix->z0, " mm");
            number("Phi", helix->phi, " rad");
            number("Omega", helix->omega, " 1/mm");
            number("tan(lambda)", helix->tanLambda);
            number("Time", helix->time, " ns");
        }
    }

    void read(const EventHit &hit) {
        if (const auto *p = std::get_if<Vec3>(&hit.shape)) {
            fields.emplace_back("Position", xyz(*p));
        } else if (const auto *line = std::get_if<EventSegment>(&hit.shape)) {
            fields.emplace_back("Start", xyz(line->start));
            fields.emplace_back("End", xyz(line->end));
        } else if (const auto *box = std::get_if<EventBox>(&hit.shape)) {
            fields.emplace_back("Center", xyz(box->center));
            fields.emplace_back("Dimensions", xyz(box->dimensions));
        }
        if (const auto *circle = std::get_if<EventDriftCircle>(&hit.shape)) {
            fields.emplace_back("Center", xyz(circle->center));
            fields.emplace_back("Wire axis", xyz(circle->axis, ""));
            number("Drift radius", circle->radius, " mm");
        }
        element(hit.element);
        if (hit.channelId) {
            fields.emplace_back("Channel ID", hit.channelId.toString());
        }
        if (hit.sourceId) {
            fields.emplace_back("Source ID", *hit.sourceId);
        }
        number("Energy deposit", hit.energyDeposit, " GeV");
        number("Time", hit.time, " ns");
        if (hit.particle) {
            fields.emplace_back("MC particle", target(*hit.particle));
        }
    }

    void read(const EventTrack &track) {
        number("Charge", track.charge);
        number("Momentum", track.momentum, " GeV/c");
        number("Transverse momentum", track.pt, " GeV/c");
        number("Chi squared", track.chi2);
        number("Degrees of freedom", track.ndof);
        number("d0", track.d0, " mm");
        number("z0", track.z0, " mm");
        number("DCA", track.dca, " mm");
        fields.emplace_back("Trajectory points", std::to_string(track.trajectory.size()));
        if (const auto *p = std::get_if<TrackParameters>(&track.reference)) {
            parameters(*p, true);
        } else if (const auto *source = std::get_if<PhoenixTrackParameters>(&track.reference)) {
            number("Phoenix d0", source->d0, " mm");
            number("Phoenix z0", source->z0, " mm");
            number("Phoenix phi", source->phi, " rad");
            number("Phoenix theta", source->theta, " rad");
            number("Phoenix q/p", source->qOverP, " c/GeV");
        }
        if (track.hits) {
            fields.emplace_back("Hit links", std::to_string(track.hits->size()));
        }
        if (track.states) {
            fields.emplace_back("States", std::to_string(track.states->size()));
        }
    }

    void read(const EventVertex &vertex) {
        fields.emplace_back("Position", xyz(vertex.position));
        if (vertex.tracks) {
            std::size_t count = 0;
            for (const auto &group : *vertex.tracks) {
                count += group.rows.size();
            }
            fields.emplace_back("Track links", std::to_string(count));
        }
        if (vertex.particles) {
            fields.emplace_back("Particle links", std::to_string(vertex.particles->size()));
        }
    }

    void read(const EventJet &jet) {
        direction(jet.direction);
        number("Energy", jet.energy, " GeV");
        number("Transverse energy", jet.et, " GeV");
        number("Transverse momentum", jet.pt, " GeV/c");
    }

    void read(const EventCaloContribution &row) {
        number("Energy", row.energy, " GeV");
        number("Time", row.time, " ns");
        number("Step length", row.stepLength, " mm");
        if (row.pdg) {
            fields.emplace_back("PDG", std::to_string(*row.pdg));
        }
        if (row.stepPosition) {
            fields.emplace_back("Step position", xyz(*row.stepPosition));
        }
        if (row.particle) {
            fields.emplace_back("MC particle", target(*row.particle));
        }
    }

    void read(const EventMissingEnergy &row) {
        number("ET x", row.etx, " GeV");
        number("ET y", row.ety, " GeV");
        const double magnitude = std::hypot(row.etx, row.ety);
        number("Missing ET", magnitude, " GeV");
        if (magnitude > 0.) {
            fields.emplace_back("Display", "Transverse vector from the origin");
            number("Phi", std::atan2(row.ety, row.etx), " rad");
        }
    }

    void read(const EventParticle &row) {
        if (row.eta && row.phi) {
            fields.emplace_back("Display", "Direction only, on the nominal detector surface");
        }
        number("Energy", row.energy, " GeV");
        number("Transverse momentum", row.pt, " GeV/c");
        number("Eta", row.eta);
        number("Phi", row.phi, " rad");
        if (row.tracks) {
            fields.emplace_back("Tracks", std::to_string(row.tracks->size()));
        }
        if (row.clusters) {
            fields.emplace_back("Clusters", std::to_string(row.clusters->size()));
        }
    }

    template <class T> void particle(const T &row) {
        if (row.pdg) {
            fields.emplace_back("PDG", std::to_string(*row.pdg));
        }
        number("Mass", row.mass, " GeV/c^2");
        number("Charge", row.charge);
        if (row.momentum) {
            fields.emplace_back("Momentum", xyz(*row.momentum, " GeV/c"));
        }
    }

    void read(const EventReconstructedParticle &row) {
        particle(row);
        number("Energy", row.energy, " GeV");
        if (row.referencePoint) {
            fields.emplace_back("Reference point", xyz(*row.referencePoint));
        }
    }

    void read(const EventMCParticle &row) {
        particle(row);
        number("Time", row.time, " ns");
        if (row.vertex) {
            fields.emplace_back("Vertex", xyz(*row.vertex));
        }
        if (row.endpoint) {
            fields.emplace_back("Endpoint", xyz(*row.endpoint));
        }
    }

    template <class T> void read(const T &cell) {
        number("Energy", cell.energy, " GeV");
        if (cell.cellId) {
            fields.emplace_back("Cell ID", cell.cellId.toString());
        }
        if constexpr (std::is_same_v<T, EventPlanarCell>) {
            fields.emplace_back("Local position", std::format("({:.6g}, {:.6g}) mm",
                                                              cell.position[0], cell.position[1]));
            number("Cell size", cell.cellSize, " mm");
        } else if constexpr (std::is_same_v<T, EventIrregularCell>) {
            for (std::size_t i = 0; i < cell.corners.size(); ++i) {
                fields.emplace_back(std::format("Corner {}", i), xyz(cell.corners[i]));
            }
        } else {
            if (cell.position) {
                fields.emplace_back("Position", xyz(*cell.position));
            }
            direction(cell.direction);
            number("Time", cell.time, " ns");
            if constexpr (std::is_same_v<T, EventCaloDeposit>) {
                element(cell.element);
                if (cell.contributions) {
                    fields.emplace_back("Contributions",
                                        std::to_string(cell.contributions->size()));
                }
            } else {
                number("Shower phi", cell.intrinsicPhi, " rad");
                number("Shower theta", cell.intrinsicTheta, " rad");
                if (cell.hits) {
                    fields.emplace_back("Cells", std::to_string(cell.hits->size()));
                    for (std::size_t i = 0; i < cell.hits->size() && i < 4; ++i) {
                        auto link = target(cell.hits->at(i));
                        if (i < cell.weights.size() && cell.weights[i]) {
                            link += std::format(" (weight {:.6g})", *cell.weights[i]);
                        }
                        fields.emplace_back(std::format("Cell {}", i), std::move(link));
                    }
                }
            }
        }
    }
};

const EventLayer *selectedLayer(const EventRenderData &data, EventSelection selection) {
    if (!data.source.valid() || selection.layer >= data.layers.size()) {
        return nullptr;
    }
    const auto &layer = data.layers[selection.layer];
    return selection.row < layer.rows ? &layer : nullptr;
}

template <class F> void visitRow(const EventRenderData &data, EventSelection selection, F visit) {
    const auto *layer = selectedLayer(data, selection);
    if (!layer) {
        return;
    }
    const auto &event = EventAccess::get(data.source);
    const auto show = [&](const auto &rows) { visit(rows.at(selection.row)); };
    const auto index = layer->collection;
    switch (layer->kind) {
    case EventKind::Hit:
        show(event.hits.at(index).rows);
        break;
    case EventKind::Track:
        show(event.tracks.at(index).rows);
        break;
    case EventKind::Vertex:
        show(event.vertices.at(index).rows);
        break;
    case EventKind::Cell:
        show(event.caloCells.at(index).rows);
        break;
    case EventKind::Cluster:
        show(event.caloClusters.at(index).rows);
        break;
    case EventKind::PlanarCell:
        show(event.planarCaloCells.at(index).cells);
        break;
    case EventKind::IrregularCell:
        show(event.irregularCaloCells.at(index).rows);
        break;
    case EventKind::Jet:
        show(event.jets.at(index).rows);
        break;
    case EventKind::CaloContribution:
        show(event.caloContributions.at(index).rows);
        break;
    case EventKind::MissingEnergy:
        show(event.missingEnergy.at(index).rows);
        break;
    case EventKind::Muon:
        show(event.muons.at(index).rows);
        break;
    case EventKind::Electron:
        show(event.electrons.at(index).rows);
        break;
    case EventKind::Photon:
        show(event.photons.at(index).rows);
        break;
    case EventKind::ReconstructedParticle:
        show(event.reconstructedParticles.at(index).rows);
        break;
    case EventKind::MCParticle:
        show(event.mcParticles.at(index).rows);
        break;
    }
}

} // namespace

// Only a selected parent needs its links followed. A link never makes a
// filtered child visible. Unresolved subset markers have no source row.
EventRows selectedEventRows(const EventRenderData &data, bool include_links) {
    EventRows rows;
    if (!data.selection) {
        return rows;
    }
    const auto [index, row] = *data.selection;
    const auto &parent = data.layers.at(index);
    rows.emplace(index, row);
    // Avoid walking a cluster's entire membership for ordinary draws and picks.
    if (!data.source.valid() ||
        (!include_links &&
         (parent.kind != EventKind::Track || data.style.hits != EventVisibility::Selected))) {
        return rows;
    }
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

bool eventRowVisible(const EventRenderData &data, EventSelection selection) {
    const auto *layer = selectedLayer(data, selection);
    // A previous event may have hidden this collection while it had geometry.
    // An inspect-only layer has no visibility toggle to restore its rows.
    if (!layer ||
        (!layer->inspect_only && data.rowVisibility(selection.layer) == EventVisibility::Hidden)) {
        return false;
    }
    if (!layer->has_energy || layer->energy_cut <= 0.f) {
        return true;
    }
    // Use source energy for rows without a tower. Match the GPU's float
    // comparison at the cut, including negative and zero deposits.
    float energy{};
    visitRow(data, selection, [&](const auto &row) {
        if constexpr (requires { row.energy; }) {
            energy = static_cast<float>(std::optional<double>{row.energy}.value_or(0.));
        }
    });
    return std::abs(energy) >= layer->energy_cut;
}

std::string eventRowLabel(const EventRenderData &data, EventSelection selection) {
    std::string label;
    visitRow(data, selection, [&](const auto &row) {
        label = std::format("[{}]  {}", selection.row, summary(row));
    });
    return label;
}

EventFields inspectEvent(const EventRenderData &data, EventSelection selection) {
    Inspector inspector;
    const auto *layer = selectedLayer(data, selection);
    if (layer && layer->kind == EventKind::Track && selection.row < layer->tracks.size()) {
        switch (layer->tracks.at(selection.row).path) {
        case TrackPathKind::Supplied:
            inspector.fields.emplace_back("Display path", "Supplied trajectory");
            break;
        case TrackPathKind::Measurements:
            inspector.fields.emplace_back("Display path", "Fitted states at measurements");
            break;
        case TrackPathKind::Interpolated:
            inspector.fields.emplace_back("Display path", "Interpolated between states");
            break;
        case TrackPathKind::Extrapolated:
            inspector.fields.emplace_back(
                "Display path", std::format("Approximate, uniform Bz = {:.4g} T", data.field_z));
            break;
        case TrackPathKind::None:
            break;
        }
    }
    visitRow(data, selection, [&](const auto &row) {
        inspector.read(row);
        for (const auto &[name, value] : row.attributes) {
            inspector.fields.emplace_back(name, preview(value));
        }
    });
    return std::move(inspector.fields);
}

std::optional<TrackStateInspection> inspectTrackState(const EventRenderData &data,
                                                      EventSelection selection, std::size_t index) {
    const auto *layer = selectedLayer(data, selection);
    if (!layer || layer->kind != EventKind::Track) {
        return std::nullopt;
    }
    const auto &tracks = EventAccess::get(data.source).tracks.at(layer->collection);
    const auto &states = tracks.rows.at(selection.row).states;
    if (!states || index >= states->size()) {
        return std::nullopt;
    }
    const auto &state = states->at(index);
    Inspector inspector;
    inspector.read(state);
    for (const auto &[name, value] : state.attributes) {
        inspector.fields.emplace_back(name, preview(value));
    }
    TrackStateInspection result{index, states->size(), std::move(inspector.fields), std::nullopt};
    // A partial event may carry a link to a hit that was not exported.
    if (state.hit && !state.hit->unresolvedCollectionId) {
        for (std::size_t i = 0; i < data.layers.size(); ++i) {
            const auto &candidate = data.layers[i];
            if (candidate.kind == EventKind::Hit && candidate.name == state.hit->collection &&
                state.hit->row < candidate.rows) {
                result.hit = EventSelection{i, state.hit->row};
                break;
            }
        }
    }
    return result;
}

} // namespace nodehammer::viewer
