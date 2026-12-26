#include <nodehammer/edm4hep_json.hpp>

#include "diagnostic_codes.hpp"
#include "event_json.hpp"

#include <charconv>
#include <map>
#include <unordered_map>
#include <utility>

namespace nodehammer {
namespace {

using namespace detail;
using event_json::Json;

bool versionField(std::string_view name) {
    return name == "edm4hepVersion" || name == "podioVersion";
}

enum class Kind {
    Header,
    Hit,
    Track,
    Vertex,
    Cell,
    Contribution,
    Cluster,
    Reconstructed,
    MC,
    Other
};

Kind collectionKind(std::string_view type) {
    if (!type.starts_with("edm4hep::") || !type.ends_with("Collection")) {
        return Kind::Other;
    }
    type.remove_prefix(std::string_view("edm4hep::").size());
    type.remove_suffix(std::string_view("Collection").size());
    if (type == "EventHeader") {
        return Kind::Header;
    }
    if (type == "TrackerHit" || type == "TrackerHit3D" || type == "TrackerHitPlane" ||
        type == "SenseWireHit" || type == "SimTrackerHit") {
        return Kind::Hit;
    }
    if (type == "Track") {
        return Kind::Track;
    }
    if (type == "Vertex") {
        return Kind::Vertex;
    }
    if (type == "CalorimeterHit" || type == "SimCalorimeterHit") {
        return Kind::Cell;
    }
    if (type == "CaloHitContribution") {
        return Kind::Contribution;
    }
    if (type == "Cluster") {
        return Kind::Cluster;
    }
    if (type == "ReconstructedParticle") {
        return Kind::Reconstructed;
    }
    if (type == "MCParticle") {
        return Kind::MC;
    }
    return Kind::Other;
}

class Reader : public event_json::ReadContext {
  public:
    explicit Reader(DiagnosticList &diagnostics)
        : ReadContext{{codes::kFatalEdm4hepJson, "EDM4hep JSON"}, diagnostics} {}

    void event(Json &j, EventData &scene) {
        // Collections may have arbitrary names. Index all IDs before reading
        // any relations, including forward references and empty subsets.
        targets_.clear();
        std::vector<Json> data;
        for (auto &[name, envelope] : j.items()) {
            path = scene.key + "/" + name;
            if (versionField(name)) {
                scene.attributes.emplace_back(name, attribute(envelope));
                continue;
            }
            object(envelope);
            auto &source = scene.sourceCollections.emplace_back();
            source.name = name;
            source.id = integer<std::uint32_t>(take(envelope, "collID"));
            source.type = take(envelope, "collType").get<std::string>();
            if (source.type.empty()) {
                fail("Empty collection type");
            }
            if (envelope.contains("collSchemaVersion")) {
                source.schemaVersion = integer<std::uint32_t>(take(envelope, "collSchemaVersion"));
            }
            if (envelope.contains("isSubsetColl") && take(envelope, "isSubsetColl").get<bool>()) {
                source.subset.emplace();
            }
            auto &rows = data.emplace_back(take(envelope, "collection"));
            array(rows);
            source.attributes = attributes(envelope);
            Target target{name, collectionKind(source.type), rows.size(),
                          source.subset.has_value()};
            if (!targets_.try_emplace(source.id, std::move(target)).second) {
                fail("Duplicate collection ID " + std::to_string(source.id));
            }
        }

        bool hasHeader = false;
        for (std::size_t slot = 0; slot < data.size(); ++slot) {
            auto &source = scene.sourceCollections.at(slot);
            auto &rows = data[slot];
            path = scene.key + "/" + source.name;
            const auto kind = targets_.at(source.id).kind;
            if (source.subset) {
                auto &ids = *source.subset;
                ids.reserve(rows.size());
                const auto base = path;
                for (const auto &row : rows) {
                    path = base + "[" + std::to_string(ids.size()) + "]";
                    const auto oid = objectId(row);
                    (void)target(oid, kind, "subset");
                    ids.push_back(oid);
                }
            } else {
                switch (kind) {
                case Kind::Header:
                    if (!rows.empty()) {
                        if (hasHeader || rows.size() != 1) {
                            fail("Expected at most one event header");
                        }
                        hasHeader = true;
                        auto &h = rows.front();
                        object(h);
                        scene.runNumber = identifier(h, "runNumber");
                        scene.eventNumber = identifier(h, "eventNumber");
                        if (hasValue(h, "timeStamp")) {
                            scene.timeStamp = integer<std::uint64_t>(take(h, "timeStamp"));
                        }
                        scene.headerAttributes = attributes(h);
                    }
                    break;
                case Kind::Hit:
                    collection(source, rows, scene.hits);
                    break;
                case Kind::Track:
                    collection(source, rows, scene.tracks);
                    break;
                case Kind::Vertex:
                    collection(source, rows, scene.vertices);
                    break;
                case Kind::Cell:
                    collection(source, rows, scene.caloCells);
                    break;
                case Kind::Contribution:
                    collection(source, rows, scene.caloContributions);
                    break;
                case Kind::Cluster:
                    collection(source, rows, scene.caloClusters);
                    break;
                case Kind::Reconstructed:
                    collection(source, rows, scene.reconstructedParticles);
                    break;
                case Kind::MC:
                    collection(source, rows, scene.mcParticles);
                    break;
                case Kind::Other:
                    diags.info(codes::kInfoUntypedEventCollection,
                               "Retained untyped collection " + source.type, path);
                    auto &extra = source.untypedRows.emplace();
                    extra.reserve(rows.size());
                    for (const auto &row : rows) {
                        extra.push_back(attribute(row));
                    }
                    break;
                }
            }
            reportMissingLinks();
            rows = nullptr;
        }
    }

