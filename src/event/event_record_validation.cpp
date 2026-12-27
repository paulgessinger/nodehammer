#include "event_record_validation.hpp"

#include "diagnostic_codes.hpp"
#include "event_identity.hpp"

#include <array>
#include <cmath>
#include <concepts>
#include <limits>

namespace nodehammer::detail {

[[noreturn]] void malformed(std::string_view message) {
    throw Error(codes::kFatalEventRecord, message, "NHE1");
}

[[noreturn]] void unsupported(std::string_view message) {
    throw Error(codes::kFatalEventRecordVersion, message, "NHE1");
}

namespace {

// FlatBuffers and the native model use the same track state location values.
static_assert(static_cast<int>(StateLocation::Unspecified) == 0 &&
              static_cast<int>(StateLocation::Perigee) == 1 &&
              static_cast<int>(StateLocation::InteractionPoint) == 2 &&
              static_cast<int>(StateLocation::FirstHit) == 3 &&
              static_cast<int>(StateLocation::LastHit) == 4 &&
              static_cast<int>(StateLocation::Calorimeter) == 5 &&
              static_cast<int>(StateLocation::Vertex) == 6);

// Apply the same semantic checks and retained scene limit before encoding
// and after decoding. The decoder also charges allocations before making them.
class EventValidator {
    EventBudget budget_{sceneBudget};
    std::size_t depth_{};
    std::uint64_t required_features_{};

    template <class... T> void fields(const T &...values) { (visit(values), ...); }

    void visit(std::nullptr_t) {}
    void visit(std::monostate) {}
    template <std::integral T> void visit(T) {}

    void visit(double value) {
        static_assert(sizeof(double) == 8 && std::numeric_limits<double>::is_iec559);
        // Metadata doubles keep their original bit patterns.
        if (!depth_ && !std::isfinite(value)) {
            malformed("Non-finite measurement");
        }
    }

    void visit(const std::string &value) { budget_.charge<char>(value.size()); }

    template <class T> void visit(const std::optional<T> &value) {
        if (value) {
            visit(*value);
        }
    }

    template <class... T> void visit(const std::variant<T...> &value) {
        std::visit([&](const auto &v) { visit(v); }, value);
    }

    template <class T, std::size_t N> void visit(const std::array<T, N> &values) {
        for (const auto &v : values) {
            visit(v);
        }
    }

    template <class T> void visit(const std::vector<T> &rows) {
        budget_.charge<T>(rows.size());
        for (const auto &row : rows) {
            visit(row);
        }
    }

    template <class T> void visit(const EventCollection<T> &collection) {
        fields(collection.name, collection.rows);
    }

    template <class T> void visit(const EventRef<T> &ref) {
        visit(ref.collection);
        if (ref.unresolvedCollectionId && !ref.collection.empty()) {
            malformed("Reference has both a collection name and an unresolved ID");
        }
    }

    void visit(const CellId &id) {
        if (const auto *text = id.text()) {
            visit(*text);
        }
    }

    void visit(const EventAttributes::value_type &entry) { fields(entry.first, entry.second); }

    void visit(const EventValue &v) {
        if (++depth_ > maxDepth) {
            malformed("Event attribute nesting exceeds the limit");
        }
        visit(v.value);
        --depth_;
    }

    void visit(const DetectorElementKey &key) {
        fields(key.readout, key.id);
        if (key.readout.empty()) {
            malformed("A detector element needs a readout name");
        }
    }

    void visit(const EventSegment &s) { fields(s.start, s.end); }
    void visit(const EventBox &b) { fields(b.center, b.dimensions); }

    void visit(const EventDriftCircle &circle) {
        fields(circle.center, circle.radius, circle.axis);
        if (circle.radius < 0. || circle.axis == Vec3{}) {
            malformed("Invalid drift radius or wire axis");
        }
        required_features_ |= event_record::driftCircles;
    }

    void visit(const EventHit &h) {
        fields(h.shape, h.channelId, h.element, h.sourceId, h.time, h.energyDeposit, h.particle,
               h.circular, h.attributes);
        if ((!h.element && std::holds_alternative<std::monostate>(h.shape)) ||
            (h.circular && !std::holds_alternative<Vec3>(h.shape))) {
            malformed("Invalid hit shape");
        }
    }

    void visit(const TrackParameters &p) {
        fields(p.position, p.momentum, p.direction, p.time);
        if (p.direction) {
            const auto &[x, y, z] = *p.direction;
            if (p.momentum || std::abs(std::hypot(x, y, z) - 1.) > 1e-12) {
                malformed("Expected a unit track direction without momentum");
            }
        }
    }

    void visit(const HelixParameters &p) {
        fields(p.location, p.referencePoint, p.d0, p.z0, p.phi, p.omega, p.tanLambda, p.time);
    }

    void visit(const EventTrackState &s) {
        fields(s.parameters, s.hit, s.element, s.attributes);
        if (s.location < StateLocation::Unspecified || s.location > StateLocation::Vertex) {
            malformed("Unknown track state location");
        }
        if (s.flags.hole && (s.hit || s.flags.measurement || s.flags.outlier)) {
            malformed("Invalid track hole");
        }
    }

    void visit(const PhoenixTrackParameters &p) { fields(p.d0, p.z0, p.phi, p.theta, p.qOverP); }

    void visit(const EventTrack &t) {
        fields(t.charge, t.chi2, t.ndof, t.momentum, t.pt, t.d0, t.z0, t.dca, t.attributes,
               t.trajectory, t.reference, t.states, t.hits, t.segments);
    }

