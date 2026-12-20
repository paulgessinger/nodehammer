#include <nodehammer/edm4hep_json.hpp>

#include "diagnostic_codes.hpp"
#include "event_json.hpp"

#include <charconv>
#include <unordered_map>
#include <utility>

namespace nodehammer {
namespace {

using event_json::Json;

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

class Reader : public event_json::Context {
  public:
    explicit Reader(DiagnosticList &diags)
        : Context{codes::kFatalEdm4hepJson, "EDM4hep JSON"}, diags_(diags) {}

    void event(Json &j, EventScene &scene) {
        // Collections may have arbitrary names. Index all IDs before reading
        // any relations, including forward references and empty subsets.
        targets_.clear();
        std::vector<Json> data;
        for (auto &[name, envelope] : j.items()) {
            path = scene.key + "/" + name;
            if (name == "edm4hepVersion" || name == "podioVersion") {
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
                    (void)target(oid, kind);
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
                        if (h.contains("timeStamp")) {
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
                    diags_.info(codes::kInfoUntypedEventCollection,
                                "Retained untyped collection " + source.type, path);
                    auto &extra = source.untypedRows.emplace();
                    extra.reserve(rows.size());
                    for (const auto &row : rows) {
                        extra.push_back(attribute(row));
                    }
                    break;
                }
            }
            rows = nullptr;
        }
        sampleTracks(scene);
    }

  private:
    struct Target {
        std::string name;
        Kind kind;
        std::size_t count;
        bool subset;
    };
    DiagnosticList &diags_;
    std::unordered_map<std::uint32_t, Target> targets_;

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

    std::optional<std::int32_t> optionalInt(Json &j, const char *key) const {
        if (!j.contains(key)) {
            return {};
        }
        return integer<std::int32_t>(take(j, key));
    }

    EventPoint point(const Json &p) const {
        object(p);
        return {number(p.at("x")), number(p.at("y")), number(p.at("z"))};
    }

    std::optional<EventPoint> optionalPoint(Json &j, const char *key) const {
        if (!j.contains(key)) {
            return {};
        }
        return point(take(j, key));
    }

    EventObjectId objectId(const Json &j) const {
        object(j);
        const auto index = integer<std::int32_t>(j.at("index"));
        if (index < 0) {
            fail("Negative index in a collection relation");
        }
        return {integer<std::uint32_t>(j.at("collectionID")), static_cast<std::uint32_t>(index)};
    }

    const Target *target(EventObjectId oid, Kind expected) const {
        const auto it = targets_.find(oid.collectionId);
        const bool known =
            it != targets_.end() && !it->second.subset && it->second.kind == expected;
        if (!known || oid.index >= it->second.count) {
            diags_.warn(codes::kWarnMissingEventTarget,
                        "Unresolved link to " + std::to_string(oid.collectionId) + ":" +
                            std::to_string(oid.index),
                        path);
        }
        return known ? &it->second : nullptr;
    }

    template <class T> EventRef<T> ref(const Json &j, Kind expected) const {
        auto oid = objectId(j);
        if (const auto *coll = target(oid, expected)) {
            return {coll->name, oid.index};
        }
        return {{}, oid.index, oid.collectionId};
    }

    template <class T>
    void links(Json &j, const char *key, Kind expected,
               std::optional<std::vector<EventRef<T>>> &out) const {
        if (!j.contains(key)) {
            return;
        }
        const auto values = take(j, key);
        array(values);
        auto &refs = out.emplace();
        refs.reserve(values.size());
        for (const auto &item : values) {
            refs.push_back(ref<T>(item, expected));
        }
    }

