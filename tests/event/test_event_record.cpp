#include "event/event_crc.hpp"
#include "event/event_data.hpp"
#include "event/event_identity.hpp"
#include <nodehammer/edm4hep_json.hpp>
#include <nodehammer/event_builder.hpp>
#include <nodehammer/event_record.hpp>
#include <nodehammer/phoenix_json.hpp>

#include <catch2/catch_test_macros.hpp>
#include <event_generated.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>

namespace {
using namespace nodehammer;
using namespace nodehammer::detail;
namespace fb = nodehammer::event_fbs;
constexpr auto largeId = std::uint64_t{9007199254740993ull};
constexpr auto largest = std::numeric_limits<std::uint64_t>::max();
constexpr auto metadataNaN = std::uint64_t{0x7ff8000000000035};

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

// Exercise the reader independently of the payload writer, including FlatBuffers
// that pass structural verification but violate the event schema.
Bytes rawRecord(flatbuffers::FlatBufferBuilder &builder, flatbuffers::Offset<fb::Event> root) {
    fb::FinishSizePrefixedEventBuffer(builder, root);
    Bytes bytes(eventRecordHeaderSize);
    std::memcpy(bytes.data(), "NHE1", 4);
    bytes.at(5) = std::byte{2};
    const auto body = std::as_bytes(std::span{builder.GetBufferPointer(), builder.GetSize()});
    bytes.insert(bytes.end(), body.begin(), body.end());
    seal(bytes);
    return bytes;
}

// The record's 28-byte header does not guarantee alignment for doubles.
std::vector<std::uint64_t> verifiedPayload(const Bytes &raw) {
    const auto body = std::span{raw}.subspan(eventRecordHeaderSize);
    std::vector<std::uint64_t> aligned((body.size() + 7) / 8);
    std::memcpy(aligned.data(), body.data(), body.size());
    flatbuffers::Verifier verifier(reinterpret_cast<const std::uint8_t *>(aligned.data()),
                                   body.size());
    REQUIRE(fb::VerifySizePrefixedEventBuffer(verifier));
    return aligned;
}

EventScene linkedEvent() {
    EventValue::Array labels{{std::int64_t{42}},
                             {largest},
                             {false},
                             {nullptr},
                             {-0.},
                             {std::string{"a\0b", 3}},
                             {std::bit_cast<double>(metadataNaN)}};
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
    builder.caloContributions("steps").add({.energy = -0., .pdg = 0});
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

TEST_CASE("NHE1 checksums match bitwise CRC-32 at every block boundary and tail", "[event][nhe]") {
    alignas(8) std::array<std::byte, 257> storage{};
    const auto bytes = std::span{storage}.subspan(1);
    CHECK(eventCrc32({}) == 0u);
    std::uint32_t crc = 0xffffffffu;
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        CAPTURE(i);
        bytes[i] = static_cast<std::byte>(i);
        crc ^= std::to_integer<std::uint32_t>(bytes[i]);
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^ ((crc & 1u) ? 0xedb88320u : 0u);
        }
        CHECK(eventCrc32(bytes.first(i + 1)) == ~crc);
    }
}

TEST_CASE("NHE1 framing is independent of host integer widths and alignment", "[event][nhe]") {
    constexpr std::string_view digits = "123456789";
    CHECK(eventCrc32(std::as_bytes(std::span{digits})) == 0xcbf43926u);
    EventBuilder builder{"k"};
    builder.setAttributes({{"u", {largeId}}});
    builder.hits("H").add({.position = Vec3{1., -2., 0.},
                           .element = DetectorElementKey{"E", largeId},
                           .circular = true});
    const auto actual = encodeEventRecord(builder.finish(), false);
    REQUIRE(actual.at(5) == std::byte{2});
    const auto aligned = verifiedPayload(actual);
    CHECK(fb::GetSizePrefixedEvent(aligned.data())->required_features() == 0);
    Bytes stream{std::byte{1}};
    stream.insert(stream.end(), actual.begin(), actual.end());
    const auto unaligned = std::span{stream}.subspan(1);
    CHECK(eventRecordSize(unaligned.first(eventRecordHeaderSize)) == actual.size());
    const auto scene = decodeEventRecord(unaligned);
    CHECK(scene.key() == "k");
    CHECK_FALSE(scene.detectorRevision());
    CHECK(encodeEventRecord(scene, false) == actual);
    const auto &hit = EventAccess::get(scene).hits.at(0).rows.at(0);
    REQUIRE(hit.element);
    CHECK(hit.element->id == largeId);
    CHECK(std::get<Vec3>(hit.shape) == Vec3{1., -2., 0.});
    CHECK(hit.circular);
}