  private:
    struct Target {
        std::string name;
        Kind kind;
        std::size_t count;
        bool subset;
    };
    std::unordered_map<std::uint32_t, Target> targets_;

    // A filtered calorimeter can have millions of links to one dropped
    // collection. Keep a count and one example per relation and target ID
    // while reading a source collection. Relation names are string literals.
    struct MissingLinks {
        std::size_t count{};
        std::int32_t firstIndex{};
        std::string firstPath;
    };
    std::map<std::pair<std::string_view, std::uint32_t>, MissingLinks> missing_;

    void reportMissingLinks() {
        for (const auto &[key, missing] : missing_) {
            const auto &[relation, id] = key;
            diags.warn(codes::kWarnMissingEventTarget,
                       std::to_string(missing.count) + " unresolved " +
                           (missing.count == 1 ? "link" : "links") + " in " +
                           std::string(relation) + ", first target " + std::to_string(id) + ":" +
                           std::to_string(missing.firstIndex),
                       missing.firstPath);
        }
        missing_.clear();
    }

    template <class T> T integer(const Json &v) const {
        // In particular, never route a large cell ID through a double or
        // silently narrow a negative ObjectID index to an unsigned value.
        if (v.is_number_unsigned()) {
            const auto n = v.get<std::uint64_t>();
            if (!std::in_range<T>(n)) {
                fail("Unsigned integer out of range");
            }
            return static_cast<T>(n);
        }
        if (v.is_number_integer()) {
            const auto n = v.get<std::int64_t>();
            if (!std::in_range<T>(n)) {
                fail("Signed integer out of range");
            }
            return static_cast<T>(n);
        }
        if (!v.is_string()) {
            fail("Expected an integer or decimal string");
        }
        const auto &text = v.get_ref<const std::string &>();
        T result{};
        const auto *end = text.data() + text.size();
        const auto [ptr, ec] = std::from_chars(text.data(), end, result);
        if (ec != std::errc{} || ptr != end) {
            fail("Invalid or out-of-range integer");
        }
        return result;
    }

    std::optional<std::string> identifier(Json &j, const char *key) const {
        if (!j.contains(key)) {
            return {};
        }
        auto value = take(j, key);
        const auto numeric = integer<std::uint64_t>(value);
        return value.is_string() ? value.get<std::string>() : std::to_string(numeric);
    }

    CellId cellId(Json &j) const {
        if (!j.contains("cellID")) {
            return {};
        }
        auto value = take(j, "cellID");
        const auto numeric = integer<std::uint64_t>(value);
        if (value.is_string()) {
            const auto &text = value.get_ref<const std::string &>();
            if (text.size() > 1 && text.front() == '0') {
                return text;
            }
        }
        return numeric;
    }

    std::optional<std::int32_t> optionalInt(Json &j, const char *key) const {
        if (!hasValue(j, key)) {
            return {};
        }
        return integer<std::int32_t>(take(j, key));
    }

    EventPoint point(const Json &p) const {
        object(p);
        return {number(p.at("x")), number(p.at("y")), number(p.at("z"))};
    }

    std::optional<EventPoint> optionalPoint(Json &j, const char *key) const {
        if (!hasValue(j, key)) {
            return {};
        }
        return point(take(j, key));
    }

