#include <nodehammer/phoenix_json.hpp>

#include "diagnostic_codes.hpp"

#include <nlohmann/json.hpp>

#include <charconv>
#include <cmath>
#include <limits>
#include <type_traits>
#include <unordered_set>

namespace nodehammer {
namespace {

// Insertion order matters both for the event selector and for named collections.
using Json = nlohmann::ordered_json;

struct Codec {
    PhoenixUnits units;
    std::string_view code;
    std::string path;

    [[noreturn]] void fail(std::string_view message) const { throw Error(code, message, path); }

    void checkUnits() const {
        for (const double scale : {units.lengthToMm, units.energyToGeV, units.timeToNs}) {
            if (!(scale > 0) || !std::isfinite(scale)) {
                fail("Phoenix unit scales must be finite and positive");
            }
        }
    }

    double finite(double value) const {
        if (!std::isfinite(value)) {
            fail("Expected a finite number");
        }
        return value;
    }

    void object(const Json &value) const {
        if (!value.is_object()) {
            fail("Expected an object");
        }
    }

    void array(const Json &value) const {
        if (!value.is_array()) {
            fail("Expected an array");
        }
    }

    // Decorations use the SDK's own values, including exact signed and unsigned
    // integers. They never contain a second copy of the typed payload.
    EventValue attribute(const Json &v) const {
        if (v.is_object()) {
            return {attributes(v)};
        }
        if (v.is_array()) {
            EventValue::Array result;
            result.reserve(v.size());
            for (const auto &item : v) {
                result.push_back(attribute(item));
            }
            return {std::move(result)};
        }
        if (v.is_string()) {
            return {v.get<std::string>()};
        }
        if (v.is_boolean()) {
            return {v.get<bool>()};
        }
        if (v.is_number_unsigned()) {
            return {v.get<std::uint64_t>()};
        }
        if (v.is_number_integer()) {
            return {v.get<std::int64_t>()};
        }
        if (v.is_number_float()) {
            return {v.get<double>()};
        }
        return {nullptr};
    }

    EventAttributes attributes(const Json &j) const {
        EventAttributes result;
        result.reserve(j.size());
        for (const auto &[key, value] : j.items()) {
            result.emplace_back(key, attribute(value));
        }
        return result;
    }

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

    Json decorated(Json j, const EventAttributes &attrs) const {
        for (const auto &[key, value] : attrs) {
            if (!j.emplace(key, encodeAttribute(value)).second) {
                fail("Duplicate attribute '" + key + "'");
            }
        }
        return j;
    }
};

struct Reader : Codec {
    DiagnosticList &diags;

    Json take(Json &j, const char *key) const {
        auto it = j.find(key);
        if (it == j.end()) {
            fail(std::string("Missing '") + key + "'");
        }
        auto result = std::move(*it);
        j.erase(it);
        return result;
    }

    double number(const Json &v, double scale = 1) const {
        if (!v.is_number()) {
            fail("Expected a number");
        }
        return finite(v.get<double>() * scale);
    }

    std::optional<double> optional(Json &j, const char *key, double scale = 1) const {
        if (!j.contains(key)) {
            return {};
        }
        return number(take(j, key), scale);
    }

    std::optional<std::string> id(Json &j, const char *key) const {
        if (!j.contains(key)) {
            return {};
        }
        auto v = take(j, key);
        if (v.is_string()) {
            return v.get<std::string>();
        }
        if (v.is_number_integer()) {
            return v.dump();
        }
        fail(std::string("Expected an integer or string for '") + key + "'");
    }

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

