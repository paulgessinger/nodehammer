#include "event/event_crc.hpp"
#include "event/event_data.hpp"
#include "event/event_identity.hpp"
#include <nodehammer/edm4hep_json.hpp>
#include <nodehammer/event_builder.hpp>
#include <nodehammer/event_record.hpp>
#include <nodehammer/phoenix_json.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <string>

namespace {
using namespace nodehammer;
using namespace nodehammer::detail;
constexpr auto largeId = std::uint64_t{9007199254740993ull};
constexpr auto largest = std::numeric_limits<std::uint64_t>::max();

template <class F> void rejects(std::string_view code, F action) {
    try {
        action();
        FAIL("Invalid record accepted");
    } catch (const Error &e) {
        CHECK(e.code() == code);
    }
}

using Bytes = std::vector<std::byte>;

template <typename T> void put(Bytes &bytes, std::size_t offset, T value) {
    for (std::size_t i = 0; i < sizeof(T); ++i) {
        bytes.at(offset + i) = static_cast<std::byte>((value >> (8 * i)) & 0xffu);
    }
}

// Deliberately give malformed data a valid checksum to test schema validation.
void seal(Bytes &bytes) {
    const auto body = std::span{bytes}.subspan(eventRecordHeaderSize);
    put(bytes, 8, static_cast<std::uint64_t>(body.size()));
    if (bytes.at(4) == std::byte{}) {
        put(bytes, 16, static_cast<std::uint64_t>(body.size()));
    }
    put(bytes, 24, eventCrc32(body));
}

EventScene linkedEvent() {
    EventValue::Array labels{{std::int64_t{42}}, {largest}, {false},
                             {nullptr},          {-0.},     {std::string{"a\0b", 3}}};
    EventBuilder builder("event/7",
                         {.runNumber = "001",
                          .eventNumber = "7",
                          .timeStamp = largest,
                          .attributes = {{"source", {EventAttributes{{"labels", {labels}}}}}}});
    builder.setDetectorRevision("tracker/A");
    builder.setAttributes({{"calibration", {-0.25}}});
    const DetectorElementKey sensor{"pixel", largeId};
    auto truth =
        builder.mcParticles("truth").add({.pdg = 11, .mass = 0.00051, .charge = -1., .time = 2.});
    auto child = builder.mcParticles("truth").add({.pdg = 22});
    truth.addDaughter(child);
    child.addParent(truth);
    auto hits = builder.hits("hits");
    auto hit = hits.add({.position = Vec3{1, 2, 3},
                         .element = sensor,
                         .channelId = "00015",
                         .time = 0.,
                         .energyDeposit = -0.25,
                         .circular = true});
    hit.setParticle(truth);
    hits.add({.element = DetectorElementKey{"strips", largest}});
    auto tracks = builder.tracks("tracks");
    auto track = tracks.add({.charge = -1., .chi2 = 0., .ndof = 2., .pt = 4.});
    track.setReference({.position = {1., 2., 3.}, .direction = Vec3{0., 3., 4.}});
    track.setTrajectory(std::array{Vec3{0., 0., 0.}, Vec3{1., 2., 3.}});
    track.addState({.parameters = TrackParameters{.momentum = Vec3{1., 2., 3.}, .time = 2.},
                    .flags = {.measurement = true, .material = true},
                    .location = StateLocation::FirstHit,
                    .hit = hit,
                    .element = sensor,
                    .attributes = {{"residual", {-0.5}}}});
    track.addState({.flags = {.hole = true}, .element = sensor});
    track.setHits({});
    track.addSegment(tracks.add());
    auto vertex = builder.vertices("vertices").add({.position = {1., 2., 3.}});
    vertex.addTrack(track);
    auto contribution = builder.caloContributions("steps").add({.energy = -2., .pdg = 11});
    contribution.setParticle(truth);
    auto cells = builder.caloCells("cells");
    auto a = cells.add({.energy = -0., .position = Vec3{2., 3., 4.}, .element = sensor});
    a.addContribution(contribution);
    for (int i = 0; i < 8; ++i) {
        cells.add({.energy = double(i), .cellId = std::to_string(i)});
    }
    auto b = cells.add({.energy = -7.,
                        .direction = {.phi = 0., .eta = -1.},
                        .display = {.z = 1.},
                        .time = 0.,
                        .attributes = {{"flags", {largest}}}});
    auto cluster = builder.caloClusters("clusters")
                       .add({.energy = 0.5, .intrinsicTheta = 0., .intrinsicPhi = 3.});
    cluster.addCell(a);
    cluster.addCell(b, -0.5);
    auto particle =
        builder.reconstructedParticles("particles").add({.pdg = 11, .charge = -1., .energy = 12.});
    particle.addTrack(track);
    particle.addCluster(cluster);
    particle.setStartVertex(vertex);
    vertex.addParticle(particle);
    vertex.setAssociatedParticle(particle);
    return builder.finish();
}

} // namespace

