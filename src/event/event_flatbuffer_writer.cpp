#include "event_flatbuffer.hpp"

#include <detail/overloaded.hpp>
#include <event_generated.h>

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <variant>
#include <vector>

namespace nodehammer::detail {
namespace {

namespace fb = event_fbs;
using flatbuffers::Offset;

fb::Vec3 point(const Vec3 &v) { return {v[0], v[1], v[2]}; }

std::optional<fb::Vec3> point(const std::optional<Vec3> &v) {
    if (v) {
        return point(*v);
    }
    return {};
}

template <class T> const T *ptr(const std::optional<T> &value) { return value ? &*value : nullptr; }

// Gather all columns in one pass through the cells. Only sparse columns
// need their row indices on the wire.
template <class T> struct Column {
    std::vector<T> values;
    std::vector<std::uint32_t> rows;

    void add(std::uint32_t row, const std::optional<T> &value) {
        if (value) {
            values.push_back(*value);
            rows.push_back(row);
        }
    }

    template <class Create>
    auto write(std::size_t count, Create create, bool keepEmpty = false) const {
        using Result = decltype(create(&values, &rows));
        if (values.empty() && !keepEmpty) {
            return Result{};
        }
        return create(&values, values.size() == count ? nullptr : &rows);
    }
};

class EventWriter {
    flatbuffers::FlatBufferBuilder builder_;

    Offset<flatbuffers::String> pack(const std::string &text) {
        return builder_.CreateString(text);
    }

    Offset<flatbuffers::String> pack(const CellId &id) {
        return id.text() ? pack(*id.text()) : Offset<flatbuffers::String>{};
    }

    template <class T> auto packRow(const T &row, IdColumns &) { return pack(row); }

    template <class T> auto pack(const std::vector<T> &rows) {
        IdColumns ids;
        std::vector<decltype(packRow(rows.front(), ids))> offsets;
        offsets.reserve(rows.size());
        for (const auto &row : rows) {
            offsets.push_back(packRow(row, ids));
        }
        return builder_.CreateVector(offsets);
    }

    // Missing associations and known empty ones are different on the wire.
    template <class T> auto pack(const std::optional<T> &value) {
        return value ? pack(*value) : decltype(pack(*value)){};
    }

    template <class T> auto nonEmpty(const std::vector<T> &rows) {
        return rows.empty() ? decltype(pack(rows)){} : pack(rows);
    }

    template <class T, class Create>
    auto collections(const std::vector<EventCollection<T>> &groups, Create create) {
        std::vector<decltype(create(builder_, {}, {}))> offsets;
        offsets.reserve(groups.size());
        for (const auto &group : groups) {
            const auto name = pack(group.name);
            offsets.push_back(create(builder_, name, pack(group.rows)));
        }
        return offsets.empty() ? decltype(builder_.CreateVector(offsets)){}
                               : builder_.CreateVector(offsets);
    }

    Offset<fb::Value> pack(const EventValue &value) {
        return std::visit(
            overloaded{[&](std::nullptr_t) { return fb::CreateValue(builder_); },
                       [&](bool v) { return fb::CreateValue(builder_, v); },
                       [&](std::int64_t v) { return fb::CreateValue(builder_, {}, v); },
                       [&](std::uint64_t v) { return fb::CreateValue(builder_, {}, {}, v); },
                       [&](double v) { return fb::CreateValue(builder_, {}, {}, {}, v); },
                       [&](const std::string &v) {
                           return fb::CreateValue(builder_, {}, {}, {}, {}, pack(v));
                       },
                       [&](const EventValue::Array &v) {
                           return fb::CreateValue(builder_, {}, {}, {}, {}, {}, pack(v));
                       },
                       [&](const EventValue::Object &v) {
                           return fb::CreateValue(builder_, {}, {}, {}, {}, {}, {}, pack(v));
                       }},
            value.value);
    }

    Offset<fb::Attribute> pack(const EventAttributes::value_type &entry) {
        const auto key = pack(entry.first);
        return fb::CreateAttribute(builder_, key, pack(entry.second));
    }

