#include "diagnostic_codes.hpp"
#include <nodehammer/event_builder.hpp>
#include <nodehammer/event_io.hpp>
#include <pugixml.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>
#include <locale>
#include <map>
#include <optional>
#include <sstream>
#include <utility>

namespace nodehammer {
namespace {
using Text = std::string_view;
constexpr double cm = 10;

[[noreturn]] void malformed(Text message, Text context) {
    throw Error(codes::kFatalJiveXml, message, context);
}

std::optional<std::size_t> parseCount(Text token) {
    std::size_t value{};
    const auto end = token.data() + token.size();
    auto [ptr, ec] = std::from_chars(token.data(), end, value);
    if (ec != std::errc{} || ptr != end) {
        return std::nullopt;
    }
    return value;
}

std::size_t count(Text token, Text context) {
    auto value = parseCount(token);
    if (!value) {
        malformed("Invalid unsigned count", context);
    }
    return *value;
}

// JiveXML stores one whitespace-separated column per child. Never allocate
// from an unverified count. Views borrow the document until finish().
struct Columns {
    using Tokens = std::vector<Text>;
    std::string name;
    std::size_t rows;
    std::map<Text, Tokens> fields;

    explicit Columns(pugi::xml_node node)
        : name(node.attribute("storeGateKey").value()),
          rows(count(node.attribute("count").value(), node.name())) {
        if (name.empty()) {
            name = node.name();
        }
        for (auto field : node.children()) {
            if (field.type() != pugi::node_element) {
                malformed("Expected named columns", name);
            }
            auto [it, ok] = fields.try_emplace(field.name());
            if (!ok) {
                malformed("Duplicate column", field.name());
            }
            for (auto child : field.children()) {
                if (child.type() != pugi::node_pcdata && child.type() != pugi::node_cdata) {
                    malformed("Expected text column", field.name());
                }
                if (!rows) {
                    malformed("Nonempty column in zero-row collection", name);
                }
                Text text = child.value();
                constexpr Text spaces = " \t\r\n";
                while (true) {
                    auto start = text.find_first_not_of(spaces);
                    if (start == Text::npos) {
                        break;
                    }
                    text.remove_prefix(start);
                    auto end = text.find_first_of(spaces);
                    it->second.push_back(text.substr(0, end));
                    if (end == Text::npos) {
                        break;
                    }
                    text.remove_prefix(end);
                }
            }
        }
    }

    const Tokens &column(Text key, std::size_t size) const {
        auto it = fields.find(key);
        if (it == fields.end() || it->second.size() != size) {
            malformed("Missing column or incorrect length", name + "/" + std::string(key));
        }
        return it->second;
    }
    std::vector<double> numbers(Text key, std::size_t size, double scale = 1) const {
        const auto &tokens = column(key, size);
        std::vector<double> values;
        values.reserve(tokens.size());
        // Floating-point from_chars isn't available on all supported Apple targets.
        std::istringstream parser;
        parser.imbue(std::locale::classic());
        for (auto token : tokens) {
            parser.clear();
            parser.str(std::string(token));
            double value{};
            if (!(parser >> value) || !parser.eof() || !std::isfinite(value * scale)) {
                malformed("Invalid numeric value", name + "/" + std::string(key));
            }
            values.push_back(value * scale);
        }
        return values;
    }
    std::vector<Vec3> points(Text x, Text y, Text z, std::size_t size) const {
        auto xs = numbers(x, size, cm), ys = numbers(y, size, cm), zs = numbers(z, size, cm);
        std::vector<Vec3> result;
        result.reserve(size);
        for (std::size_t i = 0; i < size; ++i) {
            result.push_back({xs[i], ys[i], zs[i]});
        }
        return result;
    }
    // Preserve each row's original scalar strings, including exact identifiers.
    EventAttributes extra(std::size_t i, std::initializer_list<Text> used) const {
        EventValue::Object attrs;
        for (const auto &[key, tokens] : fields) {
            if (tokens.size() == rows && std::find(used.begin(), used.end(), key) == used.end()) {
                attrs.emplace_back(key, EventValue{std::string(tokens.at(i))});
            }
        }
        if (attrs.empty()) {
            return {};
        }
        return {{"jivexml", EventValue{std::move(attrs)}}};
    }
};

using TrackIndex = std::map<std::string, std::vector<TrackRef>, std::less<>>;

// A duplicate identifier cannot uniquely identify a hit, even across collections.
struct HitIndex {
    std::map<Text, std::optional<HitRef>> refs;