TEST_CASE("NHE1 framing is independent of host integer widths and alignment", "[event][nhe]") {
    constexpr std::string_view digits = "123456789";
    CHECK(eventCrc32(std::as_bytes(std::span{digits})) == 0xcbf43926u);
    // Independent fixture assembled with Python struct.pack and zlib.crc32.
    // The omitted tail is the empty hit metadata and fourteen empty groups.
    constexpr std::array<unsigned char, 181> golden{
        'N', 'H', 'E', '1', 0,   0,   0,   0,   153, 0,  0, 0,   0, 0, 0, 0,  153, 0, 0, 0, 0,
        0,   0,   0,   37,  189, 102, 160, 1,   0,   0,  0, 'k', 0, 0, 0, 0,  0,   0, 0, 0, 1,
        0,   0,   0,   1,   0,   0,   0,   'u', 3,   1,  0, 0,   0, 0, 0, 32, 0,   0, 0, 0, 0,
        1,   0,   0,   0,   1,   0,   0,   0,   'H', 1,  0, 0,   0, 1, 0, 0,  0,   0, 0, 0, 240,
        63,  0,   0,   0,   0,   0,   0,   0,   192, 0,  0, 0,   0, 0, 0, 0,  0,   0, 1, 1, 0,
        0,   0,   'E', 1,   0,   0,   0,   0,   0,   32, 0, 0,   0, 0, 0, 1};
    const auto expected = std::as_bytes(std::span{golden});
    EventBuilder builder{"k"};
    builder.setAttributes({{"u", {largeId}}});
    builder.hits("H").add({.position = Vec3{1., -2., 0.},
                           .element = DetectorElementKey{"E", largeId},
                           .circular = true});
    const auto actual = encodeEventRecord(builder.finish(), false);
    CHECK(std::ranges::equal(expected, actual));
    CHECK(eventRecordSize(expected.first(eventRecordHeaderSize)) == golden.size());
    Bytes stream{std::byte{1}};
    stream.insert(stream.end(), expected.begin(), expected.end());
    stream.insert(stream.end(), actual.begin(), actual.end());
    const auto offset = std::span{stream}.subspan(1);
    CHECK(eventRecordSize(offset) == golden.size());
    CHECK(decodeEventRecord(offset.first(golden.size())).key() == "k");
    CHECK_FALSE(decodeEventRecord(expected).detectorRevision());
    rejects("NH1411", [&] { (void)decodeEventRecord(offset); });
}

