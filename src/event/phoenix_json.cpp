#include <nodehammer/phoenix_json.hpp>

#include "diagnostic_codes.hpp"

#include "event_json.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <initializer_list>
#include <limits>
#include <type_traits>
#include <unordered_set>

namespace nodehammer {
namespace {

using namespace detail;
using event_json::Json;

void checkUnits(const event_json::Context &context, PhoenixUnits units) {
    for (const double scale : {units.lengthToMm, units.energyToGeV, units.timeToNs}) {
        if (!(scale > 0) || !std::isfinite(scale)) {
            context.fail("Phoenix unit scales must be finite and positive");
        }
    }
}

struct Reader : event_json::ReadContext {
    PhoenixUnits units;

    void event(Json &j, EventData &scene);

    template <std::size_t N> std::array<double, N> coordinates(const Json &a, double scale) const {
        if (!a.is_array() || a.size() != N) {
            fail("Expected " + std::to_string(N) + " coordinates");
        }
        std::array<double, N> result;
        for (std::size_t i = 0; i < N; ++i) {
            result[i] = number(a.at(i), scale);
        }
        return result;
    }

    EventDirection direction(Json &j) const {
        EventDirection d{number(take(j, "phi")), optional(j, "eta"), optional(j, "theta")};
        if (!d.eta && !d.theta) {
            fail("Expected eta or theta");
        }
        return d;
    }

    CellId cellId(Json &j, const char *key) const {
        if (!j.contains(key)) {
            return {};
        }
        auto value = take(j, key);
        if (value.is_number_unsigned()) {
            return value.get<std::uint64_t>();
        }
        if (value.is_string()) {
            return value.get_ref<const std::string &>();
        }
        if (value.is_number_integer()) {
            return value.dump();
        }
        fail(std::string("Expected an integer or string for '") + key + "'");
    }

    void read(Json &j, EventHit &hit, std::string_view type) const {
        auto pos = j.is_array() ? std::exchange(j, Json::object()) : take(j, "pos");
        if (j.contains("type") && take(j, "type").get<std::string>() != type) {
            fail("Inconsistent hit types in one collection");
        }
        if (type == "Point" || type == "CircularPoint") {
            hit.shape = coordinates<3>(pos, units.lengthToMm);
            hit.circular = type == "CircularPoint";
            if (hit.circular && j.contains("nodehammerDriftCircle")) {
                auto drift = take(j, "nodehammerDriftCircle");
                object(drift);
                auto radius = number(take(drift, "radius"), units.lengthToMm);
                auto axis = coordinates<3>(take(drift, "axis"), 1.);
                if (radius < 0 || axis == Vec3{}) {
                    fail("Invalid drift circle");
                }
                hit.shape = EventDriftCircle{std::get<EventPoint>(hit.shape), radius, axis};
                hit.circular = false;
            }
        } else if (type == "Line" || type == "Box") {
            const auto p = coordinates<6>(pos, units.lengthToMm);
            const EventPoint a{p[0], p[1], p[2]}, b{p[3], p[4], p[5]};
            if (type == "Line") {
                hit.shape = EventSegment{a, b};
            } else {
                hit.shape = EventBox{a, b};
            }
        } else {
            fail("Unknown Phoenix hit type");
        }
        hit.channelId = cellId(j, "channelID");
        hit.sourceId = id(j, "id");
        hit.time = optional(j, "time", units.timeToNs);
    }

    void read(Json &j, EventTrack &track) const {
        if (j.contains("pos")) {
            const auto points = take(j, "pos");
            array(points);
            track.trajectory.reserve(points.size());
            for (const auto &p : points) {
                track.trajectory.push_back(coordinates<3>(p, units.lengthToMm));
            }
        }
        if (j.contains("dparams")) {
            const auto p = coordinates<5>(take(j, "dparams"), 1);
            track.reference = PhoenixTrackParameters{finite(p[0] * units.lengthToMm),
                                                     finite(p[1] * units.lengthToMm), p[2], p[3],
                                                     finite(p[4] / units.energyToGeV)};
        }
        if (track.trajectory.empty() &&
            !std::holds_alternative<PhoenixTrackParameters>(track.reference)) {
            fail("Track needs a trajectory or Phoenix dparams");
        }
        if (track.trajectory.size() < 2) {
            diags.info(codes::kInfoTrackWithoutSegment, "Track has no sampled segment", path);
        }
        links(j, "nodehammerHitLinks", track.hits);
        track.charge = optional(j, "charge");
        track.chi2 = optional(j, "chi2");
        track.ndof = optional(j, "dof");
        track.momentum = optional(j, "mom", units.energyToGeV);
        track.pt = optional(j, "pT", units.energyToGeV);
        track.d0 = optional(j, "d0", units.lengthToMm);
        track.z0 = optional(j, "z0", units.lengthToMm);
        track.dca = optional(j, "dca", units.lengthToMm);
    }

