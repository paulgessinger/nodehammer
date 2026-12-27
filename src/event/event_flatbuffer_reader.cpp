#include "event_flatbuffer.hpp"
#include "event_record_validation.hpp"

#include <event_generated.h>

#include <bit>
#include <cstdint>
#include <cstring>
#include <limits>

namespace nodehammer::detail {
namespace {

namespace fb = event_fbs;

Vec3 point(const fb::Vec3 &p) { return {p.x(), p.y(), p.z()}; }

// Dense columns follow the energy or hit vector. Sparse columns have one
// strictly increasing source index per value, so a row can be set only once.
template <class Values, class Assign>
void column(const Values *values, const flatbuffers::Vector<std::uint32_t> *indices,
            std::size_t count, Assign assign) {
    if (values->size() != (indices ? indices->size() : count) || values->size() > count) {
        malformed("Mismatched event column length");
    }
    std::uint32_t previous{};
    for (std::uint32_t i = 0; i < values->size(); ++i) {
        const auto row = indices ? indices->Get(i) : i;
        if (row >= count || (i && row <= previous)) {
            malformed("Invalid sparse event column index");
        }
        assign(row, values->Get(i));
        previous = row;
    }
}

template <class Column, class Assign>
void column(const Column *data, std::size_t count, Assign assign) {
    if (data) {
        column(data->values(), data->rows(), count, assign);
    }
}

// Read verified tables directly, charging every expanded copy before allocating.
// An absent vector and a present empty vector are distinct for associations.
class EventReader {
    EventBudget &budget_;
    std::size_t depth_{};

    static void readNumericId(CellId &out, std::uint64_t number) {
        if (out) {
            malformed("Conflicting numeric and textual cell IDs");
        }
        out = number;
    }

    void read(CellId &out, const flatbuffers::String *text, std::optional<std::uint64_t> number) {
        if (text) {
            budget_.charge<char>(text->size());
            out = std::string_view{text->c_str(), text->size()};
        }
        if (number) {
            readNumericId(out, *number);
        }
    }

    void read(std::string &out, const flatbuffers::String *s) {
        budget_.charge<char>(s->size());
        out.assign(s->c_str(), s->size());
    }

    template <class T, class Wire> void read(std::optional<T> &out, const Wire *value) {
        if (value) {
            read(out.emplace(), value);
        }
    }

    template <class T, class Wire> void readRow(T &out, Wire value, IdColumns &) {
        read(out, value);
    }

    template <class T, class Wire>
    void read(std::vector<T> &out, const flatbuffers::Vector<Wire> *values) {
        if (!values) {
            return;
        }
        budget_.charge<T>(values->size());
        out.resize(values->size());
        IdColumns ids;
        auto it = out.begin();
        for (const auto value : *values) {
            readRow(*it++, value, ids);
        }
    }

    template <class T, class Wire> void read(EventCollection<T> &out, const Wire *group) {
        read(out.name, group->name());
        read(out.rows, group->rows());
    }

    static void read(std::size_t &out, std::uint64_t row) {
        if (row > std::numeric_limits<std::size_t>::max()) {
            malformed("Event row index exceeds the platform limit");
        }
        out = static_cast<std::size_t>(row);
    }

    static void readRow(std::size_t &out, std::uint64_t delta, IdColumns &ids) {
        read(out, ids.link.row.decode(delta));
    }

    template <class T> void read(EventRef<T> &out, const fb::Ref *ref, ReferenceIds &ids) {
        read(out.collection, ref->collection());
        read(out.row, ids.row.decode(ref->row_delta()));
        out.unresolvedCollectionId = ids.collection.decode(ref->unresolved_collection_id_delta());
    }

    template <class T> void readRow(EventRef<T> &out, const fb::Ref *ref, IdColumns &ids) {
        read(out, ref, ids.link);
    }

    template <class T>
    void read(std::optional<EventRef<T>> &out, const fb::Ref *ref, ReferenceIds &ids) {
        if (ref) {
            read(out.emplace(), ref, ids);
        }
    }

