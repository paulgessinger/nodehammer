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

void tracks(const Columns &c, EventBuilder &builder, DiagnosticList &diags, TrackIndex &index) {
    auto &refs = index[c.name];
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
    if (c.fields.contains("hits")) {
        diags.warn(codes::kWarnJiveCollection, "Track hit associations are unsupported", c.name);
    }
    if (shortPaths) {
        diags.info(codes::kInfoTrackWithoutSegment,
                   std::to_string(shortPaths) + " tracks without sampled segments", c.name);
    }
}

// Barrel wires are parallel to Z. JiveXML omits the coordinate along the
// wire. Keep the transverse projection separate from measured space points.
void barrelCircles(const Columns &c, EventBuilder &builder, DiagnosticList &diags) {
    auto phi = c.numbers("phi", c.rows);
    auto rho = c.numbers("rhoz", c.rows, cm);
    auto drift = c.numbers("driftR", c.rows, cm);
    auto sub = c.numbers("sub", c.rows);
    std::optional<HitCollection> hits;
    bool skipped = false;
    for (std::size_t i = 0; i < c.rows; ++i) {
        if (sub[i] != 1 && sub[i] != 2) {
            skipped = true;
            continue;
        }
        if (rho[i] < 0 || drift[i] < 0) {
            malformed("Negative TRT radius", c.name);
        }
        if (!hits) {
            hits = builder.hits(c.name + " (XY projection)");
        }
        HitInput input;
        if (c.fields.contains("id")) {
            input.channelId = c.column("id", c.rows).at(i);
        }
        input.attributes = c.extra(i, {"id", "driftR"});
        hits->addDriftCircle({{rho[i] * std::cos(phi[i]), rho[i] * std::sin(phi[i]), 0}, drift[i]},
                             std::move(input));
    }
    if (hits) {
        diags.warn(codes::kWarnJiveCollection,
                   "TRT barrel drift circles projected onto z=0. Longitudinal position unavailable",
                   c.name);
    }
    if (skipped) {
        diags.warn(codes::kWarnJiveCollection, "Skipped non-barrel TRT rows without straw geometry",
                   c.name);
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
        refs.push_back(output.add({xyz[i], c.extra(i, {"x", "y", "z", "tracks"})}));
    }
    if (!c.fields.contains("numTracks") && !c.fields.contains("tracks")) {
        return;
    }
    auto warn = [&] {
        diags.warn(codes::kWarnMissingEventTarget, "Missing or inconsistent vertex track links",
                   c.name);
    };
    if (!c.fields.contains("tracks") || !c.fields.contains("numTracks") ||
        !c.fields.contains("sgkey")) {
        warn();
        return;
    }
    const auto &names = c.fields.at("sgkey");
    const auto &links = c.fields.at("tracks");
    const auto &sizes = c.fields.at("numTracks");
    if (names.size() != c.rows || sizes.size() != c.rows) {
        warn();
        return;
    }
    std::vector<std::size_t> lengths;
    lengths.reserve(c.rows);
    std::size_t total = 0;
    for (auto size : sizes) {
        const auto n = parseCount(size);
        if (!n || *n > links.size() - total) {
            warn();
            return;
        }
        lengths.push_back(*n);
        total += *n;
    }
    if (total != links.size()) {
        warn();
        return;
    }
    std::size_t offset = 0;
    bool missing = false;
    for (std::size_t i = 0; i < c.rows; ++i) {
        auto collection = index.find(names[i]);
        std::vector<TrackRef> targets;
        const auto n = lengths[i];
        for (auto token : std::span(links).subspan(offset, n)) {
            if (collection == index.end()) {
                continue;
            }
            const auto row = parseCount(token);
            if (row && *row < collection->second.size()) {
                targets.push_back(collection->second[*row]);
            }
        }
        if (targets.size() == n) {
            refs[i].setTracks(targets);
        } else {
            missing = true;
        }
        offset += n;
    }
    if (missing) {
        warn();
    }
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
    TrackIndex index;
    for (auto node : root.children("Track")) {
        Columns c(node);
        if (c.rows) {
            tracks(c, builder, result.diags, index);
        }
    }
    for (auto node : root.children()) {
        Text type = node.name();
        if (type == "Track") {
            continue;
        }
        if (node.type() != pugi::node_element) {
            malformed("Unexpected text in Event", key);
        }
        if (type == "TRT" && node.child("driftR")) {
            Columns c(node);
            if (c.rows) {
                barrelCircles(c, builder, result.diags);
            }
            continue;
        }
        if (type != "S3D" && type != "STC" && type != "RVx") {
            result.diags.warn(codes::kWarnJiveCollection, "Skipped unsupported JiveXML collection",
                              type);
            continue;
        }
        Columns c(node);
        if (!c.rows) {
            continue;
        }
        if (type == "RVx") {
            vertices(c, builder, index, result.diags);
        } else {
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
                hits.add(std::move(input));
            }
        }
    }
    result.events.push_back(builder.finish());
    return result;
}
} // namespace nodehammer