    void read(Json &j, EventVertex &v) const {
        const auto mm = units.lengthToMm;
        if (j.contains("pos")) {
            if (j.contains("x") || j.contains("y") || j.contains("z")) {
                fail("Ambiguous vertex position");
            }
            v.position = coordinates<3>(take(j, "pos"), mm);
        } else {
            v.position = {number(take(j, "x"), mm), number(take(j, "y"), mm),
                          number(take(j, "z"), mm)};
        }
        if (!j.contains("linkedTrackCollection") && !j.contains("linkedTracks")) {
            return;
        }
        auto names = take(j, "linkedTrackCollection");
        auto rows = take(j, "linkedTracks");
        if (names.is_string()) {
            names = Json::array({names});
            rows = Json::array({rows});
        }
        array(names);
        array(rows);
        if (names.size() != rows.size()) {
            fail("Vertex track collection and index lists differ in length");
        }
        auto &groups = v.tracks.emplace();
        for (std::size_t i = 0; i < names.size(); ++i) {
            auto &group = groups.emplace_back();
            group.collection = names.at(i).get<std::string>();
            array(rows.at(i));
            for (const auto &row : rows.at(i)) {
                if (!row.is_number_unsigned() ||
                    row.get<std::uint64_t>() > std::numeric_limits<std::size_t>::max()) {
                    fail("Invalid track row index");
                }
                group.rows.push_back(row.get<std::size_t>());
            }
        }
    }

    template <class T>
        requires(std::is_same_v<T, EventCaloDeposit> || std::is_same_v<T, EventCaloCluster>)
    void read(Json &j, T &d) const {
        d.energy = number(take(j, "energy"), units.energyToGeV);
        d.direction = direction(j);
        const auto mm = units.lengthToMm;
        d.display = {optional(j, "radius", mm), optional(j, "z", mm), optional(j, "side", mm),
                     optional(j, "length", mm)};
        d.cellId = cellId(j, "cellID");
    }

    void read(Json &j, EventPlanarCell &c) const {
        c.position = coordinates<2>(take(j, "pos"), units.lengthToMm);
        c.cellSize = number(take(j, "cellSize"), units.lengthToMm);
        c.energy = number(take(j, "energy"), units.energyToGeV);
        c.cellId = cellId(j, "cellID");
    }

    void read(Json &j, EventIrregularCell &c) const {
        const auto p = coordinates<24>(take(j, "vtx"), units.lengthToMm);
        for (std::size_t i = 0; i < c.corners.size(); ++i) {
            c.corners[i] = {p[3 * i], p[3 * i + 1], p[3 * i + 2]};
        }
        c.energy = optional(j, "energy", units.energyToGeV);
        c.cellId = cellId(j, "cellID");
    }

    void read(Json &j, EventJet &jet) const {
        jet.direction = direction(j);
        jet.energy = optional(j, "energy", units.energyToGeV);
        jet.et = optional(j, "et", units.energyToGeV);
        jet.pt = optional(j, "pt", units.energyToGeV);
        jet.originX = optional(j, "origin_X", units.lengthToMm);
        jet.originY = optional(j, "origin_Y", units.lengthToMm);
        jet.originZ = optional(j, "origin_Z", units.lengthToMm);
    }

    void read(Json &j, EventMissingEnergy &m) const {
        m.etx = number(take(j, "etx"), units.energyToGeV);
        m.ety = number(take(j, "ety"), units.energyToGeV);
    }