    EventObjectId objectId(const Json &j) const {
        object(j);
        const auto index = integer<std::int32_t>(j.at("index"));
        if (index < -2) {
            fail("Invalid index in a collection relation");
        }
        return {integer<std::uint32_t>(j.at("collectionID")), index};
    }

    const Target *target(EventObjectId oid, Kind expected, std::string_view relation) {
        const auto it = targets_.find(oid.collectionId);
        const bool known = oid.index >= 0 && it != targets_.end() && !it->second.subset &&
                           it->second.kind == expected;
        if (!known || std::cmp_greater_equal(oid.index, it->second.count)) {
            auto &missing = missing_[{relation, oid.collectionId}];
            if (missing.count == 0) {
                missing.firstPath = path;
                missing.firstIndex = oid.index;
            }
            ++missing.count;
        }
        return known ? &it->second : nullptr;
    }

    template <class T>
    std::optional<EventRef<T>> ref(EventObjectId oid, Kind expected, std::string_view relation) {
        const auto *coll = target(oid, expected, relation);
        if (oid.index < 0) {
            return {};
        }
        const auto index = static_cast<std::size_t>(oid.index);
        if (coll) {
            return EventRef<T>{coll->name, index};
        }
        return EventRef<T>{{}, index, oid.collectionId};
    }

    template <class T>
    void links(Json &j, const char *key, Kind expected,
               std::optional<std::vector<EventRef<T>>> &out) {
        if (!j.contains(key)) {
            return;
        }
        const auto values = take(j, key);
        array(values);
        // [] is known empty. A nonempty list of unavailable podio objects
        // conveys no membership information, so leave the optional absent.
        if (values.empty()) {
            out.emplace();
        }
        for (const auto &item : values) {
            if (auto reference = ref<T>(objectId(item), expected, key)) {
                if (!out) {
                    out.emplace().reserve(values.size());
                }
                out->push_back(std::move(*reference));
            }
        }
    }

    template <class T>
    void link(Json &j, const char *key, Kind expected, std::optional<EventRef<T>> &out) {
        if (!j.contains(key)) {
            return;
        }
        // podio emits single relations as an ObjectID or a one-element array.
        const auto value = take(j, key);
        if (value.is_array() && value.size() != 1) {
            fail("Expected a single object reference");
        }
        const auto oid = objectId(value.is_array() ? value.front() : value);
        // An unavailable optional single relation is normal.
        if (oid.index >= 0) {
            out = ref<T>(oid, expected, key);
        }
    }

    template <class T>
    void collection(const EventSourceCollection &source, Json &rows,
                    std::vector<EventCollection<T>> &out) {
        auto &c = out.emplace_back();
        c.name = source.name;
        c.rows.reserve(rows.size());
        const auto base = path;
        for (auto &j : rows) {
            path = base + "[" + std::to_string(c.rows.size()) + "]";
            object(j);
            auto &row = c.rows.emplace_back();
            read(j, row);
            row.attributes = attributes(j);
            j = nullptr;
        }
    }

    void read(Json &j, EventHit &hit) {
        hit.channelId = cellId(j);
        hit.shape = point(take(j, "position"));
        hit.time = optional(j, "time");
        hit.energyDeposit = optional(j, "eDep");
        link(j, "particle", Kind::MC, hit.particle);
    }

    void read(Json &j, EventTrack &track) {
        track.chi2 = optional(j, "chi2");
        track.ndof = optional(j, "ndf");
        links(j, "trackerHits", Kind::Hit, track.hits);
        links(j, "tracks", Kind::Track, track.segments);
        if (j.contains("trackStates")) {
            auto states = take(j, "trackStates");
            array(states);
            auto &out = track.states.emplace();
            out.reserve(states.size());
            for (auto &v : states) {
                object(v);
                auto &row = out.emplace_back();
                auto &state = row.parameters.emplace<HelixParameters>();
                state.location = optionalInt(v, "location");
                state.referencePoint = optionalPoint(v, "referencePoint");
                state.d0 = optional(v, "D0");
                state.z0 = optional(v, "Z0");
                state.phi = optional(v, "phi");
                state.omega = optional(v, "omega");
                state.tanLambda = optional(v, "tanLambda");
                state.time = optional(v, "time");
                row.attributes = attributes(v);
                switch (state.location.value_or(0)) {
                case 1:
                    row.location = StateLocation::InteractionPoint;
                    break;
                case 2:
                    row.location = StateLocation::FirstHit;
                    break;
                case 3:
                    row.location = StateLocation::LastHit;
                    break;
                case 4:
                    row.location = StateLocation::Calorimeter;
                    break;
                case 5:
                    row.location = StateLocation::Vertex;
                    break;
                default:
                    break;
                }
            }
        }
    }