    Offset<fb::SourceCollection> packRow(const EventSourceCollection &c, IdColumns &ids) {
        const auto name = pack(c.name);
        const auto type = pack(c.type);
        Offset<flatbuffers::Vector<const fb::ObjectId *>> subset;
        if (c.subset) {
            IdDelta<std::uint32_t> collection, index;
            subset = builder_.CreateVectorOfStructs<fb::ObjectId>(
                c.subset->size(), [&](std::size_t i, fb::ObjectId *out) {
                    const auto &id = (*c.subset)[i];
                    *out = {collection.encode(id.collectionId),
                            index.encode(static_cast<std::uint32_t>(id.index))};
                });
        }
        const auto rows = pack(c.untypedRows);
        return fb::CreateSourceCollection(builder_, name, type, ids.collection.encode(c.id),
                                          c.schemaVersion, subset, rows, nonEmpty(c.attributes));
    }

    template <class T> Offset<fb::Ref> pack(const EventRef<T> &ref, ReferenceIds &ids) {
        return fb::CreateRef(builder_, pack(ref.collection), ids.row.encode(ref.row),
                             ids.collection.encode(ref.unresolvedCollectionId));
    }

    template <class T> Offset<fb::Ref> packRow(const EventRef<T> &ref, IdColumns &ids) {
        return pack(ref, ids.link);
    }

    template <class T>
    Offset<fb::Ref> pack(const std::optional<EventRef<T>> &ref, ReferenceIds &ids) {
        return ref ? pack(*ref, ids) : Offset<fb::Ref>{};
    }

    Offset<fb::Element> pack(const std::optional<DetectorElementKey> &key, IdColumns &ids) {
        if (!key) {
            return {};
        }
        return fb::CreateElement(builder_, pack(key->readout), ids.element.encode(key->id));
    }

    Offset<fb::Hit> packRow(const EventHit &h, IdColumns &ids) {
        std::optional<fb::Vec3> position;
        std::optional<fb::Segment> segment;
        std::optional<fb::Box> box;
        std::optional<fb::DriftCircle> circle;
        if (const auto *p = std::get_if<Vec3>(&h.shape)) {
            position = point(*p);
        } else if (const auto *s = std::get_if<EventSegment>(&h.shape)) {
            segment.emplace(point(s->start), point(s->end));
        } else if (const auto *b = std::get_if<EventBox>(&h.shape)) {
            box.emplace(point(b->center), point(b->dimensions));
        } else if (const auto *c = std::get_if<EventDriftCircle>(&h.shape)) {
            circle.emplace(point(c->center), c->radius, point(c->axis));
        }
        const auto channel = pack(h.channelId);
        const auto element = pack(h.element, ids);
        const auto source = pack(h.sourceId);
        const auto particle = pack(h.particle, ids.link);
        return fb::CreateHit(builder_, ptr(position), ptr(segment), ptr(box), channel, element,
                             source, h.time, h.energyDeposit, particle, h.circular,
                             nonEmpty(h.attributes), ids.cell.encode(h.channelId.number()),
                             ptr(circle));
    }

    Offset<fb::Parameters> pack(const TrackParameters &p) {
        const auto position = point(p.position);
        return fb::CreateParameters(builder_, &position, ptr(point(p.momentum)),
                                    ptr(point(p.direction)), p.time);
    }

    Offset<fb::State> packRow(const EventTrackState &s, IdColumns &ids) {
        Offset<fb::Parameters> parameters;
        Offset<fb::Helix> helix;
        if (const auto *p = std::get_if<TrackParameters>(&s.parameters)) {
            parameters = pack(*p);
        } else if (const auto *h = std::get_if<HelixParameters>(&s.parameters)) {
            helix = fb::CreateHelix(builder_, h->location, ptr(point(h->referencePoint)), h->d0,
                                    h->z0, h->phi, h->omega, h->tanLambda, h->time);
        }
        const auto hit = pack(s.hit, ids.link);
        const auto element = pack(s.element, ids);
        return fb::CreateState(builder_, parameters, helix, s.flags.measurement, s.flags.outlier,
                               s.flags.hole, s.flags.material,
                               static_cast<fb::Location>(s.location), hit, element,
                               nonEmpty(s.attributes));
    }