TEST_CASE("NHE1 preserves drift circles with detector elements and links", "[event][nhe]") {
    EventBuilder builder{"drift"};
    builder.setDetectorRevision("tracker/A");
    const auto hits = builder.hits("TRT");
    const EventDriftCircle circle{{1., -2., 3.}, 1.125, {-2., 3., 0.5}};
    const auto measured = hits.addDriftCircle(
        circle, {.element = DetectorElementKey{"straw", largeId}, .channelId = "007", .time = 3.});
    measured.setParticle(builder.mcParticles("truth").add({.pdg = 13}));
    const auto wire = hits.addDriftCircle(
        {{4., 5., 6.}, 0.}, {.element = DetectorElementKey{"straw", 42}, .channelId = largest});
    const auto track = builder.tracks("tracks").add();
    track.addHit(wire);
    track.addState({.flags = {.measurement = true}, .hit = measured});
    const auto original = builder.finish();
    const auto raw = encodeEventRecord(original, false);
    const auto aligned = verifiedPayload(raw);
    const auto *root = fb::GetSizePrefixedEvent(aligned.data());
    // Without this bit older readers would accept both hits as element-only.
    CHECK(root->required_features() == 1);
    const auto *first = root->hits()->Get(0)->rows()->Get(0);
    REQUIRE(first->drift_circle());
    CHECK_FALSE(first->position());
    CHECK_FALSE(first->circular());
    for (const auto &record : {raw, encodeEventRecord(original)}) {
        const auto scene = decodeEventRecord(record);
        const auto &data = EventAccess::get(scene);
        const auto &rows = data.hits.at(0).rows;
        const auto &decoded = std::get<EventDriftCircle>(rows.at(0).shape);
        CHECK(decoded.center == circle.center);
        CHECK(decoded.radius == circle.radius);
        CHECK(decoded.axis == circle.axis);
        CHECK(rows.at(0).element.value().id == largeId);
        CHECK(rows.at(0).channelId == "007");
        CHECK(rows.at(0).time == 3.);
        CHECK(resolve(data.mcParticles, rows.at(0).particle.value()) ==
              &data.mcParticles.at(0).rows.at(0));
        const auto &zero = std::get<EventDriftCircle>(rows.at(1).shape);
        CHECK(zero.radius == 0.);
        CHECK(zero.axis == Vec3{0., 0., 1.});
        CHECK(rows.at(1).channelId.number() == largest);
        const auto &fitted = data.tracks.at(0).rows.at(0);
        CHECK(resolve(data.hits, fitted.hits.value().at(0)) == &rows.at(1));
        CHECK(resolve(data.hits, fitted.states.value().at(0).hit.value()) == &rows.at(0));
        CHECK(encodeEventRecord(scene, false) == raw);
    }
}