    static void read(Vec3 &out, const fb::Vec3 *p) { out = point(*p); }

    void read(std::optional<DetectorElementKey> &out, const fb::Element *element, IdColumns &ids) {
        if (element) {
            auto &key = out.emplace();
            read(key.readout, element->readout());
            key.id = ids.element.decode(element->id_delta());
        }
    }

    void read(EventAttributes::value_type &out, const fb::Attribute *a) {
        read(out.first, a->key());
        read(out.second, a->value());
    }

    void read(EventValue &out, const fb::Value *v) {
        if (++depth_ > maxDepth) {
            malformed("Event metadata nesting limit exceeded");
        }
        const auto boolean = v->boolean();
        const auto integer = v->signed_integer();
        const auto natural = v->unsigned_integer();
        const auto real = v->real();
        if (boolean.has_value() + integer.has_value() + natural.has_value() + real.has_value() +
                (v->text() != nullptr) + (v->array() != nullptr) + (v->object() != nullptr) >
            1) {
            malformed("Ambiguous event metadata value");
        }
        if (boolean) {
            out.value = *boolean;
        } else if (integer) {
            out.value = *integer;
        } else if (natural) {
            out.value = *natural;
        } else if (real) {
            out.value = *real;
        } else if (v->text()) {
            read(out.value.emplace<std::string>(), v->text());
        } else if (v->array()) {
            read(out.value.emplace<EventValue::Array>(), v->array());
        } else if (v->object()) {
            read(out.value.emplace<EventValue::Object>(), v->object());
        }
        --depth_;
    }

    static void readRow(EventObjectId &out, const fb::ObjectId *id, IdColumns &ids) {
        out.collectionId = ids.collection.decode(id->collection_id_delta());
        out.index = std::bit_cast<std::int32_t>(ids.index.decode(id->index_delta()));
    }

    void readRow(EventSourceCollection &out, const fb::SourceCollection *c, IdColumns &ids) {
        read(out.name, c->name());
        read(out.type, c->type());
        out.id = ids.collection.decode(c->id_delta());
        out.schemaVersion = c->schema_version();
        read(out.subset, c->subset());
        read(out.untypedRows, c->untyped_rows());
        read(out.attributes, c->attributes());
    }

    void readRow(EventHit &out, const fb::Hit *h, IdColumns &ids) {
        const auto shapes = (h->position() != nullptr) + (h->segment() != nullptr) +
                            (h->box() != nullptr) + (h->drift_circle() != nullptr);
        if (shapes > 1) {
            malformed("Ambiguous hit shape");
        }
        if (const auto *p = h->position()) {
            out.shape = point(*p);
        } else if (const auto *s = h->segment()) {
            out.shape = EventSegment{point(s->start()), point(s->end())};
        } else if (const auto *b = h->box()) {
            out.shape = EventBox{point(b->center()), point(b->dimensions())};
        } else if (const auto *c = h->drift_circle()) {
            out.shape = EventDriftCircle{point(c->center()), c->radius(), point(c->axis())};
        }
        read(out.channelId, h->channel_id(), ids.cell.decode(h->channel_id_delta()));
        read(out.element, h->element(), ids);
        read(out.sourceId, h->source_id());
        out.time = h->time();
        out.energyDeposit = h->energy_deposit();
        read(out.particle, h->particle(), ids.link);
        out.circular = h->circular();
        read(out.attributes, h->attributes());
    }

    void read(TrackParameters &out, const fb::Parameters *p) {
        read(out.position, p->position());
        read(out.momentum, p->momentum());
        read(out.direction, p->direction());
        out.time = p->time();
    }