TEST_CASE("NHE1 preserves full builder events including sparse columns and links", "[event][nhe]") {
    const auto original = linkedEvent();
    for (const bool compress : {false, true}) {
        const auto bytes = encodeEventRecord(original, compress);
        CHECK(eventRecordSize(bytes) == bytes.size());
        CHECK(bytes.at(4) == static_cast<std::byte>(compress));
        const auto scene = decodeEventRecord(bytes);
        CHECK(scene.key() == "event/7");
        CHECK(scene.runNumber() == "001");
        CHECK(scene.eventNumber() == "7");
        CHECK(scene.detectorRevision() == "tracker/A");
        CHECK(encodeEventRecord(scene, false) == encodeEventRecord(original, false));
        const auto &e = EventAccess::get(scene);
        CHECK(e.timeStamp == largest);
        const auto &nested = std::get<EventAttributes>(e.headerAttributes.at(0).second.value);
        const auto &labels = std::get<EventValue::Array>(nested.at(0).second.value);
        CHECK(std::get<std::int64_t>(labels.at(0).value) == 42);
        CHECK(std::get<std::uint64_t>(labels.at(1).value) == largest);
        CHECK_FALSE(std::get<bool>(labels.at(2).value));
        CHECK(std::holds_alternative<std::nullptr_t>(labels.at(3).value));
        CHECK(std::signbit(std::get<double>(labels.at(4).value)));
        CHECK(std::get<std::string>(labels.at(5).value).size() == 3);
        CHECK(std::get<double>(e.attributes.at(0).second.value) == -0.25);
        const auto &hits = e.hits.at(0).rows;
        CHECK(hits.at(0).channelId == "00015");
        CHECK(hits.at(0).element->id == largeId);
        CHECK(hits.at(1).element->id == largest);
        CHECK(std::holds_alternative<std::monostate>(hits.at(1).shape));
        CHECK(resolve(e.mcParticles, *hits.at(0).particle)->pdg == 11);
        const auto &tracks = e.tracks.at(0).rows;
        CHECK(std::get<TrackParameters>(tracks.at(0).reference).direction == Vec3{0., 0.6, 0.8});
        CHECK(tracks.at(0).trajectory.size() == 2);
        REQUIRE(tracks.at(0).hits);
        CHECK(tracks.at(0).hits->empty());
        CHECK_FALSE(tracks.at(1).hits);
        const auto &states = tracks.at(0).states.value();
        CHECK(states.at(0).location == StateLocation::FirstHit);
        CHECK(states.at(0).flags.material);
        CHECK(states.at(0).flags.measurement);
        CHECK(resolve(e.hits, *states.at(0).hit) == &hits.at(0));
        CHECK(states.at(1).flags.hole);
        CHECK(states.at(1).element->id == largeId);
        const auto &cells = e.caloCells.at(0).rows;
        REQUIRE(cells.size() == 10);
        CHECK(std::signbit(cells.at(0).energy));
        CHECK(cells.at(0).element->readout == "pixel");
        CHECK(cells.at(0).contributions->at(0).row == 0);
        CHECK(cells.at(8).cellId == "7");
        CHECK(cells.at(9).direction.eta == -1.);
        CHECK(cells.at(9).attributes.at(0).first == "flags");
        CHECK(cells.at(9).energy == -7.);
        CHECK(cells.at(9).time == 0.);
        CHECK_FALSE(cells.at(8).time);
        const auto &cluster = e.caloClusters.at(0).rows.at(0);
        CHECK_FALSE(cluster.weights.at(0));
        CHECK(cluster.weights.at(1) == -0.5);
        CHECK(resolve(e.caloCells, cluster.hits->at(1)) == &cells.at(9));
        const auto &p = e.reconstructedParticles.at(0).rows.at(0);
        CHECK(resolve(e.vertices, *p.startVertex) == &e.vertices.at(0).rows.at(0));
        CHECK(resolve(e.tracks, p.tracks->at(0)) == &tracks.at(0));
        CHECK(resolve(e.caloClusters, p.clusters->at(0)) == &cluster);
    }
}

TEST_CASE("NHE1 stores dense calorimeter triples in ordered float64 columns", "[event][nhe]") {
    constexpr std::size_t n = 2048;
    std::vector<double> energy(n), eta(n), phi(n);
    for (std::size_t i = 0; i < n; ++i) {
        energy[i] = static_cast<double>(i) - 1000.5;
        eta[i] = static_cast<double>(i % 10) * 0.1;
        phi[i] = static_cast<double>(i % 32) * 0.01;
    }
    EventBuilder b{"dense"};
    b.caloCells("AllCalo").extend({.energy = energy, .eta = eta, .phi = phi});
    const auto event = b.finish();
    const auto raw = encodeEventRecord(event, false);
    const auto packed = encodeEventRecord(event);
    CHECK(raw.size() < 24 * n + 256);
    CHECK(packed.size() < raw.size() / 2);
    const auto result = decodeEventRecord(packed);
    const auto &cells = EventAccess::get(result).caloCells.at(0).rows;
    REQUIRE(cells.size() == n);
    for (std::size_t i = 0; i < n; ++i) {
        if (cells[i].energy != energy[i] || cells[i].direction.eta != eta[i] ||
            cells[i].direction.phi != phi[i]) {
            FAIL("Inexact calorimeter row " << i);
        }
    }
}