TEST_CASE("NHE1 preserves full builder events including sparse columns and links", "[event][nhe]") {
    const auto original = linkedEvent();
    for (const bool compress : {false, true}) {
        const auto bytes = encodeEventRecord(original, compress);
        CHECK(eventRecordSize(bytes) == bytes.size());
        CHECK(bytes.at(4) == static_cast<std::byte>(compress));
        CHECK(bytes.at(5) == std::byte{2});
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
        CHECK(std::get<std::string>(labels.at(5).value) == std::string{"a\0b", 3});
        CHECK(std::bit_cast<std::uint64_t>(std::get<double>(labels.at(6).value)) == metadataNaN);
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
        CHECK(cells.at(8).cellId.number() == 7u);
        CHECK(cells.at(9).direction.eta == -1.);
        CHECK(cells.at(9).attributes.at(0).first == "flags");
        CHECK(cells.at(9).energy == -7.);
        CHECK(cells.at(9).time == 0.);
        CHECK_FALSE(cells.at(8).time);
        const auto &step = e.caloContributions.at(0).rows.at(1);
        CHECK(std::signbit(step.energy));
        CHECK(step.pdg == 0);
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

    const auto aligned = verifiedPayload(raw);
    const auto *root = fb::GetSizePrefixedEvent(aligned.data());
    CHECK(root->required_features() == 0);
    REQUIRE(root->calo_cells());
    REQUIRE(root->calo_cells()->size() == 1);
    const auto *columns = root->calo_cells()->Get(0);
    CHECK(columns->name()->str() == "AllCalo");
    REQUIRE(columns->eta());
    REQUIRE(columns->phi());
    CHECK_FALSE(columns->eta()->rows());
    CHECK_FALSE(columns->phi()->rows());
    CHECK_FALSE(columns->extras());
    const auto checkColumn = [](const flatbuffers::Vector<double> *values,
                                const std::vector<double> &expected) {
        REQUIRE(values->size() == expected.size());
        CHECK(std::equal(values->begin(), values->end(), expected.begin()));
    };
    checkColumn(columns->energy(), energy);
    checkColumn(columns->eta()->values(), eta);
    checkColumn(columns->phi()->values(), phi);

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

TEST_CASE("NHE1 stores uint64 ID deltas and preserves sparse positions and source labels",
          "[event][nhe]") {
    EventBuilder builder{"ids"};
    constexpr std::array<std::uint64_t, 6> ids{0, largest, 0, largeId, largeId, largeId - 1};
    constexpr std::array<std::uint64_t, 6> deltas{0, largest, 1, largeId, 0, largest};
    const std::array<double, ids.size()> energy{};
    builder.caloCells("dense").extend({.energy = energy, .cellId = ids});
    const auto mixed = builder.caloCells("mixed");
    mixed.add({.cellId = "0001"});
    mixed.add({.cellId = "1", .element = DetectorElementKey{"E", 12}});
    mixed.add({.position = Vec3{}});
    mixed.add({.cellId = "unknown"});
    mixed.add({.cellId = 7, .element = DetectorElementKey{"E", 11}});
    builder.caloClusters("cluster").add({.cellId = largest});
    builder.caloClusters("cluster").add({.cellId = 0});
    const auto plane = builder.planarCaloCells("plane", {.normal = {1, 0, 0}});
    plane.add({.cellId = 9});
    plane.add({.cellId = 0});
    builder.irregularCaloCells("irregular").add({.cellId = largeId});
    builder.irregularCaloCells("irregular").add({.cellId = largeId});
    const auto hits = builder.hits("hits");
    hits.add({.element = DetectorElementKey{"H", 5}, .channelId = largest});
    hits.add({.position = Vec3{}, .channelId = "strip"});
    hits.add({.element = DetectorElementKey{"H", 8}, .channelId = 0});
    const auto original = builder.finish();
    const auto raw = encodeEventRecord(original, false);
    const auto aligned = verifiedPayload(raw);
    const auto *event = fb::GetSizePrefixedEvent(aligned.data());
    CHECK(event->required_features() == 0);
    REQUIRE(event->calo_cells());
    REQUIRE(event->calo_cells()->size() == 2);
    const auto *dense = event->calo_cells()->Get(0);
    CHECK_FALSE(dense->cell_id());
    REQUIRE(dense->cell_id_delta());
    CHECK_FALSE(dense->cell_id_delta()->rows());
    const auto *values = dense->cell_id_delta()->values();
    CHECK(std::equal(values->begin(), values->end(), deltas.begin(), deltas.end()));
    const auto *sparse = event->calo_cells()->Get(1);
    REQUIRE(sparse->cell_id_delta());
    REQUIRE(sparse->cell_id_delta()->rows());
    REQUIRE(sparse->cell_id_delta()->rows()->size() == 2);
    CHECK(sparse->cell_id_delta()->rows()->Get(0) == 1);
    CHECK(sparse->cell_id_delta()->rows()->Get(1) == 4);
    REQUIRE(sparse->cell_id_delta()->values()->size() == 2);
    CHECK(sparse->cell_id_delta()->values()->Get(0) == 1);
    CHECK(sparse->cell_id_delta()->values()->Get(1) == 6);
    REQUIRE(sparse->cell_id());
    REQUIRE(sparse->cell_id()->rows());
    CHECK(sparse->cell_id()->rows()->size() == 2);
    REQUIRE(sparse->element());
    CHECK(sparse->element()->values()->Get(1)->id_delta() == largest);
    CHECK(event->calo_clusters()->Get(0)->rows()->Get(1)->cell_id_delta() == 1u);
    CHECK(event->planar_calo_cells()->Get(0)->cells()->Get(1)->cell_id_delta() == largest - 8);
    CHECK(event->irregular_calo_cells()->Get(0)->rows()->Get(1)->cell_id_delta() == 0u);
    const auto *lastHit = event->hits()->Get(0)->rows()->Get(2);
    CHECK(lastHit->channel_id_delta() == 1u);
    CHECK(lastHit->element()->id_delta() == 3);

    const auto scene = decodeEventRecord(encodeEventRecord(original));
    CHECK(encodeEventRecord(scene, false) == raw);
    const auto &data = EventAccess::get(scene);
    for (std::size_t i = 0; i < ids.size(); ++i) {
        CHECK(data.caloCells.at(0).rows.at(i).cellId.number() == ids[i]);
    }
    const auto &rows = data.caloCells.at(1).rows;
    CHECK(rows.at(0).cellId.toString() == "0001");
    CHECK(rows.at(1).cellId.number() == 1u);
    CHECK_FALSE(rows.at(2).cellId);
    CHECK(rows.at(3).cellId.toString() == "unknown");
    CHECK(rows.at(4).cellId.number() == 7u);
    CHECK(rows.at(4).element->id == 11);
    CHECK(data.caloClusters.at(0).rows.at(1).cellId.number() == 0u);
    CHECK(data.planarCaloCells.at(0).cells.at(1).cellId.number() == 0u);
    CHECK(data.irregularCaloCells.at(0).rows.at(1).cellId.number() == largeId);
    CHECK(data.hits.at(0).rows.at(2).channelId.number() == 0u);
    CHECK(data.hits.at(0).rows.at(2).element->id == 8);
}

TEST_CASE("NHE1 resets reference and element deltas for each nested vector", "[event][nhe]") {
    EventBuilder builder{"links"};
    const auto hits = builder.hits("H");
    const auto a = hits.add({.position = Vec3{}});
    const auto b = hits.add({.position = Vec3{}});
    const auto tracks = builder.tracks("T");
    const auto first = tracks.add();
    const auto second = tracks.add();
    for (const auto &track : {first, second}) {
        track.setHits(std::array{a, b, b});
        track.addState({.hit = b, .element = DetectorElementKey{"E", 9}});
        track.addState({});
        track.addState({.hit = a, .element = DetectorElementKey{"E", 7}});
    }
    builder.vertices("V").add({}).setTracks(std::array{second, first});
    const auto raw = encodeEventRecord(builder.finish(), false);
    const auto aligned = verifiedPayload(raw);
    const auto *event = fb::GetSizePrefixedEvent(aligned.data());
    CHECK(event->required_features() == 0);
    for (const auto *track : *event->tracks()->Get(0)->rows()) {
        CHECK(track->hits()->Get(0)->row_delta() == 0);
        CHECK(track->hits()->Get(2)->row_delta() == 0);
        CHECK(track->states()->Get(0)->element()->id_delta() == 9);
        CHECK(track->states()->Get(2)->element()->id_delta() == largest - 1);
        CHECK(track->states()->Get(2)->hit()->row_delta() == largest);
    }
    CHECK(event->vertices()->Get(0)->rows()->Get(0)->tracks()->Get(0)->row_deltas()->Get(1) ==
          largest);
    const auto scene = decodeEventRecord(raw);
    const auto &data = EventAccess::get(scene);
    const auto &t = data.tracks.at(0).rows.at(1);
    CHECK(t.hits->at(2).row == 1);
    CHECK(t.states->at(2).hit->row == 0);
    CHECK(t.states->at(2).element->id == 7);
    CHECK(data.vertices.at(0).rows.at(0).tracks->at(0).rows == std::vector<std::size_t>{1, 0});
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
            {"trackerHits":[{"collectionID":4294967295,"index":4},{"collectionID":0,"index":1}],
             "trackStates":[{"D0":2,"omega":-0.5,"location":4,"covMatrix":[4,0,5]}]}]},
        "Subset":{"collType":"edm4hep::TrackCollection","collID":4,"isSubsetColl":true,
                  "collection":[{"collectionID":3,"index":-2},{"collectionID":3,"index":0}]},
        "Other":{"collType":"custom::Weights","collID":5,"collSchemaVersion":3,
                 "collection":[{"weight":1.5}]}
    }})")
                         .events.at(0);
    const auto raw = encodeEventRecord(edm, false);
    const auto aligned = verifiedPayload(raw);
    const auto *event = fb::GetSizePrefixedEvent(aligned.data());
    CHECK(event->required_features() == 0);
    const auto *source = event->source_collections()->Get(1);
    CHECK(source->id_delta() == 1);
    CHECK(source->subset()->Get(0)->index_delta() == UINT32_MAX - 1);
    CHECK(source->subset()->Get(1)->collection_id_delta() == 0);
    CHECK(source->subset()->Get(1)->index_delta() == 2);
    const auto *ref = event->tracks()->Get(0)->rows()->Get(0)->hits()->Get(1);
    CHECK(ref->row_delta() == largest - 2);
    CHECK(ref->unresolved_collection_id_delta() == 1u);
    const auto restored = decodeEventRecord(raw);
    const auto &data = EventAccess::get(restored);
    CHECK(data.sourceCollections.at(1).id == 4);
    CHECK(data.sourceCollections.at(1).subset->at(0).index == -2);
    CHECK(data.sourceCollections.at(1).subset->at(1).index == 0);
    CHECK(data.sourceCollections.at(1).subset->at(1).collectionId == 3);
    CHECK(data.sourceCollections.at(2).schemaVersion == 3u);
    CHECK(data.sourceCollections.at(2).untypedRows->size() == 1);
    const auto &t = data.tracks.at(0).rows.at(0);
    CHECK(t.hits->at(0).unresolvedCollectionId == 4294967295u);
    CHECK(t.hits->at(0).row == 4);
    CHECK(t.hits->at(1).unresolvedCollectionId == 0u);
    CHECK(t.hits->at(1).row == 1);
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
    SECTION("obsolete and unknown payload formats") {
        for (const auto format : {std::byte{0}, std::byte{1}, std::byte{3}}) {
            bad.at(5) = format;
            rejects("NH1412", [&] { (void)eventRecordSize(bad); });
            rejects("NH1412", [&] { (void)decodeEventRecord(bad); });
        }
        return;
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
    SECTION("forged FlatBuffer size prefix") {
        put(bad, eventRecordHeaderSize, 0xffffffffu);
        seal(bad);
    }
    SECTION("invalid root offset") {
        put(bad, eventRecordHeaderSize + sizeof(flatbuffers::uoffset_t), 0xffffffffu);
        seal(bad);
    }
    SECTION("incorrect FlatBuffer identifier") {
        const auto id = std::as_bytes(std::span{"NHF2", 4});
        const auto match = std::ranges::search(bad, id);
        REQUIRE(!match.empty());
        match.back() = std::byte{'1'};
        seal(bad);
    }
    SECTION("unsupported required feature") {
        flatbuffers::FlatBufferBuilder b;
        bad = rawRecord(b, fb::CreateEvent(b, std::uint64_t{1} << 63, b.CreateString("key")));
        code = "NH1412";
    }
    SECTION("forged string length") {
        flatbuffers::FlatBufferBuilder b;
        const auto key = b.CreateString("key");
        bad = rawRecord(b, fb::CreateEvent(b, 0, key));
        // Builder offsets are measured from the end of the buffer.
        put(bad, bad.size() - key.o, 0xffffffffu);
        seal(bad);
    }
    SECTION("forged collection count") {
        flatbuffers::FlatBufferBuilder b;
        const auto key = b.CreateString("key");
        const auto hits = b.CreateVector<flatbuffers::Offset<fb::Hits>>({});
        fb::EventBuilder root(b);
        root.add_key(key);
        root.add_hits(hits);
        bad = rawRecord(b, root.Finish());
        put(bad, bad.size() - hits.o, 0xffffffffu);
        seal(bad);
    }
    SECTION("conflicting metadata variants even when both values are zero") {
        flatbuffers::FlatBufferBuilder b;
        const auto key = b.CreateString("key");
        const auto value = fb::CreateValue(b, false, std::int64_t{0});
        const auto attributes = b.CreateVector({fb::CreateAttributeDirect(b, "k", value)});
        fb::EventBuilder root(b);
        root.add_key(key);
        root.add_attributes(attributes);
        bad = rawRecord(b, root.Finish());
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
        bad.at(eventRecordHeaderSize) = std::byte{};
        seal(bad);
    }
    rejects(code, [&] { (void)decodeEventRecord(bad); });
}