    void read(Json &j, EventVertex &v) {
        v.position = point(take(j, "position"));
        links(j, "particles", Kind::Reconstructed, v.particles);
        link(j, "associatedParticle", Kind::Reconstructed, v.associatedParticle);
    }

    void read(Json &j, EventCaloDeposit &cell) {
        cell.energy = number(take(j, "energy"));
        cell.cellId = cellId(j);
        cell.time = optional(j, "time");
        cell.position = optionalPoint(j, "position");
        links(j, "contributions", Kind::Contribution, cell.contributions);
        if (!cell.position && !cell.cellId) {
            fail("Calorimeter hit needs a position or cell ID");
        }
    }

    void read(Json &j, EventCaloContribution &c) {
        c.energy = number(take(j, "energy"));
        c.pdg = optionalInt(j, "PDG");
        c.time = optional(j, "time");
        c.stepLength = optional(j, "stepLength");
        c.stepPosition = optionalPoint(j, "stepPosition");
        link(j, "particle", Kind::MC, c.particle);
    }

    void read(Json &j, EventCaloCluster &cluster) {
        cluster.energy = number(take(j, "energy"));
        cluster.position = optionalPoint(j, "position");
        cluster.intrinsicTheta = optional(j, "iTheta");
        // Earlier schemas called the intrinsic azimuth phi.
        cluster.intrinsicPhi = optional(j, j.contains("iPhi") ? "iPhi" : "phi");
        links(j, "hits", Kind::Cell, cluster.hits);
        links(j, "clusters", Kind::Cluster, cluster.clusters);
    }

    void read(Json &j, EventReconstructedParticle &p) {
        p.pdg = optionalInt(j, "PDG");
        p.charge = optional(j, "charge");
        p.mass = optional(j, "mass");
        p.energy = optional(j, "energy");
        p.momentum = optionalPoint(j, "momentum");
        p.referencePoint = optionalPoint(j, "referencePoint");
        links(j, "tracks", Kind::Track, p.tracks);
        links(j, "clusters", Kind::Cluster, p.clusters);
        links(j, "particles", Kind::Reconstructed, p.particles);
        link(j, "startVertex", Kind::Vertex, p.startVertex);
        link(j, "decayVertex", Kind::Vertex, p.decayVertex);
    }

    void read(Json &j, EventMCParticle &p) {
        p.pdg = optionalInt(j, "PDG");
        p.charge = optional(j, "charge");
        p.mass = optional(j, "mass");
        p.time = optional(j, "time");
        p.momentum = optionalPoint(j, "momentum");
        p.vertex = optionalPoint(j, "vertex");
        p.endpoint = optionalPoint(j, "endpoint");
        links(j, "parents", Kind::MC, p.parents);
        links(j, "daughters", Kind::MC, p.daughters);
    }
};

} // namespace

event_json::Signature event_json::probeEdm4hepCollection(std::string_view name, const Json &value) {
    if (versionField(name) || !value.is_object()) {
        return Signature::None;
    }
    const auto id = value.find("collID");
    const auto type = value.find("collType");
    const auto rows = value.find("collection");
    if (id != value.end() && id->is_number_integer() && type != value.end() && type->is_string() &&
        !type->get_ref<const std::string &>().empty() && rows != value.end() && rows->is_array()) {
        return Signature::Complete;
    }
    // Two envelope fields, one scalar, suggest a broken collection. Phoenix
    // can legitimately use any of these names for its own row arrays.
    if ((id != value.end() && !id->is_array() && (type != value.end() || rows != value.end())) ||
        (type != value.end() && !type->is_array() && (id != value.end() || rows != value.end()))) {
        return Signature::Incomplete;
    }
    return Signature::None;
}

void event_json::readEdm4hepEvent(Json &j, EventData &scene, DiagnosticList &diags) {
    Reader reader(diags);
    try {
        reader.event(j, scene);
    } catch (const Json::exception &e) {
        reader.fail(e.what());
    }
}

Edm4hepResult fromEdm4hepJson(std::string_view json) {
    Edm4hepResult result;
    Reader reader(result.diags);
    event_json::readEventMap(json, reader, result.events,
                             [&](Json &j, EventData &scene) { reader.event(j, scene); });
    return result;
}

} // namespace nodehammer