    template <class T>
    void links(Json &j, const char *key, std::optional<std::vector<EventRef<T>>> &refs) const {
        if (!j.contains(key)) {
            return;
        }
        const auto links = take(j, key);
        array(links);
        auto &result = refs.emplace();
        for (const auto &link : links) {
            const auto &s = link.get_ref<const std::string &>();
            const auto colon = s.rfind(':');
            if (colon == std::string::npos) {
                fail("Expected a collection:index link");
            }
            std::size_t row{};
            const auto *end = s.data() + s.size();
            auto [ptr, ec] = std::from_chars(s.data() + colon + 1, end, row);
            if (ec != std::errc{} || ptr != end) {
                fail("Invalid linked row index");
            }
            result.push_back({s.substr(0, colon), row});
        }
    }

    void read(Json &j, EventParticle &p) const {
        p.energy = optional(j, "energy", units.energyToGeV);
        p.eta = optional(j, "eta");
        p.phi = optional(j, "phi");
        p.pt = optional(j, "pt", units.energyToGeV);
        links(j, "LinkedTracks", p.tracks);
        links(j, "LinkedClusters", p.clusters);
    }

    template <class T>
    void checkLink(const std::vector<EventCollection<T>> &targets, const EventRef<T> &link) const {
        if (!resolve(targets, link)) {
            diags.warn(codes::kWarnMissingEventTarget,
                       "Unresolved link to " + link.collection + ":" + std::to_string(link.row),
                       path);
        }
    }

    template <class T> void rows(Json &items, std::vector<T> &out, const EventData &scene) {
        array(items);
        out.reserve(items.size());
        const auto base = path;
        std::string type;
        [[maybe_unused]] const bool raw = !items.empty() && items.front().is_array();
        for (auto &j : items) {
            path = base + "[" + std::to_string(out.size()) + "]";
            auto &row = out.emplace_back();
            if constexpr (std::is_same_v<T, EventHit>) {
                if (out.size() == 1) {
                    type = raw ? "Point" : j.value("type", "Point");
                }
                if (j.is_array() != raw) {
                    fail("Inconsistent hit encoding");
                }
                read(j, row, type);
            } else {
                object(j);
                read(j, row);
            }
            if constexpr (std::is_same_v<T, EventTrack>) {
                if (row.hits) {
                    for (const auto &ref : *row.hits) {
                        checkLink(scene.hits, ref);
                    }
                }
            } else if constexpr (std::is_same_v<T, EventVertex>) {
                if (row.tracks) {
                    for (const auto &group : *row.tracks) {
                        for (const auto index : group.rows) {
                            checkLink(scene.tracks, {group.collection, index});
                        }
                    }
                }
            } else if constexpr (std::is_same_v<T, EventParticle>) {
                if (row.tracks) {
                    for (const auto &ref : *row.tracks) {
                        checkLink(scene.tracks, ref);
                    }
                }
                if (row.clusters) {
                    for (const auto &ref : *row.clusters) {
                        checkLink(scene.caloClusters, ref);
                    }
                }
            }
            row.attributes = attributes(j);
            j = nullptr;
        }
    }

    template <class C>
    void collections(Json &j, EventData &scene, const char *kind, std::vector<C> &out) {
        if (!j.contains(kind)) {
            return;
        }
        auto group = take(j, kind);
        path = scene.key + "/" + kind;
        object(group);
        for (auto &[name, data] : group.items()) {
            path = scene.key + "/" + kind + "/" + name;
            auto &collection = out.emplace_back();
            collection.name = name;
            if constexpr (std::is_same_v<C, EventCaloPlane>) {
                object(data);
                const auto p = coordinates<4>(take(data, "plane"), 1);
                collection.normal = {p[0], p[1], p[2]};
                if (collection.normal == Vec3{}) {
                    fail("A plane normal must be nonzero");
                }
                collection.distance = finite(p[3] * units.lengthToMm);
                auto cells = take(data, "cells");
                collection.attributes = attributes(data);
                rows(cells, collection.cells, scene);
            } else {
                rows(data, collection.rows, scene);
            }
        }
    }
};

struct Writer : event_json::Context {
    PhoenixUnits units;