    void visit(const EventVertex::TrackGroup &group) { fields(group.collection, group.rows); }

    void visit(const EventVertex &v) {
        fields(v.position, v.attributes, v.tracks, v.particles, v.associatedParticle);
    }

    void visit(const EventDirection &d) {
        fields(d.phi, d.eta, d.theta);
        if (d.phi.has_value() != (d.eta || d.theta)) {
            malformed("Invalid event direction");
        }
    }

    void visit(const CaloDisplay &v) { fields(v.radius, v.z, v.side, v.length); }

    void visit(const EventCaloContribution &v) {
        fields(v.energy, v.time, v.stepLength, v.stepPosition, v.pdg, v.attributes, v.particle);
    }

    void visit(const EventCaloDeposit &c) {
        fields(c.energy, c.direction, c.display, c.cellId, c.position, c.time, c.element,
               c.attributes, c.contributions);
        if (!c.position && !c.cellId && !c.direction.phi && !c.element) {
            malformed("Missing calorimeter cell location");
        }
    }

    void visit(const EventCaloCluster &c) {
        fields(c.energy, c.direction, c.display, c.cellId, c.position, c.time, c.intrinsicTheta,
               c.intrinsicPhi, c.attributes, c.hits, c.weights, c.clusters);
        if (!c.weights.empty() && (!c.hits || c.weights.size() != c.hits->size())) {
            malformed("Mismatched calorimeter cluster weights");
        }
    }

    void visit(const EventCaloPlane &p) {
        fields(p.name, p.normal, p.distance, p.attributes, p.cells);
        if (p.normal == Vec3{}) {
            malformed("Invalid calorimeter plane normal");
        }
    }

    void visit(const EventPlanarCell &c) {
        fields(c.position, c.cellSize, c.energy, c.cellId, c.attributes);
    }

    void visit(const EventIrregularCell &c) { fields(c.corners, c.energy, c.cellId, c.attributes); }

    void visit(const EventJet &j) {
        fields(j.direction, j.energy, j.et, j.pt, j.originX, j.originY, j.originZ, j.attributes);
        if (!j.direction.phi) {
            malformed("Missing jet direction");
        }
    }

    void visit(const EventMissingEnergy &m) { fields(m.etx, m.ety, m.attributes); }

    void visit(const EventParticle &p) {
        fields(p.energy, p.eta, p.phi, p.pt, p.attributes, p.tracks, p.clusters);
    }

    void visit(const EventReconstructedParticle &p) {
        fields(p.pdg, p.mass, p.charge, p.energy, p.momentum, p.referencePoint, p.attributes,
               p.tracks, p.clusters, p.startVertex, p.decayVertex, p.particles);
    }

    void visit(const EventMCParticle &p) {
        fields(p.pdg, p.mass, p.charge, p.time, p.momentum, p.vertex, p.endpoint, p.attributes,
               p.parents, p.daughters);
    }

    void visit(const EventObjectId &id) {
        fields(id.collectionId, id.index);
        if (id.index < -2) {
            malformed("Invalid source subset index");
        }
    }

    void visit(const EventSourceCollection &c) {
        fields(c.name, c.type, c.id, c.schemaVersion, c.subset, c.untypedRows, c.attributes);
        if (c.type.empty() || (c.untypedRows && c.subset)) {
            malformed("Invalid source collection");
        }
    }

    template <class Group> void collections(const Group &group) {
        visit(group);
        std::vector<std::string_view> names;
        names.reserve(group.size());
        for (const auto &c : group) {
            names.push_back(c.name);
        }
        std::ranges::sort(names);
        if (std::adjacent_find(names.begin(), names.end()) != names.end()) {
            malformed("Duplicate event collection name");
        }
    }

  public:
    std::uint64_t event(const EventData &v) {
        fields(v.key, v.runNumber, v.eventNumber);
        if (v.key.empty() || !validEventIdentity(v.key) ||
            (v.runNumber && !validEventIdentity(*v.runNumber)) ||
            (v.eventNumber && !validEventIdentity(*v.eventNumber))) {
            malformed("Invalid event identity");
        }
        fields(v.timeStamp, v.detectorRevision, v.headerAttributes, v.attributes);
        if (v.detectorRevision && v.detectorRevision->empty()) {
            malformed("Missing detector revision");
        }
        collections(v.sourceCollections);
        std::vector<std::uint32_t> ids;
        ids.reserve(v.sourceCollections.size());
        for (const auto &c : v.sourceCollections) {
            ids.push_back(c.id);
        }
        std::ranges::sort(ids);
        if (std::adjacent_find(ids.begin(), ids.end()) != ids.end()) {
            malformed("Duplicate source collection ID");
        }
        collections(v.hits);
        collections(v.tracks);
        collections(v.vertices);
        collections(v.caloClusters);
        collections(v.caloCells);
        collections(v.caloContributions);
        collections(v.planarCaloCells);
        collections(v.irregularCaloCells);
        collections(v.jets);
        collections(v.missingEnergy);
        collections(v.muons);
        collections(v.electrons);
        collections(v.photons);
        collections(v.reconstructedParticles);
        collections(v.mcParticles);
        return required_features_;
    }
};

} // namespace

std::uint64_t validateEvent(const EventData &event) { return EventValidator{}.event(event); }

} // namespace nodehammer::detail