TEST_CASE("NHE1 retains Phoenix interchange data and EDM4hep-specific source rows",
          "[event][nhe]") {
    const auto phoenix = fromPhoenixJson(R"({"p":{
        "Tracks":{"T":[{"dparams":[1,-2,0,1,0.001],"mom":1000}]},
        "Hits":{"L":[{"type":"Line","pos":[1,2,3,4,5,6]}],"B":[{"type":"Box","pos":[0,0,0,1,2,3]}]},
        "Vertices":{"V":[{"pos":[0,1,2],"linkedTrackCollection":"T","linkedTracks":[0]}]},
        "PlanarCaloCells":{"P":{"plane":[0,0,-1,7],"cells":[{"pos":[1,2],"cellSize":0.5,"energy":1000}]}},
        "IrregularCaloCells":{"I":[{"vtx":[0,0,0,1,0,0,1,1,0,0,1,0,0,0,1,1,0,1,1,1,1,0,1,1]}]},
        "Jets":{"J":[{"phi":2,"eta":1,"energy":5}]},
        "MissingEnergy":{"M":[{"etx":-1,"ety":2}]},
        "Muons":{"M":[{"LinkedTracks":["T:0"],"LinkedClusters":[]}]},
        "Electrons":{"E":[{"pt":2}]}, "Photons":{"P":[{"energy":5}]}
    }})")
                             .events.at(0);
    CHECK(toPhoenixJson(decodeEventRecord(encodeEventRecord(phoenix))) == toPhoenixJson(phoenix));

    const auto edm = fromEdm4hepJson(R"({"e":{
        "T":{"collType":"edm4hep::TrackCollection","collID":3,"collection":[
            {"trackerHits":[{"collectionID":4294967295,"index":4}],
             "trackStates":[{"D0":2,"omega":-0.5,"location":4,"covMatrix":[4,0,5]}]}]},
        "Subset":{"collType":"edm4hep::TrackCollection","collID":4,"isSubsetColl":true,
                  "collection":[{"collectionID":3,"index":-2},{"collectionID":3,"index":0}]},
        "Other":{"collType":"custom::Weights","collID":5,"collSchemaVersion":3,
                 "collection":[{"weight":1.5}]}
    }})")
                         .events.at(0);
    const auto restored = decodeEventRecord(encodeEventRecord(edm));
    const auto &data = EventAccess::get(restored);
    CHECK(data.sourceCollections.at(1).subset->at(0).index == -2);
    CHECK(data.sourceCollections.at(2).schemaVersion == 3);
    CHECK(data.sourceCollections.at(2).untypedRows->size() == 1);
    const auto &t = data.tracks.at(0).rows.at(0);
    CHECK(t.hits->at(0).unresolvedCollectionId == 4294967295u);
    CHECK(t.hits->at(0).row == 4);
    const auto &state = t.states->at(0);
    CHECK(state.location == StateLocation::Calorimeter);
    CHECK(std::get<HelixParameters>(state.parameters).omega == -0.5);
    CHECK(state.attributes.at(0).first == "covMatrix");
}

TEST_CASE("NHE1 rejects truncated, corrupt, oversized and unsupported records", "[event][nhe]") {
    const auto event = EventBuilder{"g"}.finish();
    const auto raw = encodeEventRecord(event, false);
    auto bad = raw;
    std::string_view code = "NH1411";
    SECTION("truncated headers and bodies") {
        for (std::size_t i = 0; i < raw.size(); ++i) {
            rejects(code, [&] { (void)decodeEventRecord(std::span{raw}.first(i)); });
        }
        return;
    }
    SECTION("broken signature") { bad.at(0) = std::byte{}; }
    SECTION("version") {
        bad.at(3) = std::byte{'2'};
        code = "NH1412";
    }
    SECTION("codec") {
        bad.at(4) = std::byte{2};
        code = "NH1412";
    }
    SECTION("reserved bits") {
        bad.at(6) = std::byte{1};
        code = "NH1412";
    }
    SECTION("stored length wraps on wasm32") { put(bad, 8, std::uint64_t{1} << 32); }
    SECTION("decoded size limit") {
        bad = encodeEventRecord(event);
        put(bad, 16, std::uint64_t{(128u << 20) + 1});
    }
    SECTION("bit flip") { bad.back() ^= std::byte{1}; }
    SECTION("trailing bytes") {
        bad.emplace_back();
        seal(bad);
    }
    SECTION("forged string length") {
        put(bad, 28, 0xffffffffu);
        seal(bad);
    }
    SECTION("forged collection count") {
        put(bad, 45, 0xffffffffu);
        seal(bad);
    }
    SECTION("invalid optional tag") {
        bad.at(33) = std::byte{2};
        seal(bad);
    }
    SECTION("unrecognized metadata variant") {
        EventBuilder b{"g"};
        b.setAttributes({{"k", {nullptr}}});
        bad = encodeEventRecord(b.finish(), false);
        bad.at(50) = std::byte{255};
        seal(bad);
    }
    SECTION("two zstd frames") {
        bad = encodeEventRecord(event);
        const auto other = bad;
        bad.insert(bad.end(), other.begin() + eventRecordHeaderSize, other.end());
        seal(bad);
    }
    SECTION("incorrect zstd length") {
        bad = encodeEventRecord(event);
        put(bad, 16, std::uint64_t{77});
    }
    SECTION("invalid zstd frame") {
        bad = encodeEventRecord(event);
        bad.at(28) = std::byte{};
        seal(bad);
    }
    rejects(code, [&] { (void)decodeEventRecord(bad); });
}