TEST_CASE("NHE1 verifies dense and sparse calorimeter column lengths and row order",
          "[event][nhe]") {
    flatbuffers::FlatBufferBuilder b;
    const auto key = b.CreateString("key");
    const auto energy = b.CreateVector({1., 2., 3.});
    std::vector<std::uint32_t> lengths{0, 3, 1};
    const std::vector<std::uint8_t> bytes{'a', 0, 'b', 'c'};
    std::vector<std::uint32_t> rows{0, 2};
    bool valid = false;
    flatbuffers::Offset<fb::IdDeltas> numeric;
    SECTION("ordered sparse column") { valid = true; }
    SECTION("a row cannot have both text and numeric IDs") {
        numeric = fb::CreateIdDeltas(b, b.CreateVector<std::uint64_t>({0, 1, 2}));
    }
    SECTION("short dense column") { rows.clear(); }
    SECTION("sparse row count mismatch") { rows = {0}; }
    SECTION("duplicate row") { rows = {0, 0}; }
    SECTION("descending rows") { rows = {2, 1}; }
    SECTION("row out of bounds") { rows = {0, 3}; }
    SECTION("truncated string column") { lengths.back() = UINT32_MAX; }
    SECTION("trailing string column bytes") { lengths.back() = 0; }
    const auto ids = fb::CreateStringsDirect(b, &lengths, &bytes);
    const std::vector<double> times{1., 2.};
    const auto time = fb::CreateDoublesDirect(b, &times, rows.empty() ? nullptr : &rows);
    const auto name = b.CreateString("cells");
    fb::CaloCellsBuilder cells(b);
    cells.add_name(name);
    cells.add_energy(energy);
    cells.add_cell_id(ids);
    cells.add_cell_id_delta(numeric);
    cells.add_time(time);
    const auto collections = b.CreateVector({cells.Finish()});
    fb::EventBuilder root(b);
    root.add_key(key);
    root.add_calo_cells(collections);
    const auto record = rawRecord(b, root.Finish());
    if (valid) {
        const auto event = decodeEventRecord(record);
        const auto &decoded = EventAccess::get(event).caloCells.at(0).rows;
        CHECK(decoded.at(0).cellId == "");
        CHECK(decoded.at(1).cellId == std::string{"a\0b", 3});
        CHECK(decoded.at(2).cellId == "c");
        CHECK(decoded.at(0).time == 1.);
        CHECK_FALSE(decoded.at(1).time);
        CHECK(decoded.at(2).time == 2.);
    } else {
        rejects("NH1411", [&] { (void)decodeEventRecord(record); });
    }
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
    for (int i = 1; i < 128; ++i) {
        EventValue::Array nested;
        nested.push_back(std::move(v));
        v.value = std::move(nested);
    }
    EventBuilder limit{"limit"};
    limit.setAttributes({{"stack", v}});
    CHECK(decodeEventRecord(encodeEventRecord(limit.finish())).key() == "limit");
    EventBuilder deep{"nested"};
    deep.setAttributes({{"stack", {EventValue::Array{std::move(v)}}}});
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
    flatbuffers::FlatBufferBuilder b;
    const auto corrupt = rawRecord(b, fb::CreateEvent(b, 0, b.CreateString("\x80")));
    rejects("NH1411", [&] { (void)decodeEventRecord(corrupt); });
}