    void readRow(EventTrackState &out, const fb::State *s, IdColumns &ids) {
        if (s->parameters() && s->helix()) {
            malformed("Ambiguous track state parameters");
        }
        if (s->parameters()) {
            read(out.parameters.emplace<TrackParameters>(), s->parameters());
        } else if (const auto *h = s->helix()) {
            auto &helix = out.parameters.emplace<HelixParameters>();
            helix.location = h->location();
            read(helix.referencePoint, h->reference_point());
            helix.d0 = h->d0();
            helix.z0 = h->z0();
            helix.phi = h->phi();
            helix.omega = h->omega();
            helix.tanLambda = h->tan_lambda();
            helix.time = h->time();
        }
        out.flags = {s->measurement(), s->outlier(), s->hole(), s->material()};
        out.location = static_cast<StateLocation>(s->location());
        read(out.hit, s->hit(), ids.link);
        read(out.element, s->element(), ids);
        read(out.attributes, s->attributes());
    }

    void read(EventTrack &out, const fb::Track *t) {
        out.charge = t->charge();
        out.chi2 = t->chi2();
        out.ndof = t->ndof();
        out.momentum = t->momentum();
        out.pt = t->pt();
        out.d0 = t->d0();
        out.z0 = t->z0();
        out.dca = t->dca();
        read(out.attributes, t->attributes());
        read(out.trajectory, t->trajectory());
        if (t->reference() && t->phoenix()) {
            malformed("Ambiguous track reference");
        }
        if (t->reference()) {
            read(out.reference.emplace<TrackParameters>(), t->reference());
        } else if (const auto *p = t->phoenix()) {
            out.reference =
                PhoenixTrackParameters{p->d0(), p->z0(), p->phi(), p->theta(), p->q_over_p()};
        }
        read(out.states, t->states());
        read(out.hits, t->hits());
        read(out.segments, t->segments());
    }

    void read(EventVertex::TrackGroup &out, const fb::TrackGroup *group) {
        read(out.collection, group->collection());
        read(out.rows, group->row_deltas());
    }

    void readRow(EventVertex &out, const fb::Vertex *v, IdColumns &ids) {
        read(out.position, v->position());
        read(out.attributes, v->attributes());
        read(out.tracks, v->tracks());
        read(out.particles, v->particles());
        read(out.associatedParticle, v->associated_particle(), ids.link);
    }

    void read(EventCollection<EventCaloDeposit> &out, const fb::CaloCells *cells) {
        read(out.name, cells->name());
        const auto count = cells->energy()->size();
        budget_.charge<EventCaloDeposit>(count);
        auto &rows = out.rows;
        rows.resize(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            rows[i].energy = cells->energy()->Get(i);
        }
        column(cells->eta(), count, [&](auto i, double v) { rows[i].direction.eta = v; });
        column(cells->phi(), count, [&](auto i, double v) { rows[i].direction.phi = v; });
        column(cells->theta(), count, [&](auto i, double v) { rows[i].direction.theta = v; });
        column(cells->radius(), count, [&](auto i, double v) { rows[i].display.radius = v; });
        column(cells->z(), count, [&](auto i, double v) { rows[i].display.z = v; });
        column(cells->side(), count, [&](auto i, double v) { rows[i].display.side = v; });
        column(cells->length(), count, [&](auto i, double v) { rows[i].display.length = v; });
        column(cells->time(), count, [&](auto i, double v) { rows[i].time = v; });
        if (const auto *ids = cells->cell_id()) {
            std::string_view bytes{reinterpret_cast<const char *>(ids->bytes()->data()),
                                   ids->bytes()->size()};
            column(ids->lengths(), ids->rows(), count, [&](auto i, std::uint32_t length) {
                if (length > bytes.size()) {
                    malformed("Truncated calorimeter cell ID");
                }
                budget_.charge<char>(length);
                rows[i].cellId = bytes.substr(0, length);
                bytes.remove_prefix(length);
            });
            if (!bytes.empty()) {
                malformed("Trailing calorimeter cell ID bytes");
            }
        }
        IdColumns ids;
        column(cells->cell_id_delta(), count,
               [&](auto i, auto v) { readNumericId(rows[i].cellId, ids.cell.decode(v)); });
        column(cells->position(), count, [&](auto i, auto v) { read(rows[i].position, v); });
        column(cells->element(), count, [&](auto i, auto v) { read(rows[i].element, v, ids); });
        if (const auto *extras = cells->extras()) {
            std::uint32_t next{};
            for (const auto *extra : *extras) {
                const auto row = extra->row();
                if (row < next || row >= count) {
                    malformed("Invalid calorimeter cell extra index");
                }
                next = row + 1;
                read(rows[row].attributes, extra->attributes());
                read(rows[row].contributions, extra->contributions());
            }
        }
    }