    Json encodeAttribute(const EventValue &value) const {
        return std::visit(
            [&](const auto &v) -> Json {
                using T = std::decay_t<decltype(v)>;
                if constexpr (std::is_same_v<T, EventValue::Object>) {
                    return decorated(Json::object(), v);
                } else if constexpr (std::is_same_v<T, EventValue::Array>) {
                    auto result = Json::array();
                    for (const auto &item : v) {
                        result.push_back(encodeAttribute(item));
                    }
                    return result;
                } else if constexpr (std::is_same_v<T, double>) {
                    return finite(v);
                } else {
                    return v;
                }
            },
            value.value);
    }

    // A decoration must not acquire units or semantics on re-import.
    // emplace catches emitted fields. Reserve optional keys and aliases too.
    Json decorated(Json j, const EventAttributes &attrs,
                   std::initializer_list<std::string_view> reserved = {}) const {
        for (const auto &[key, value] : attrs) {
            if (std::find(reserved.begin(), reserved.end(), key) != reserved.end()) {
                fail("Reserved Phoenix attribute '" + key + "'");
            }
            if (!j.emplace(key, encodeAttribute(value)).second) {
                fail("Duplicate attribute '" + key + "'");
            }
        }
        return j;
    }

    template <std::size_t N> Json coordinates(const std::array<double, N> &p, double scale) const {
        auto result = Json::array();
        for (const auto value : p) {
            result.push_back(finite(value / scale));
        }
        return result;
    }

    void put(Json &j, const char *key, std::optional<double> value, double scale = 1) const {
        if (value) {
            j[key] = finite(*value / scale);
        }
    }

    void put(Json &j, const char *key, const std::optional<std::string> &value) const {
        if (value) {
            j[key] = *value;
        }
    }

    void put(Json &j, const char *key, const CellId &id) const {
        if (id) {
            j[key] = id.toString();
        }
    }

    Json direction(const EventDirection &d) const {
        if (!d.phi || (!d.eta && !d.theta)) {
            fail("Expected phi and either eta or theta");
        }
        Json j{{"phi", finite(*d.phi)}};
        put(j, "eta", d.eta);
        put(j, "theta", d.theta);
        return j;
    }

    Json write(const EventHit &hit) const {
        if (hit.energyDeposit || hit.particle) {
            fail("Phoenix hits cannot encode an energy deposit or particle reference");
        }
        const auto mm = units.lengthToMm;
        Json j = Json::object();
        if (hit.element) {
            fail("Phoenix hits cannot encode detector element references");
        }
        if (const auto *circle = std::get_if<EventDriftCircle>(&hit.shape)) {
            j["pos"] = coordinates(circle->center, mm);
            j["type"] = "CircularPoint";
            j["nodehammerDriftCircle"] = {{"radius", finite(circle->radius / mm)},
                                          {"axis", coordinates(circle->axis, 1.)}};
        } else if (const auto *p = std::get_if<EventPoint>(&hit.shape)) {
            j["pos"] = coordinates(*p, mm);
            if (hit.circular) {
                j["type"] = "CircularPoint";
            }
        } else {
            if (hit.circular) {
                fail("Only point hits may be circular");
            }
            auto pair = [&](const EventPoint &a, const EventPoint &b) {
                return coordinates<6>({a[0], a[1], a[2], b[0], b[1], b[2]}, mm);
            };
            if (const auto *line = std::get_if<EventSegment>(&hit.shape)) {
                j["type"] = "Line";
                j["pos"] = pair(line->start, line->end);
            } else if (const auto *box = std::get_if<EventBox>(&hit.shape)) {
                j["type"] = "Box";
                j["pos"] = pair(box->center, box->dimensions);
            } else {
                fail("Phoenix hits require a position");
            }
        }
        put(j, "channelID", hit.channelId);
        put(j, "id", hit.sourceId);
        put(j, "time", hit.time, units.timeToNs);
        return decorated(std::move(j), hit.attributes,
                         {"type", "channelID", "id", "time", "nodehammerDriftCircle"});
    }