    template <class T>
    void link(Json &j, const char *key, Kind expected, std::optional<EventRef<T>> &out) const {
        if (!j.contains(key)) {
            return;
        }
        // podio emits single relations as an ObjectID or a one-element array.
        const auto value = take(j, key);
        if (value.is_array() && value.size() != 1) {
            fail("Expected a single object reference");
        }
        const auto &item = value.is_array() ? value.front() : value;
        object(item);
        const auto index = integer<std::int32_t>(item.at("index"));
        if (index == -1 || index == -2) {
            return; // podio untracked / unavailable
        }
        out = ref<T>(item, expected);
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

    void read(Json &j, EventHit &hit) const {
        hit.channelId = identifier(j, "cellID");
        hit.shape = point(take(j, "position"));
        hit.time = optional(j, "time");
        hit.energyDeposit = optional(j, "eDep");
        link(j, "particle", Kind::MC, hit.particle);
    }

    void read(Json &j, EventTrack &track) const {
        links(j, "trackerHits", Kind::Hit, track.hits);
        links(j, "tracks", Kind::Track, track.segments);
        if (j.contains("trackStates")) {
            auto states = take(j, "trackStates");
            array(states);
            auto &out = track.states.emplace();
            out.reserve(states.size());
            for (auto &v : states) {
                object(v);
                auto &state = out.emplace_back();
                state.location = optionalInt(v, "location");
                state.referencePoint = optionalPoint(v, "referencePoint");
                state.d0 = optional(v, "D0");
                state.z0 = optional(v, "Z0");
                state.phi = optional(v, "phi");
                state.omega = optional(v, "omega");
                state.tanLambda = optional(v, "tanLambda");
                state.time = optional(v, "time");
                state.attributes = attributes(v);
            }
        }
    }

    void read(Json &j, EventVertex &v) const {
        v.position = point(take(j, "position"));
        links(j, "particles", Kind::Reconstructed, v.particles);
        link(j, "associatedParticle", Kind::Reconstructed, v.associatedParticle);
    }

    void read(Json &j, EventCaloDeposit &cell) const {
        cell.energy = number(take(j, "energy"));
        cell.cellId = identifier(j, "cellID");
        cell.time = optional(j, "time");
        cell.position = optionalPoint(j, "position");
        links(j, "contributions", Kind::Contribution, cell.contributions);
        if (!cell.position && !cell.cellId) {
            fail("Calorimeter hit needs a position or cell ID");
        }
    }

    void read(Json &j, EventCaloContribution &c) const {
        c.energy = number(take(j, "energy"));
        c.pdg = optionalInt(j, "PDG");
        c.time = optional(j, "time");
        c.stepLength = optional(j, "stepLength");
        c.stepPosition = optionalPoint(j, "stepPosition");
        link(j, "particle", Kind::MC, c.particle);
    }

    void read(Json &j, EventCaloCluster &cluster) const {
        cluster.energy = number(take(j, "energy"));
        cluster.position = optionalPoint(j, "position");
        cluster.intrinsicTheta = optional(j, "iTheta");
        // Earlier schemas called the intrinsic azimuth phi.
        cluster.intrinsicPhi = optional(j, j.contains("iPhi") ? "iPhi" : "phi");
        links(j, "hits", Kind::Cell, cluster.hits);
        links(j, "clusters", Kind::Cluster, cluster.clusters);
    }

    void read(Json &j, EventReconstructedParticle &p) const {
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

    void read(Json &j, EventMCParticle &p) const {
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

    void sampleTracks(EventScene &scene) const {
        for (auto &c : scene.tracks) {
            for (std::size_t i = 0; i < c.rows.size(); ++i) {
                auto &track = c.rows[i];
                if (track.hits) {
                    track.samples.reserve(track.hits->size());
                    for (const auto &ref : *track.hits) {
                        const auto *hit = resolve(scene.hits, ref);
                        const auto *p = hit ? std::get_if<EventPoint>(&hit->shape) : nullptr;
                        if (!p) {
                            // Never draw a segment across a missing measurement.
                            track.samples.clear();
                            break;
                        }
                        track.samples.push_back(*p);
                    }
                }
                if (track.samples.size() < 2) {
                    diags_.info(codes::kInfoTrackWithoutSegment, "Track has no sampled segment",
                                scene.key + "/" + c.name + "[" + std::to_string(i) + "]");
                }
            }
        }
    }
};

} // namespace

Edm4hepResult fromEdm4hepJson(std::string_view json) {
    Edm4hepResult result;
    Reader reader(result.diags);
    event_json::readEventMap(json, reader, result.events,
                             [&](Json &j, EventScene &scene) { reader.event(j, scene); });
    return result;
}

} // namespace nodehammer