TEST_CASE("NHE1 rejects invalid builder state and excessive attribute nesting", "[event][nhe]") {
    rejects("NH1407", [] { (void)encodeEventRecord({}); });
    rejects("NH1407", [] { (void)EventScene{}.detectorRevision(); });
    EventBuilder builder{"g"};
    rejects("NH1406", [&] { builder.setDetectorRevision(""); });
    builder.setDetectorRevision("revision");
    const auto bound = builder.finish();
    rejects("NH1406", [&] { builder.setDetectorRevision("old"); });
    rejects("NH1401", [&] { (void)toPhoenixJson(bound); });
    EventValue v{false};
    for (int i = 0; i < 128; ++i) {
        EventValue::Array nested;
        nested.push_back(std::move(v));
        v.value = std::move(nested);
    }
    EventBuilder deep{"nested"};
    deep.setAttributes({{"stack", std::move(v)}});
    rejects("NH1411", [&] { (void)encodeEventRecord(deep.finish()); });
}

TEST_CASE("NHE1 verifies identities before they cross the browser boundary", "[event][nhe]") {
    CHECK(validEventIdentity(""));
    const std::string valid = "a\xc2\x80\xe0\xa0\x80\xf4\x8f\xbf\xbf";
    CHECK(decodeEventRecord(encodeEventRecord(EventBuilder{valid}.finish())).key() == valid);
    rejects("NH1411", [] { (void)encodeEventRecord(EventBuilder{""}.finish()); });
    for (const std::string bad :
         {"\x80", "\xc0\x80", "\xe0\x80\x80", "\xf0\x80\x80\x80", "\xed\xa0\x80",
          "\xf4\x90\x80\x80", "\xf8", "\xe2", "\xe2\x80x"}) {
        CHECK_FALSE(validEventIdentity(bad));
        rejects("NH1411", [&] { (void)encodeEventRecord(EventBuilder{bad}.finish()); });
    }
    const std::string nul{"a\0b", 3};
    CHECK_FALSE(validEventIdentity(nul));
    rejects("NH1411",
            [&] { (void)encodeEventRecord(EventBuilder{"k", {.runNumber = nul}}.finish()); });
    rejects("NH1411",
            [&] { (void)encodeEventRecord(EventBuilder{"k", {.eventNumber = nul}}.finish()); });
    auto corrupt = encodeEventRecord(EventBuilder{"k"}.finish(), false);
    corrupt.at(32) = std::byte{0x80};
    seal(corrupt);
    rejects("NH1411", [&] { (void)decodeEventRecord(corrupt); });
}

TEST_CASE("NHE1 rejects non-unit track directions without silently renormalizing", "[event][nhe]") {
    EventBuilder b{"k"};
    b.tracks("T").add().setReference({.direction = Vec3{1., 0., 0.}});
    auto corrupt = encodeEventRecord(b.finish(), false);
    constexpr std::array<unsigned char, 8> one{0, 0, 0, 0, 0, 0, 0xf0, 0x3f};
    auto target = std::ranges::search(corrupt, std::as_bytes(std::span{one}));
    REQUIRE(!target.empty());
    target[6] = std::byte{0};
    target[7] = std::byte{0x40};
    seal(corrupt);
    rejects("NH1411", [&] { (void)decodeEventRecord(corrupt); });
}

TEST_CASE("NHE1 charges retained event allocations across a sequence of reads", "[event][nhe]") {
    const auto event = linkedEvent();
    const auto packed = encodeEventRecord(event);
    const auto raw = encodeEventRecord(event, false);
    constexpr std::size_t initial = 1u << 20;
    auto left = initial;
    REQUIRE(decodeBudgetedEvent(packed, left).valid());
    const auto cost = initial - left;
    REQUIRE(cost > packed.size());
    left = cost;
    CHECK(decodeBudgetedEvent(raw, left).valid());
    CHECK(left == 0);
    left = cost - 1;
    rejects("NH1411", [&] { (void)decodeBudgetedEvent(packed, left); });
    CHECK(left == cost - 1);
}