    Json write(const EventTrack &t) const {
        const auto *params = std::get_if<PhoenixTrackParameters>(&t.reference);
        if (std::holds_alternative<TrackParameters>(t.reference)) {
            fail("Phoenix dparams cannot encode a global track reference");
        }
        if (t.states || t.segments) {
            fail("Phoenix tracks cannot encode states or segments");
        }
        if (t.trajectory.empty() && !params) {
            fail("Track needs a trajectory or Phoenix dparams");
        }
        Json j = Json::object();
        if (!t.trajectory.empty()) {
            auto points = Json::array();
            for (const auto &point : t.trajectory) {
                points.push_back(coordinates(point, units.lengthToMm));
            }
            j["pos"] = std::move(points);
        }
        if (params) {
            const auto &p = *params;
            j["dparams"] = {finite(p.d0 / units.lengthToMm), finite(p.z0 / units.lengthToMm),
                            finite(p.phi), finite(p.theta), finite(p.qOverP * units.energyToGeV)};
        }
        links(j, "nodehammerHitLinks", t.hits);
        put(j, "charge", t.charge);
        put(j, "chi2", t.chi2);
        put(j, "dof", t.ndof);
        put(j, "mom", t.momentum, units.energyToGeV);
        put(j, "pT", t.pt, units.energyToGeV);
        put(j, "d0", t.d0, units.lengthToMm);
        put(j, "z0", t.z0, units.lengthToMm);
        put(j, "dca", t.dca, units.lengthToMm);
        return decorated(std::move(j), t.attributes,
                         {"pos", "dparams", "charge", "chi2", "dof", "mom", "pT", "d0", "z0", "dca",
                          "nodehammerHitLinks"});
    }

    Json write(const EventVertex &v) const {
        if (v.particles || v.associatedParticle) {
            fail("Phoenix vertices cannot encode particle references");
        }
        Json j{{"pos", coordinates(v.position, units.lengthToMm)}};
        if (v.tracks) {
            if (v.tracks->size() == 1) {
                j["linkedTrackCollection"] = v.tracks->front().collection;
                j["linkedTracks"] = v.tracks->front().rows;
            } else {
                auto names = Json::array();
                auto indices = Json::array();
                for (const auto &group : *v.tracks) {
                    names.push_back(group.collection);
                    indices.push_back(group.rows);
                }
                j["linkedTrackCollection"] = std::move(names);
                j["linkedTracks"] = std::move(indices);
            }
        }
        return decorated(std::move(j), v.attributes,
                         {"x", "y", "z", "linkedTrackCollection", "linkedTracks"});
    }

    template <class T> Json tower(const T &d) const {
        if (d.position || d.time) {
            fail("Phoenix towers cannot encode a measured position or time");
        }
        auto j = direction(d.direction);
        put(j, "energy", d.energy, units.energyToGeV);
        put(j, "radius", d.display.radius, units.lengthToMm);
        put(j, "z", d.display.z, units.lengthToMm);
        put(j, "side", d.display.side, units.lengthToMm);
        put(j, "length", d.display.length, units.lengthToMm);
        put(j, "cellID", d.cellId);
        return decorated(std::move(j), d.attributes,
                         {"eta", "theta", "radius", "z", "side", "length", "cellID"});
    }

    Json write(const EventCaloDeposit &cell) const {
        if (cell.element || cell.contributions) {
            fail("Phoenix cells cannot encode detector element references or contributions");
        }
        return tower(cell);
    }

    Json write(const EventCaloCluster &cluster) const {
        if (cluster.intrinsicTheta || cluster.intrinsicPhi || cluster.hits || cluster.clusters) {
            fail("Phoenix clusters cannot encode a shower axis or constituents");
        }
        return tower(cluster);
    }

    Json write(const EventPlanarCell &c) const {
        Json j{{"pos", coordinates(c.position, units.lengthToMm)},
               {"cellSize", finite(c.cellSize / units.lengthToMm)},
               {"energy", finite(c.energy / units.energyToGeV)}};
        put(j, "cellID", c.cellId);
        return decorated(std::move(j), c.attributes, {"energy", "cellID"});
    }

    Json write(const EventIrregularCell &c) const {
        auto corners = Json::array();
        for (const auto &p : c.corners) {
            for (const auto value : p) {
                corners.push_back(finite(value / units.lengthToMm));
            }
        }
        Json j = Json::object();
        j["vtx"] = std::move(corners);
        put(j, "energy", c.energy, units.energyToGeV);
        put(j, "cellID", c.cellId);
        return decorated(std::move(j), c.attributes, {"energy", "cellID"});
    }