    auto points(std::span<const Vec3> values) {
        return builder_.CreateVectorOfStructs<fb::Vec3>(
            values.size(), [&](std::size_t i, fb::Vec3 *out) { *out = point(values[i]); });
    }

    Offset<fb::Track> pack(const EventTrack &t) {
        const auto attributes = nonEmpty(t.attributes);
        Offset<flatbuffers::Vector<const fb::Vec3 *>> trajectory;
        if (!t.trajectory.empty()) {
            trajectory = points(t.trajectory);
        }
        Offset<fb::Parameters> reference;
        std::optional<fb::PhoenixParameters> phoenix;
        if (const auto *p = std::get_if<TrackParameters>(&t.reference)) {
            reference = pack(*p);
        } else if (const auto *r = std::get_if<PhoenixTrackParameters>(&t.reference)) {
            phoenix.emplace(r->d0, r->z0, r->phi, r->theta, r->qOverP);
        }
        const auto states = pack(t.states);
        const auto hits = pack(t.hits);
        return fb::CreateTrack(builder_, t.charge, t.chi2, t.ndof, t.momentum, t.pt, t.d0, t.z0,
                               t.dca, attributes, trajectory, reference, ptr(phoenix), states, hits,
                               pack(t.segments));
    }

    Offset<fb::TrackGroup> pack(const EventVertex::TrackGroup &group) {
        const auto name = pack(group.collection);
        std::vector<std::uint64_t> rows;
        rows.reserve(group.rows.size());
        IdDelta<std::uint64_t> id;
        for (const auto row : group.rows) {
            rows.push_back(id.encode(row));
        }
        return fb::CreateTrackGroup(builder_, name, builder_.CreateVector(rows));
    }

    Offset<fb::Vertex> packRow(const EventVertex &v, IdColumns &ids) {
        const auto position = point(v.position);
        const auto attributes = nonEmpty(v.attributes);
        const auto tracks = pack(v.tracks);
        const auto particles = pack(v.particles);
        return fb::CreateVertex(builder_, &position, attributes, tracks, particles,
                                pack(v.associatedParticle, ids.link));
    }

    Offset<fb::Doubles> doubles(const Column<double> &column, std::size_t count,
                                bool keepEmpty = false) {
        return column.write(
            count,
            [&](auto values, auto rows) { return fb::CreateDoublesDirect(builder_, values, rows); },
            keepEmpty);
    }

    Offset<fb::CaloCells> pack(const EventCollection<EventCaloDeposit> &cells) {
        const auto count = cells.rows.size();
        std::vector<double> energies;
        energies.reserve(count);
        Column<double> eta, phi, theta, radius, z, side, length, time;
        IdColumns ids;
        Column<std::uint64_t> idDeltas;
        Column<std::uint32_t> idLengths;
        std::vector<std::uint8_t> idBytes;
        Column<fb::Vec3> positions;
        Column<Offset<fb::Element>> elements;
        std::vector<Offset<fb::CellExtra>> extras;
        for (std::uint32_t i = 0; i < count; ++i) {
            const auto &c = cells.rows[i];
            energies.push_back(c.energy);
            eta.add(i, c.direction.eta);
            phi.add(i, c.direction.phi);
            theta.add(i, c.direction.theta);
            radius.add(i, c.display.radius);
            z.add(i, c.display.z);
            side.add(i, c.display.side);
            length.add(i, c.display.length);
            time.add(i, c.time);
            positions.add(i, point(c.position));
            idDeltas.add(i, ids.cell.encode(c.cellId.number()));
            if (const auto *text = c.cellId.text()) {
                idLengths.add(i, static_cast<std::uint32_t>(text->size()));
                idBytes.insert(idBytes.end(), text->begin(), text->end());
            }
            if (c.element) {
                elements.add(i, pack(c.element, ids));
            }
            if (!c.attributes.empty() || c.contributions) {
                const auto attributes = nonEmpty(c.attributes);
                extras.push_back(
                    fb::CreateCellExtra(builder_, i, attributes, pack(c.contributions)));
            }
        }

        const auto name = pack(cells.name);
        const auto energy = builder_.CreateVector(energies);
        const auto etas = doubles(eta, count);
        const auto phis = doubles(phi, count);
        const auto thetas = doubles(theta, count);
        const auto radii = doubles(radius, count);
        const auto zs = doubles(z, count);
        const auto sides = doubles(side, count);
        const auto lengths = doubles(length, count);
        const auto cellIds = idLengths.write(count, [&](auto sizes, auto rows) {
            return fb::CreateStringsDirect(builder_, sizes, &idBytes, rows);
        });
        const auto numericIds = idDeltas.write(count, [&](auto values, auto rows) {
            return fb::CreateIdDeltasDirect(builder_, values, rows);
        });
        const auto cellPositions = positions.write(count, [&](auto values, auto rows) {
            return fb::CreatePositionsDirect(builder_, values, rows);
        });
        const auto times = doubles(time, count);
        const auto keys = elements.write(count, [&](auto values, auto rows) {
            return fb::CreateElementsDirect(builder_, values, rows);
        });
        Offset<flatbuffers::Vector<Offset<fb::CellExtra>>> extraRows;
        if (!extras.empty()) {
            extraRows = builder_.CreateVector(extras);
        }
        return fb::CreateCaloCells(builder_, name, energy, etas, phis, thetas, radii, zs, sides,
                                   lengths, cellIds, cellPositions, times, keys, extraRows,
                                   numericIds);
    }