    void read(Json &j, EventHit &hit, std::string_view type) const {
        auto pos = j.is_array() ? std::exchange(j, Json::object()) : take(j, "pos");
        if (j.contains("type") && take(j, "type").get<std::string>() != type) {
            fail("Inconsistent hit types in one collection");
        }
        if (type == "Point" || type == "CircularPoint") {
            hit.shape = coordinates<3>(pos, units.lengthToMm);
            hit.circular = type == "CircularPoint";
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
        hit.channelId = id(j, "channelID");
        hit.sourceId = id(j, "id");
        hit.time = optional(j, "time", units.timeToNs);
    }

    void read(Json &j, EventTrack &track) const {
        if (j.contains("pos")) {
            const auto points = take(j, "pos");
            array(points);
            track.samples.reserve(points.size());
            for (const auto &p : points) {
                track.samples.push_back(coordinates<3>(p, units.lengthToMm));
            }
        }
        if (j.contains("dparams")) {
            const auto p = coordinates<5>(take(j, "dparams"), 1);
            track.perigee =
                EventPerigee{finite(p[0] * units.lengthToMm), finite(p[1] * units.lengthToMm), p[2],
                             p[3], finite(p[4] / units.energyToGeV)};
        }
        if (track.samples.empty() && !track.perigee) {
            fail("Track needs samples or perigee parameters");
        }
        if (track.samples.size() < 2) {
            diags.info(codes::kInfoTrackWithoutSegment, "Track has no sampled segment", path);
        }
        track.charge = optional(j, "charge");
        track.momentum = optional(j, "mom", units.energyToGeV);
        track.pt = optional(j, "pT", units.energyToGeV);
        track.d0 = optional(j, "d0", units.lengthToMm);
        track.z0 = optional(j, "z0", units.lengthToMm);
        track.dca = optional(j, "dca", units.lengthToMm);
    }

    void read(Json &j, EventVertex &v) const {
        const auto mm = units.lengthToMm;
        if (j.contains("pos")) {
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

    void read(Json &j, EventCaloDeposit &d) const {
        d.energy = number(take(j, "energy"), units.energyToGeV);
        d.direction = direction(j);
        const auto mm = units.lengthToMm;
        d.display = {optional(j, "radius", mm), optional(j, "z", mm), optional(j, "side", mm),
                     optional(j, "length", mm)};
        d.cellId = id(j, "cellID");
    }

    void read(Json &j, EventPlanarCell &c) const {
        c.position = coordinates<2>(take(j, "pos"), units.lengthToMm);
        c.cellSize = number(take(j, "cellSize"), units.lengthToMm);
        c.energy = number(take(j, "energy"), units.energyToGeV);
        c.cellId = id(j, "cellID");
    }

    void read(Json &j, EventIrregularCell &c) const {
        const auto p = coordinates<24>(take(j, "vtx"), units.lengthToMm);
        for (std::size_t i = 0; i < c.corners.size(); ++i) {
            c.corners[i] = {p[3 * i], p[3 * i + 1], p[3 * i + 2]};
        }
        c.energy = optional(j, "energy", units.energyToGeV);
        c.cellId = id(j, "cellID");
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

    template <class T> void rows(Json &items, std::vector<T> &out, const EventScene &scene) {
        array(items);
        out.reserve(items.size());
        const auto base = path;
        std::string type;
        [[maybe_unused]] const bool raw = !items.empty() && items.front().is_array();
        if constexpr (std::is_same_v<T, EventHit>) {
            if (!items.empty()) {
                const auto &first = items.front();
                type = first.is_array() ? "Point" : first.value("type", "Point");
            }
        }
        for (auto &j : items) {
            path = base + "[" + std::to_string(out.size()) + "]";
            auto &row = out.emplace_back();
            if constexpr (std::is_same_v<T, EventHit>) {
                if (j.is_array() != raw) {
                    fail("Inconsistent hit encoding");
                }
                read(j, row, type);
            } else {
                object(j);
                read(j, row);
            }
            if constexpr (std::is_same_v<T, EventVertex>) {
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
    void collections(Json &j, EventScene &scene, const char *kind, std::vector<C> &out) {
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

struct Writer : Codec {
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

    Json direction(const EventDirection &d) const {
        if (!d.eta && !d.theta) {
            fail("Expected eta or theta");
        }
        Json j{{"phi", finite(d.phi)}};
        put(j, "eta", d.eta);
        put(j, "theta", d.theta);
        return j;
    }

    Json write(const EventHit &hit) const {
        const auto mm = units.lengthToMm;
        Json j = Json::object();
        if (hit.element) {
            fail("Phoenix hits cannot encode detector element references");
        }
        if (const auto *p = std::get_if<EventPoint>(&hit.shape)) {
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
        return j;
    }

    Json write(const EventTrack &t) const {
        if (t.samples.empty() && !t.perigee) {
            fail("Track needs samples or perigee parameters");
        }
        Json j = Json::object();
        if (!t.samples.empty()) {
            auto points = Json::array();
            for (const auto &point : t.samples) {
                points.push_back(coordinates(point, units.lengthToMm));
            }
            j["pos"] = std::move(points);
        }
        if (t.perigee) {
            const auto &p = *t.perigee;
            j["dparams"] = {finite(p.d0 / units.lengthToMm), finite(p.z0 / units.lengthToMm),
                            finite(p.phi), finite(p.theta), finite(p.qOverP * units.energyToGeV)};
        }
        put(j, "charge", t.charge);
        put(j, "mom", t.momentum, units.energyToGeV);
        put(j, "pT", t.pt, units.energyToGeV);
        put(j, "d0", t.d0, units.lengthToMm);
        put(j, "z0", t.z0, units.lengthToMm);
        put(j, "dca", t.dca, units.lengthToMm);
        return j;
    }

    Json write(const EventVertex &v) const {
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
        return j;
    }

    Json write(const EventCaloDeposit &d) const {
        auto j = direction(d.direction);
        put(j, "energy", d.energy, units.energyToGeV);
        put(j, "radius", d.display.radius, units.lengthToMm);
        put(j, "z", d.display.z, units.lengthToMm);
        put(j, "side", d.display.side, units.lengthToMm);
        put(j, "length", d.display.length, units.lengthToMm);
        put(j, "cellID", d.cellId);
        return j;
    }

    Json write(const EventPlanarCell &c) const {
        Json j{{"pos", coordinates(c.position, units.lengthToMm)},
               {"cellSize", finite(c.cellSize / units.lengthToMm)},
               {"energy", finite(c.energy / units.energyToGeV)}};
        put(j, "cellID", c.cellId);
        return j;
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
        return j;
    }

    Json write(const EventJet &jet) const {
        auto j = direction(jet.direction);
        put(j, "energy", jet.energy, units.energyToGeV);
        put(j, "et", jet.et, units.energyToGeV);
        put(j, "pt", jet.pt, units.energyToGeV);
        put(j, "origin_X", jet.originX, units.lengthToMm);
        put(j, "origin_Y", jet.originY, units.lengthToMm);
        put(j, "origin_Z", jet.originZ, units.lengthToMm);
        return j;
    }

    Json write(const EventMissingEnergy &m) const {
        return {{"etx", finite(m.etx / units.energyToGeV)},
                {"ety", finite(m.ety / units.energyToGeV)}};
    }

    template <class T>
    void links(Json &j, const char *key,
               const std::optional<std::vector<EventRef<T>>> &refs) const {
        if (refs) {
            auto links = Json::array();
            for (const auto &ref : *refs) {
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
        return j;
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
            result.push_back(decorated(write(row), row.attributes));
        }
        return result;
    }

    template <class C>
    void collections(Json &j, const EventScene &scene, const char *kind,
                     const std::vector<C> &items) {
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
template <class IO, class Scene> void transferCollections(IO &io, Json &j, Scene &event) {
    io.collections(j, event, "Hits", event.hits);
    io.collections(j, event, "Tracks", event.tracks);
    io.collections(j, event, "Vertices", event.vertices);
    io.collections(j, event, "CaloClusters", event.caloClusters);
    io.collections(j, event, "CaloCells", event.caloCells);
    io.collections(j, event, "PlanarCaloCells", event.planarCaloCells);
    io.collections(j, event, "IrregularCaloCells", event.irregularCaloCells);
    io.collections(j, event, "Jets", event.jets);
    io.collections(j, event, "MissingEnergy", event.missingEnergy);
    io.collections(j, event, "Muons", event.muons);
    io.collections(j, event, "Electrons", event.electrons);
    io.collections(j, event, "Photons", event.photons);
}

// Keep only one event's intermediate JSON tree. The DOM parser's filter
// callback scans every preceding sibling after each object, which makes
// duplicate detection quadratic for long calorimeter arrays.
class EventParser final : public nlohmann::json_sax<Json> {
  public:
    EventParser(Reader &reader, std::vector<EventScene> &events)
        : reader_(reader), events_(events) {}

    bool null() override { return value(nullptr); }
    bool boolean(bool v) override { return value(v); }
    bool number_integer(number_integer_t v) override { return value(v); }
    bool number_unsigned(number_unsigned_t v) override { return value(v); }
    bool number_float(number_float_t v, const string_t &) override { return value(v); }
    bool string(string_t &v) override { return value(std::move(v)); }
    bool binary(binary_t &) override { reader_.fail("Unexpected binary value in JSON"); }
    bool start_array(std::size_t) override { return start(Json::array()); }
    bool start_object(std::size_t) override { return start(Json::object()); }
    bool end_array() override { return finish(); }
    bool end_object() override { return finish(); }
    bool key(string_t &name) override {
        stack_.back().key = std::move(name);
        if (stack_.size() == 1) {
            reader_.path = stack_.back().key;
            if (!keys_.insert(reader_.path).second) {
                reader_.fail("Duplicate event key");
            }
        }
        return true;
    }
    bool parse_error(std::size_t, const string_t &, const Json::exception &e) override {
        reader_.fail(e.what());
    }

  private:
    struct Frame {
        Json data;
        std::string key;
    };
    Reader &reader_;
    std::vector<EventScene> &events_;
    std::vector<Frame> stack_;
    std::unordered_set<std::string> keys_;

    bool start(Json data) {
        if (stack_.size() >= 128) {
            reader_.fail("Phoenix JSON nesting is too deep");
        }
        if (stack_.size() < 2) {
            reader_.object(data);
        }
        stack_.push_back({std::move(data), {}});
        return true;
    }

    bool finish() {
        auto data = std::move(stack_.back().data);
        stack_.pop_back();
        return stack_.empty() || value(std::move(data));
    }

    bool value(Json j) {
        if (stack_.empty()) {
            reader_.fail("Expected an event map");
        }
        auto &[parent, name] = stack_.back();
        if (stack_.size() == 1) {
            reader_.object(j);
            auto &scene = events_.emplace_back();
            scene.key = std::move(name);
            scene.eventNumber =
                reader_.id(j, j.contains("event number") ? "event number" : "eventNumber");
            scene.runNumber = reader_.id(j, j.contains("run number") ? "run number" : "runNumber");
            transferCollections(reader_, j, scene);
            scene.attributes = reader_.attributes(j);
            reader_.path = "Phoenix JSON";
        } else if (parent.is_array()) {
            parent.push_back(std::move(j));
        } else if (!parent.emplace(name, std::move(j)).second) {
            reader_.fail("Duplicate key '" + name + "'");
        }
        return true;
    }
};

} // namespace

PhoenixResult fromPhoenixJson(std::string_view json, PhoenixUnits units) {
    PhoenixResult result;
    result.units = units;
    Reader reader{{units, codes::kFatalPhoenixJson, "Phoenix JSON"}, result.diags};
    reader.checkUnits();
    try {
        EventParser parser(reader, result.events);
        Json::sax_parse(json, &parser);
    } catch (const Json::exception &e) {
        reader.fail(e.what());
    }
    return result;
}

std::string toPhoenixJson(std::span<const EventScene> events, PhoenixUnits units) {
    Writer writer{{units, codes::kFatalPhoenixExport, "Phoenix JSON"}};
    writer.checkUnits();
    try {
        std::string output = "{";
        std::unordered_set<std::string_view> keys;
        for (const auto &scene : events) {
            writer.path = scene.key;
            if (!keys.insert(scene.key).second) {
                writer.fail("Duplicate event key");
            }
            auto j = Json::object();
            writer.put(j, "event number", scene.eventNumber);
            writer.put(j, "run number", scene.runNumber);
            transferCollections(writer, j, scene);
            writer.path = scene.key;
            if (keys.size() > 1) {
                output += ',';
            }
            output += Json(scene.key).dump();
            output += ':';
            output += writer.decorated(std::move(j), scene.attributes).dump();
        }
        output += '}';
        return output;
    } catch (const Json::exception &e) {
        writer.fail(e.what());
    }
}

} // namespace nodehammer