    Json write(const EventJet &jet) const {
        auto j = direction(jet.direction);
        put(j, "energy", jet.energy, units.energyToGeV);
        put(j, "et", jet.et, units.energyToGeV);
        put(j, "pt", jet.pt, units.energyToGeV);
        put(j, "origin_X", jet.originX, units.lengthToMm);
        put(j, "origin_Y", jet.originY, units.lengthToMm);
        put(j, "origin_Z", jet.originZ, units.lengthToMm);
        return decorated(
            std::move(j), jet.attributes,
            {"eta", "theta", "energy", "et", "pt", "origin_X", "origin_Y", "origin_Z"});
    }

    Json write(const EventMissingEnergy &m) const {
        return decorated({{"etx", finite(m.etx / units.energyToGeV)},
                          {"ety", finite(m.ety / units.energyToGeV)}},
                         m.attributes);
    }

    template <class T>
    void links(Json &j, const char *key,
               const std::optional<std::vector<EventRef<T>>> &refs) const {
        if (refs) {
            auto links = Json::array();
            for (const auto &ref : *refs) {
                if (ref.unresolvedCollectionId) {
                    fail("Phoenix links require a collection name");
                }
                links.push_back(ref.collection + ":" + std::to_string(ref.row));
            }
            j[key] = std::move(links);
        }
    }

    Json write(const EventParticle &p) const {
        Json j = Json::object();
        put(j, "energy", p.energy, units.energyToGeV);
        put(j, "eta", p.eta);
        put(j, "phi", p.phi);
        put(j, "pt", p.pt, units.energyToGeV);
        links(j, "LinkedTracks", p.tracks);
        links(j, "LinkedClusters", p.clusters);
        return decorated(std::move(j), p.attributes,
                         {"energy", "eta", "phi", "pt", "LinkedTracks", "LinkedClusters"});
    }

    template <class T> Json rows(const std::vector<T> &items) {
        auto result = Json::array();
        result.get_ref<Json::array_t &>().reserve(items.size());
        const auto base = path;
        for (const auto &row : items) {
            path = base + "[" + std::to_string(result.size()) + "]";
            if constexpr (std::is_same_v<T, EventHit>) {
                if (row.shape.index() != items.front().shape.index() ||
                    row.circular != items.front().circular) {
                    fail("Inconsistent hit types in one collection");
                }
            }
            result.push_back(write(row));
        }
        return result;
    }