    void add(const Columns &c, std::size_t row, HitRef hit) {
        if (c.fields.contains("id")) {
            auto id = c.column("id", c.rows).at(row);
            if (id == "0" || id.starts_with('-')) {
                return;
            }
            auto [it, unique] = refs.try_emplace(id, hit);
            if (!unique) {
                it->second.reset();
            }
        }
    }
};

// Validate the full partition before resolving any row. A missing flat
// column is valid when every count is zero.
template <typename F>
void associations(const Columns &c, Text sizes, Text links, DiagnosticList &diags, F resolve) {
    auto counts = c.fields.find(sizes);
    auto flat = c.fields.find(links);
    if (counts == c.fields.end() && flat == c.fields.end()) {
        return;
    }
    auto warn = [&] {
        diags.warn(codes::kWarnMissingEventTarget,
                   "Missing or inconsistent " + std::string(links) + " links", c.name);
    };
    if (counts == c.fields.end() || counts->second.size() != c.rows) {
        warn();
        return;
    }
    std::span<const Text> tokens;
    if (flat != c.fields.end()) {
        tokens = flat->second;
    }
    std::vector<std::size_t> lengths;
    std::size_t total = 0;
    for (auto size : counts->second) {
        auto n = parseCount(size);
        if (!n || *n > tokens.size() - total) {
            warn();
            return;
        }
        lengths.push_back(*n);
        total += *n;
    }
    if (total != tokens.size()) {
        warn();
        return;
    }
    bool missing = false;
    for (std::size_t i = 0; i < c.rows; ++i) {
        if (!resolve(i, tokens.first(lengths[i]))) {
            missing = true;
        }
        tokens = tokens.subspan(lengths[i]);
    }
    if (missing) {
        warn();
    }
}

void tracks(const Columns &c, EventBuilder &builder, DiagnosticList &diags, TrackIndex &index,
            const HitIndex &hits) {
    auto &refs = index[c.name];
    const auto first = refs.size();
    auto output = builder.tracks(c.name);
    std::vector<std::size_t> lengths;
    std::vector<Vec3> path;
    const bool hasPoints = c.fields.contains("polylineX") || c.fields.contains("polylineY") ||
                           c.fields.contains("polylineZ");
    if (c.fields.contains("numPolyline") || hasPoints) {
        std::size_t total = 0;
        for (auto token : c.column("numPolyline", c.rows)) {
            auto n = count(token, c.name);
            if (n > std::numeric_limits<std::size_t>::max() - total) {
                malformed("Trajectory length overflow", c.name);
            }
            total += n;
            lengths.push_back(n);
        }
        if (total || hasPoints) {
            path = c.points("polylineX", "polylineY", "polylineZ", total);
        }
    } else if (!c.fields.contains("pt")) {
        malformed("Expected track parameters or a trajectory", c.name);
    }
    auto optional = [&](Text key, double scale = 1.) {
        return c.fields.contains(key) ? c.numbers(key, c.rows, scale) : std::vector<double>{};
    };
    auto pt = optional("pt"), d0 = optional("d0", cm), z0 = optional("z0", cm),
         chi2 = optional("chi2"), ndof = optional("numDoF");
    std::size_t offset = 0, shortPaths = 0;
    for (std::size_t i = 0; i < c.rows; ++i) {
        TrackInput input;
        if (!pt.empty() && std::abs(pt[i]) != 9999.) {
            input.pt = std::abs(pt[i]);
            if (pt[i] != 0) {
                input.charge = pt[i] > 0 ? 1. : -1.;
            }
        }
        if (!d0.empty()) {
            input.d0 = d0[i];
        }
        if (!z0.empty()) {
            input.z0 = z0[i];
        }
        if (!chi2.empty()) {
            input.chi2 = chi2[i];
        }
        if (!ndof.empty()) {
            input.ndof = ndof[i];
        }
        input.attributes = c.extra(i, {"polylineX", "polylineY", "polylineZ", "numPolyline", "chi2",
                                       "numDoF", "d0", "z0", "pt", "hits", "covMatrix"});
        auto track = output.add(std::move(input));
        refs.push_back(track);
        auto n = lengths.empty() ? 0 : lengths[i];
        if (n < 2) {
            ++shortPaths;
        }
        track.setTrajectory(std::span<const Vec3>(path).subspan(offset, n));
        offset += n;
    }
    associations(c, "numHits", "hits", diags, [&](std::size_t i, std::span<const Text> ids) {
        std::vector<HitRef> targets;
        for (auto id : ids) {
            auto it = hits.refs.find(id);
            if (it != hits.refs.end() && it->second) {
                targets.push_back(*it->second);
            }
        }
        if (ids.empty() || !targets.empty()) {
            refs.at(first + i).setHits(targets);
        }
        return targets.size() == ids.size();
    });
    if (shortPaths) {
        diags.info(codes::kInfoTrackWithoutSegment,
                   std::to_string(shortPaths) + " tracks without sampled segments", c.name);
    }
}

// JiveXML omits the coordinate along the wire. Use the Atlantis
// ATRTData reference radius for radial wires and z=0 for axial wires.
void driftCircles(const Columns &c, EventBuilder &builder, DiagnosticList &diags, HitIndex &index) {
    auto phi = c.numbers("phi", c.rows);
    auto rhoz = c.numbers("rhoz", c.rows, cm);
    auto drift = c.numbers("driftR", c.rows, cm);
    auto sub = c.numbers("sub", c.rows);
    std::optional<HitCollection> barrel, endcap;
    bool skipped = false;
    for (std::size_t i = 0; i < c.rows; ++i) {
        const bool radial = sub[i] == 0 || sub[i] == 3;
        if (!radial && sub[i] != 1 && sub[i] != 2) {
            skipped = true;
            continue;
        }
        const double endcapRadius = std::abs(rhoz[i]) > 280 * cm ? 70 * cm : 81 * cm;
        const double r = radial ? endcapRadius : rhoz[i];
        if (r < 0 || drift[i] < 0) {
            malformed("Negative TRT radius", c.name);
        }
        auto &hits = radial ? endcap : barrel;
        if (!hits) {
            hits = builder.hits(c.name + (radial ? " (endcap projection)" : " (XY projection)"));
        }
        HitInput input;
        if (c.fields.contains("id")) {
            input.channelId = c.column("id", c.rows).at(i);
        }
        input.attributes = c.extra(i, {"id", "driftR"});
        const double x = std::cos(phi[i]), y = std::sin(phi[i]);
        EventDriftCircle circle{{r * x, r * y, radial ? rhoz[i] : 0}, drift[i]};
        if (radial) {
            circle.axis = {x, y, 0};
        }
        index.add(c, i, hits->addDriftCircle(circle, std::move(input)));
    }
    if (barrel) {
        diags.warn(codes::kWarnJiveCollection,
                   "TRT barrel drift circles projected onto z=0. Longitudinal position unavailable",
                   c.name);
    }
    if (endcap) {
        diags.warn(
            codes::kWarnJiveCollection,
            "TRT endcap drift circles projected at reference radii. Radial position unavailable",
            c.name);
    }
    if (skipped) {
        diags.warn(codes::kWarnJiveCollection, "Skipped unknown TRT subdetector", c.name);
    }
}

// RVx uses row indices into sgkey, not Track.id. Historical files can
// omit tracks entirely, or contain inconsistent lists of -1 placeholders.
// Keep the vertex and never shift a broken link onto a different row.
void vertices(const Columns &c, EventBuilder &builder, const TrackIndex &index,
              DiagnosticList &diags) {
    auto output = builder.vertices(c.name);
    auto xyz = c.points("x", "y", "z", c.rows);
    std::vector<VertexRef> refs;
    for (std::size_t i = 0; i < c.rows; ++i) {
        refs.push_back(output.add({xyz[i], c.extra(i, {"x", "y", "z", "tracks", "covMatrix"})}));
    }
    associations(c, "numTracks", "tracks", diags, [&](std::size_t i, std::span<const Text> links) {
        auto names = c.fields.find("sgkey");
        if (names == c.fields.end() || names->second.size() != c.rows) {
            return false;
        }
        auto collection = index.find(names->second[i]);
        std::vector<TrackRef> targets;
        for (auto token : links) {
            const auto row = parseCount(token);
            if (collection == index.end() || !row || *row >= collection->second.size()) {
                return false;
            }
            targets.push_back(collection->second[*row]);
        }
        refs[i].setTracks(targets);
        return true;
    });
}
} // namespace

EventReadResult fromJiveXml(std::string_view xml) {
    pugi::xml_document doc;
    // pugixml skips the DTD and never resolves external entities.
    auto parsed = doc.load_buffer(xml.data(), xml.size(), pugi::parse_default, pugi::encoding_utf8);
    if (!parsed) {
        malformed(parsed.description(), "byte " + std::to_string(parsed.offset));
    }
    auto root = doc.document_element();
    if (Text(root.name()) != "Event" || root.next_sibling() || xml.find('\0') != Text::npos) {
        malformed("Expected one JiveXML Event", "Event");
    }
    EventHeader header;
    EventValue::Object metadata;
    for (auto attr : root.attributes()) {
        Text key = attr.name();
        if (key == "runNumber") {
            header.runNumber = attr.value();
        } else if (key == "eventNumber") {
            header.eventNumber = attr.value();
        } else {
            metadata.emplace_back(key, EventValue{std::string(attr.value())});
        }
    }
    auto key = header.runNumber.value_or("unknown") + "/" + header.eventNumber.value_or("unknown");
    EventBuilder builder(key, std::move(header));
    if (!metadata.empty()) {
        builder.setAttributes({{"jivexml", EventValue{std::move(metadata)}}});
    }
    EventReadResult result;
    HitIndex hitIndex;
    for (auto node : root.children()) {
        Text type = node.name();
        if (type == "Track" || type == "RVx") {
            continue;
        }
        if (node.type() != pugi::node_element) {
            malformed("Unexpected text in Event", key);
        }
        if (type == "TRT" && node.child("driftR")) {
            Columns c(node);
            if (c.rows) {
                driftCircles(c, builder, result.diags, hitIndex);
            }
            continue;
        }
        if (type != "S3D" && type != "STC") {
            result.diags.warn(codes::kWarnJiveCollection, "Skipped unsupported JiveXML collection",
                              type);
            continue;
        }
        Columns c(node);
        if (!c.rows) {
            continue;
        }

        auto hits = builder.hits(c.name);
        const bool strip = type == "STC";
        auto xyz = strip ? c.points("x0", "y0", "z0", c.rows) : c.points("x", "y", "z", c.rows);
        std::vector<Vec3> ends;
        if (strip) {
            ends = c.points("x1", "y1", "z1", c.rows);
        }
        for (std::size_t i = 0; i < c.rows; ++i) {
            HitInput input;
            if (strip) {
                input.segment = EventSegment{xyz[i], ends[i]};
            } else {
                input.position = xyz[i];
            }
            if (c.fields.contains("id")) {
                input.channelId = c.column("id", c.rows).at(i);
            }
            input.attributes =
                c.extra(i, {"x", "y", "z", "x0", "x1", "y0", "y1", "z0", "z1", "id"});
            hitIndex.add(c, i, hits.add(std::move(input)));
        }
    }
    TrackIndex index;
    for (auto node : root.children("Track")) {
        Columns c(node);
        if (c.rows) {
            tracks(c, builder, result.diags, index, hitIndex);
        }
    }
    for (auto node : root.children("RVx")) {
        Columns c(node);
        if (c.rows) {
            vertices(c, builder, index, result.diags);
        }
    }
    result.events.push_back(builder.finish());
    return result;
}
} // namespace nodehammer