    Offset<fb::Contribution> packRow(const EventCaloContribution &c, IdColumns &ids) {
        const auto attributes = nonEmpty(c.attributes);
        return fb::CreateContribution(builder_, c.energy, c.time, c.stepLength,
                                      ptr(point(c.stepPosition)), c.pdg, attributes,
                                      pack(c.particle, ids.link));
    }

    Offset<fb::Cluster> packRow(const EventCaloCluster &c, IdColumns &ids) {
        const auto id = pack(c.cellId);
        const auto attributes = nonEmpty(c.attributes);
        const auto hits = pack(c.hits);
        Offset<fb::Doubles> weights;
        if (!c.weights.empty()) {
            Column<double> column;
            for (std::uint32_t i = 0; i < c.weights.size(); ++i) {
                column.add(i, c.weights[i]);
            }
            // Even if no member has a weight, preserve the aligned missing entries.
            weights = doubles(column, c.weights.size(), true);
        }
        return fb::CreateCluster(builder_, c.energy, c.direction.phi, c.direction.eta,
                                 c.direction.theta, c.display.radius, c.display.z, c.display.side,
                                 c.display.length, id, ptr(point(c.position)), c.time,
                                 c.intrinsicTheta, c.intrinsicPhi, attributes, hits, weights,
                                 pack(c.clusters), ids.cell.encode(c.cellId.number()));
    }

    Offset<fb::PlanarCell> packRow(const EventPlanarCell &c, IdColumns &ids) {
        const fb::Vec2 position(c.position[0], c.position[1]);
        const auto id = pack(c.cellId);
        return fb::CreatePlanarCell(builder_, &position, c.cellSize, c.energy, id,
                                    nonEmpty(c.attributes), ids.cell.encode(c.cellId.number()));
    }

    Offset<fb::Plane> pack(const EventCaloPlane &p) {
        const auto name = pack(p.name);
        const auto normal = point(p.normal);
        const auto attributes = nonEmpty(p.attributes);
        return fb::CreatePlane(builder_, name, &normal, p.distance, attributes, pack(p.cells));
    }

    Offset<fb::IrregularCell> packRow(const EventIrregularCell &c, IdColumns &ids) {
        const auto corners = points(c.corners);
        const auto id = pack(c.cellId);
        return fb::CreateIrregularCell(builder_, corners, c.energy, id, nonEmpty(c.attributes),
                                       ids.cell.encode(c.cellId.number()));
    }

    Offset<fb::Jet> pack(const EventJet &j) {
        return fb::CreateJet(builder_, *j.direction.phi, j.direction.eta, j.direction.theta,
                             j.energy, j.et, j.pt, j.originX, j.originY, j.originZ,
                             nonEmpty(j.attributes));
    }