TEST_CASE("NHE1 rejects non-unit track directions without silently renormalizing", "[event][nhe]") {
    flatbuffers::FlatBufferBuilder b;
    const fb::Vec3 origin{0., 0., 0.}, direction{2., 0., 0.};
    const auto reference = fb::CreateParameters(b, &origin, nullptr, &direction);
    fb::TrackBuilder track(b);
    track.add_reference(reference);
    const auto rows = b.CreateVector({track.Finish()});
    const auto tracks = fb::CreateTracks(b, b.CreateString("T"), rows);
    const auto collections = b.CreateVector({tracks});
    const auto key = b.CreateString("key");
    fb::EventBuilder root(b);
    root.add_key(key);
    root.add_tracks(collections);
    const auto corrupt = rawRecord(b, root.Finish());
    rejects("NH1411", [&] { (void)decodeEventRecord(corrupt); });
}

TEST_CASE("NHE1 rejects invalid drift circles and inconsistent feature flags", "[event][nhe]") {
    flatbuffers::FlatBufferBuilder b;
    const auto element = fb::CreateElement(b, b.CreateString("straw"), 1);
    fb::HitBuilder hit(b);
    hit.add_element(element);
    fb::Vec3 center{1., 2., 3.}, axis{0., 0., 1.};
    double radius = 1.;
    std::uint64_t features = 1;
    bool include = true;
    SECTION("negative radius") { radius = -1.; }
    SECTION("nonfinite radius") { radius = std::numeric_limits<double>::quiet_NaN(); }
    SECTION("nonfinite center") { center = {0., std::numeric_limits<double>::infinity(), 0.}; }
    SECTION("nonfinite axis") { axis = {0., 0., std::numeric_limits<double>::infinity()}; }
    SECTION("zero axis even for a wire hit") {
        radius = 0.;
        axis = {};
    }
    SECTION("point and drift circle") { hit.add_position(&center); }
    SECTION("segment and drift circle") {
        const fb::Segment segment{center, axis};
        hit.add_segment(&segment);
    }
    SECTION("box and drift circle") {
        const fb::Box box{center, center};
        hit.add_box(&box);
    }
    SECTION("circular point flag on drift circle") { hit.add_circular(true); }
    SECTION("unannounced circle") { features = 0; }
    SECTION("feature without a circle") { include = false; }
    if (include) {
        const fb::DriftCircle circle{center, radius, axis};
        hit.add_drift_circle(&circle);
    }
    const auto rows = b.CreateVector({hit.Finish()});
    const auto hits = fb::CreateHits(b, b.CreateString("TRT"), rows);
    const auto collections = b.CreateVector({hits});
    const auto key = b.CreateString("key");
    fb::EventBuilder root(b);
    root.add_key(key);
    root.add_required_features(features);
    root.add_hits(collections);
    const auto corrupt = rawRecord(b, root.Finish());
    rejects("NH1411", [&] { (void)decodeEventRecord(corrupt); });
}

TEST_CASE("NHE1 charges every expanded copy of a shared FlatBuffer string", "[event][nhe]") {
    flatbuffers::FlatBufferBuilder b;
    const std::string text(8192, 'x');
    const auto id = b.CreateString(text);
    const auto record = rawRecord(b, fb::CreateEvent(b, 0, id, id, id));
    CHECK(decodeEventRecord(record).eventNumber() == text);
    auto left = text.size() * 2;
    REQUIRE(record.size() < left);
    rejects("NH1411", [&] { (void)decodeBudgetedEvent(record, left); });
    CHECK(left == text.size() * 2);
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