    void readRow(EventCaloContribution &out, const fb::Contribution *c, IdColumns &ids) {
        out.energy = c->energy();
        out.time = c->time();
        out.stepLength = c->step_length();
        read(out.stepPosition, c->step_position());
        out.pdg = c->pdg();
        read(out.attributes, c->attributes());
        read(out.particle, c->particle(), ids.link);
    }

    void readRow(EventCaloCluster &out, const fb::Cluster *c, IdColumns &ids) {
        out.energy = c->energy();
        out.direction = {c->phi(), c->eta(), c->theta()};
        out.display = {c->radius(), c->z(), c->side(), c->length()};
        read(out.cellId, c->cell_id(), ids.cell.decode(c->cell_id_delta()));
        read(out.position, c->position());
        out.time = c->time();
        out.intrinsicTheta = c->intrinsic_theta();
        out.intrinsicPhi = c->intrinsic_phi();
        read(out.attributes, c->attributes());
        read(out.hits, c->hits());
        if (c->weights()) {
            if (!out.hits) {
                malformed("Calorimeter weights without hits");
            }
            budget_.charge<std::optional<double>>(out.hits->size());
            out.weights.resize(out.hits->size());
            column(c->weights(), out.weights.size(), [&](auto i, double v) { out.weights[i] = v; });
        }
        read(out.clusters, c->clusters());
    }

    void read(EventCaloPlane &out, const fb::Plane *p) {
        read(out.name, p->name());
        read(out.normal, p->normal());
        out.distance = p->distance();
        read(out.attributes, p->attributes());
        read(out.cells, p->cells());
    }

    void readRow(EventPlanarCell &out, const fb::PlanarCell *c, IdColumns &ids) {
        out.position = {c->position()->x(), c->position()->y()};
        out.cellSize = c->cell_size();
        out.energy = c->energy();
        read(out.cellId, c->cell_id(), ids.cell.decode(c->cell_id_delta()));
        read(out.attributes, c->attributes());
    }

    void readRow(EventIrregularCell &out, const fb::IrregularCell *c, IdColumns &ids) {
        if (c->corners()->size() != out.corners.size()) {
            malformed("Expected eight calorimeter cell corners");
        }
        auto it = out.corners.begin();
        for (const auto *corner : *c->corners()) {
            read(*it++, corner);
        }
        out.energy = c->energy();
        read(out.cellId, c->cell_id(), ids.cell.decode(c->cell_id_delta()));
        read(out.attributes, c->attributes());
    }

    void read(EventJet &out, const fb::Jet *j) {
        out.direction = {j->phi(), j->eta(), j->theta()};
        out.energy = j->energy();
        out.et = j->et();
        out.pt = j->pt();
        out.originX = j->origin_x();
        out.originY = j->origin_y();
        out.originZ = j->origin_z();
        read(out.attributes, j->attributes());
    }

    void read(EventMissingEnergy &out, const fb::MissingEnergy *m) {
        out.etx = m->etx();
        out.ety = m->ety();
        read(out.attributes, m->attributes());
    }

    void read(EventParticle &out, const fb::Particle *p) {
        out.energy = p->energy();
        out.eta = p->eta();
        out.phi = p->phi();
        out.pt = p->pt();
        read(out.attributes, p->attributes());
        read(out.tracks, p->tracks());
        read(out.clusters, p->clusters());
    }