    Offset<fb::MissingEnergy> pack(const EventMissingEnergy &m) {
        return fb::CreateMissingEnergy(builder_, m.etx, m.ety, nonEmpty(m.attributes));
    }

    Offset<fb::Particle> pack(const EventParticle &p) {
        const auto attributes = nonEmpty(p.attributes);
        const auto tracks = pack(p.tracks);
        return fb::CreateParticle(builder_, p.energy, p.eta, p.phi, p.pt, attributes, tracks,
                                  pack(p.clusters));
    }

    Offset<fb::ReconstructedParticle> packRow(const EventReconstructedParticle &p, IdColumns &ids) {
        const auto attributes = nonEmpty(p.attributes);
        const auto tracks = pack(p.tracks);
        const auto clusters = pack(p.clusters);
        const auto start = pack(p.startVertex, ids.link);
        const auto decay = pack(p.decayVertex, ids.decayVertex);
        return fb::CreateReconstructedParticle(builder_, p.pdg, p.mass, p.charge, p.energy,
                                               ptr(point(p.momentum)), ptr(point(p.referencePoint)),
                                               attributes, tracks, clusters, start, decay,
                                               pack(p.particles));
    }

    Offset<fb::MCParticle> pack(const EventMCParticle &p) {
        const auto attributes = nonEmpty(p.attributes);
        const auto parents = pack(p.parents);
        return fb::CreateMCParticle(builder_, p.pdg, p.mass, p.charge, p.time,
                                    ptr(point(p.momentum)), ptr(point(p.vertex)),
                                    ptr(point(p.endpoint)), attributes, parents, pack(p.daughters));
    }

  public:
    flatbuffers::DetachedBuffer encode(const EventData &event, std::uint64_t required_features) {
        // Omitting a double equal to the schema default would turn -0.0 into +0.0.
        builder_.ForceDefaults(true);
        // Local vtables and strings keep offsets repeatable across similar
        // rows. zstd compresses those repetitions better than shared offsets.
        builder_.DedupVtables(false);
        const auto key = pack(event.key);
        const auto run = pack(event.runNumber);
        const auto number = pack(event.eventNumber);
        const auto revision = pack(event.detectorRevision);
        const auto header = nonEmpty(event.headerAttributes);
        const auto attributes = nonEmpty(event.attributes);
        const auto sources = nonEmpty(event.sourceCollections);
        const auto hits = collections(event.hits, fb::CreateHits);
        const auto tracks = collections(event.tracks, fb::CreateTracks);
        const auto vertices = collections(event.vertices, fb::CreateVertices);
        const auto clusters = collections(event.caloClusters, fb::CreateClusters);
        const auto cells = nonEmpty(event.caloCells);
        const auto contributions = collections(event.caloContributions, fb::CreateContributions);
        const auto planes = nonEmpty(event.planarCaloCells);
        const auto irregular = collections(event.irregularCaloCells, fb::CreateIrregularCells);
        const auto jets = collections(event.jets, fb::CreateJets);
        const auto missingEnergy = collections(event.missingEnergy, fb::CreateMissingEnergies);
        const auto muons = collections(event.muons, fb::CreateParticles);
        const auto electrons = collections(event.electrons, fb::CreateParticles);
        const auto photons = collections(event.photons, fb::CreateParticles);
        const auto reconstructed =
            collections(event.reconstructedParticles, fb::CreateReconstructedParticles);
        const auto mc = collections(event.mcParticles, fb::CreateMCParticles);
        const auto root = fb::CreateEvent(
            builder_, required_features, key, run, number, event.timeStamp, revision, header,
            attributes, sources, hits, tracks, vertices, clusters, cells, contributions, planes,
            irregular, jets, missingEnergy, muons, electrons, photons, reconstructed, mc);
        fb::FinishSizePrefixedEventBuffer(builder_, root);
        return builder_.Release();
    }
};

} // namespace

flatbuffers::DetachedBuffer encodeEventFlatBuffer(const EventData &event,
                                                  std::uint64_t required_features) {
    return EventWriter{}.encode(event, required_features);
}

} // namespace nodehammer::detail