    template <class C>
    void collections(Json &j, const EventData &scene, const char *kind,
                     const std::vector<C> &items) {
        if (j.contains(kind)) {
            path = scene.key;
            fail("Reserved Phoenix collection name '" + std::string(kind) + "'");
        }
        if (items.empty()) {
            return;
        }
        auto group = Json::object();
        for (const auto &c : items) {
            path = scene.key + "/" + kind + "/" + c.name;
            if (group.contains(c.name)) {
                fail("Duplicate collection name");
            }
            if constexpr (std::is_same_v<C, EventCaloPlane>) {
                Json plane = Json::object();
                plane["plane"] = coordinates(c.normal, 1);
                plane.at("plane").push_back(finite(c.distance / units.lengthToMm));
                plane["cells"] = rows(c.cells);
                group[c.name] = decorated(std::move(plane), c.attributes);
            } else {
                group[c.name] = rows(c.rows);
            }
        }
        j[kind] = std::move(group);
    }
};

// Decode link targets first, independent of their order in the source.
template <class Visitor> void visitGroups(Visitor visit) {
    visit("Hits", &EventData::hits);
    visit("Tracks", &EventData::tracks);
    visit("Vertices", &EventData::vertices);
    visit("CaloClusters", &EventData::caloClusters);
    visit("CaloCells", &EventData::caloCells);
    visit("PlanarCaloCells", &EventData::planarCaloCells);
    visit("IrregularCaloCells", &EventData::irregularCaloCells);
    visit("Jets", &EventData::jets);
    visit("MissingEnergy", &EventData::missingEnergy);
    visit("Muons", &EventData::muons);
    visit("Electrons", &EventData::electrons);
    visit("Photons", &EventData::photons);
}

template <class IO, class Scene> void transferCollections(IO &io, Json &j, Scene &event) {
    visitGroups(
        [&](const char *name, auto field) { io.collections(j, event, name, event.*field); });
}

void Reader::event(Json &j, EventData &scene) {
    if ((j.contains("event number") && j.contains("eventNumber")) ||
        (j.contains("run number") && j.contains("runNumber"))) {
        fail("Ambiguous event or run number");
    }
    scene.eventNumber = id(j, j.contains("event number") ? "event number" : "eventNumber");
    scene.runNumber = id(j, j.contains("run number") ? "run number" : "runNumber");
    transferCollections(*this, j, scene);
    scene.attributes = attributes(j);
}

} // namespace

event_json::Signature event_json::probePhoenixGroup(std::string_view name, const Json &value) {
    bool known = false;
    visitGroups([&](const char *kind, auto) { known = known || name == kind; });
    if (!known || (value.is_object() && value.empty())) {
        return Signature::None;
    }
    const auto validCollection = [&](const Json &collection) {
        if (name != "PlanarCaloCells") {
            return collection.is_array();
        }
        return collection.contains("plane") && collection.at("plane").is_array() &&
               collection.contains("cells") && collection.at("cells").is_array();
    };
    // A malformed EDM4hep envelope can begin with an array named "collection".
    return value.is_object() && std::all_of(value.begin(), value.end(), validCollection)
               ? Signature::Complete
               : Signature::Incomplete;
}

void event_json::readPhoenixEvent(Json &j, EventData &scene, DiagnosticList &diags,
                                  double energyScale) {
    Reader reader{{{codes::kFatalPhoenixJson, scene.key}, diags}, {.energyToGeV = energyScale}};
    checkUnits(reader, reader.units);
    try {
        reader.event(j, scene);
    } catch (const Json::exception &e) {
        reader.fail(e.what());
    }
}

PhoenixResult fromPhoenixJson(std::string_view json, PhoenixUnits units) {
    PhoenixResult result;
    result.units = units;
    Reader reader{{{codes::kFatalPhoenixJson, "Phoenix JSON"}, result.diags}, units};
    checkUnits(reader, units);
    event_json::readEventMap(json, reader, result.events,
                             [&](Json &j, EventData &scene) { reader.event(j, scene); });
    return result;
}

std::string toPhoenixJson(std::span<const EventScene> events, PhoenixUnits units) {
    Writer writer{{codes::kFatalPhoenixExport, "Phoenix JSON"}, units};
    checkUnits(writer, units);
    try {
        std::string output = "{";
        std::unordered_set<std::string_view> keys;
        for (const auto &event : events) {
            if (!event.valid()) {
                writer.path = "Phoenix JSON";
                writer.fail("Cannot export an empty EventScene");
            }
            const auto &scene = EventAccess::get(event);
            writer.path = scene.key;
            if (scene.detectorRevision) {
                writer.fail("Cannot export a detector revision as Phoenix JSON");
            }
            if (!scene.sourceCollections.empty() || !scene.caloContributions.empty() ||
                scene.timeStamp || !scene.headerAttributes.empty() ||
                !scene.reconstructedParticles.empty() || !scene.mcParticles.empty()) {
                writer.fail("Cannot export source collections, headers or particle records as "
                            "Phoenix JSON");
            }
            if (!keys.insert(scene.key).second) {
                writer.fail("Duplicate event key");
            }
            auto j = Json::object();
            writer.put(j, "event number", scene.eventNumber);
            writer.put(j, "run number", scene.runNumber);
            j = writer.decorated(std::move(j), scene.attributes,
                                 {"event number", "run number", "eventNumber", "runNumber"});
            transferCollections(writer, j, scene);
            writer.path = scene.key;
            if (keys.size() > 1) {
                output += ',';
            }
            output += Json(scene.key).dump();
            output += ':';
            output += j.dump();
        }
        output += '}';
        return output;
    } catch (const Json::exception &e) {
        writer.fail(e.what());
    }
}

} // namespace nodehammer