    void readRow(EventReconstructedParticle &out, const fb::ReconstructedParticle *p,
                 IdColumns &ids) {
        out.pdg = p->pdg();
        out.mass = p->mass();
        out.charge = p->charge();
        out.energy = p->energy();
        read(out.momentum, p->momentum());
        read(out.referencePoint, p->reference_point());
        read(out.attributes, p->attributes());
        read(out.tracks, p->tracks());
        read(out.clusters, p->clusters());
        read(out.startVertex, p->start_vertex(), ids.link);
        read(out.decayVertex, p->decay_vertex(), ids.decayVertex);
        read(out.particles, p->particles());
    }

    void read(EventMCParticle &out, const fb::MCParticle *p) {
        out.pdg = p->pdg();
        out.mass = p->mass();
        out.charge = p->charge();
        out.time = p->time();
        read(out.momentum, p->momentum());
        read(out.vertex, p->vertex());
        read(out.endpoint, p->endpoint());
        read(out.attributes, p->attributes());
        read(out.parents, p->parents());
        read(out.daughters, p->daughters());
    }

  public:
    explicit EventReader(EventBudget &budget) : budget_(budget) {}

    void read(EventData &out, const fb::Event &event) {
        read(out.key, event.key());
        read(out.runNumber, event.run_number());
        read(out.eventNumber, event.event_number());
        out.timeStamp = event.time_stamp();
        read(out.detectorRevision, event.detector_revision());
        read(out.headerAttributes, event.header_attributes());
        read(out.attributes, event.attributes());
        read(out.sourceCollections, event.source_collections());
        read(out.hits, event.hits());
        read(out.tracks, event.tracks());
        read(out.vertices, event.vertices());
        read(out.caloClusters, event.calo_clusters());
        read(out.caloCells, event.calo_cells());
        read(out.caloContributions, event.calo_contributions());
        read(out.planarCaloCells, event.planar_calo_cells());
        read(out.irregularCaloCells, event.irregular_calo_cells());
        read(out.jets, event.jets());
        read(out.missingEnergy, event.missing_energy());
        read(out.muons, event.muons());
        read(out.electrons, event.electrons());
        read(out.photons, event.photons());
        read(out.reconstructedParticles, event.reconstructed_particles());
        read(out.mcParticles, event.mc_particles());
    }
};

} // namespace

std::shared_ptr<EventData> decodeEventFlatBuffer(std::span<const std::byte> bytes,
                                                 std::size_t &remaining) {
    // Raw payloads can start at any byte in a range response. The generated
    // accessors need an aligned base even when all relative offsets are valid.
    std::vector<std::uint64_t> aligned;
    if (reinterpret_cast<std::uintptr_t>(bytes.data()) % alignof(std::uint64_t)) {
        aligned.resize((bytes.size() + 7) / 8);
        std::memcpy(aligned.data(), bytes.data(), bytes.size());
        bytes = std::as_bytes(std::span{aligned}).first(bytes.size());
    }
    const auto *data = reinterpret_cast<const std::uint8_t *>(bytes.data());
    flatbuffers::Verifier::Options options;
    // Nested objects alternate between Attribute and Value tables.
    options.max_depth = 2 * maxDepth + 16;
    options.max_tables = sceneBudget / 32;
    flatbuffers::Verifier verifier(data, bytes.size(), options);
    if (bytes.size() < 12 ||
        flatbuffers::ReadScalar<flatbuffers::uoffset_t>(data) != bytes.size() - 4 ||
        !fb::VerifySizePrefixedEventBuffer(verifier)) {
        malformed("Invalid event FlatBuffer");
    }
    const auto *root = fb::GetSizePrefixedEvent(data);
    if ((root->required_features() & ~event_record::supportedFeatures) != 0) {
        unsupported("Unsupported event payload features");
    }
    EventBudget budget(remaining);
    auto event = std::make_shared<EventData>();
    EventReader{budget}.read(*event, *root);
    if (validateEvent(*event) != root->required_features()) {
        malformed("Inconsistent event payload features");
    }
    remaining -= budget.used();
    return event;
}

} // namespace nodehammer::detail
