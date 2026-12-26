#include <nodehammer/event_builder.hpp>
#include <nodehammer/phoenix_json.hpp>

#include "event/event_data.hpp"

#include <iostream>
#include <limits>
#include <stdexcept>
#include <type_traits>

namespace {
using namespace nodehammer;
using namespace nodehammer::detail;

static_assert(!std::is_copy_constructible_v<EventBuilder>);
static_assert(std::is_nothrow_move_constructible_v<EventBuilder>);
static_assert(std::is_copy_constructible_v<EventScene>);
static_assert(!std::is_convertible_v<HitRef, TrackRef>);
static_assert(!std::is_constructible_v<CellId, double>);
static_assert(!std::is_constructible_v<CellId, bool>);
static_assert(!std::is_constructible_v<CellId, std::nullptr_t>);

void check(bool condition, const char *message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

template <class F> void rejects(F action, std::string_view code = "NH1406") {
    try {
        action();
    } catch (const Error &e) {
        check(e.code() == code, "unexpected error code");
        return;
    }
    throw std::runtime_error("invalid operation accepted");
}

void tracksAndLifetime() {
    EventBuilder builder{"same", {.runNumber = "00017", .eventNumber = "42"}};
    auto hits = builder.hits("Pixels");
    auto tracks = builder.tracks("Fitted");
    auto hit = hits.add({.position = Vec3{32, 12, 45},
                         .element = DetectorElementKey{"Pixel", 9007199254740993ULL},
                         .time = 0.0});
    auto track = tracks.add({.charge = 1, .chi2 = 12.4, .ndof = 18});
    auto segment = tracks.add();
    auto strip = builder.hits("Strips").add({.element = DetectorElementKey{"Strip", 73}});
    EventBuilder other{"same"};
    auto foreign = other.hits("Pixels").add({.position = Vec3{1, 2, 3}});
    rejects([&] { track.addState({.hit = foreign}); });
    rejects([&] { track.addHit(foreign); });
    rejects([&] { other.vertices("v").add({}).addTrack(track); });
    rejects([&] { hits.add({}); });
    rejects([&] { hits.add({.position = Vec3{0, 1, std::numeric_limits<double>::infinity()}}); });
    rejects([&] { track.setReference({.time = std::numeric_limits<double>::quiet_NaN()}); });
    rejects([&] { hits.add({.position = Vec3{}, .box = EventBox{}}); });
    rejects([&] { hits.add({.segment = EventSegment{}, .circular = true}); });

    // Grow both levels of storage, then use the original references.
    for (int i = 0; i < 64; ++i) {
        builder.tracks(std::to_string(i));
        tracks.add();
        hits.add({.position = Vec3{1, 2, 3}});
    }
    auto event = std::move(builder);
    rejects([&] { builder.tracks("Fitted"); });
    event.tracks("Fitted").add();
    track.setReference({.direction = Vec3{1, 2, 3}});
    track.setReference({.position = {0.1, 0.2, 0.3}, .momentum = Vec3{1, 2, 3}, .time = 0});
    track.addState(
        {.parameters =
             TrackParameters{.position = {32, 12.02, 45}, .momentum = Vec3{1.1, 2, 3}, .time = 0.2},
         .flags = {.measurement = true, .material = true},
         .location = StateLocation::FirstHit,
         .hit = hit});
    track.addState({.parameters = TrackParameters{.position = {45, 17, 62}},
                    .flags = {.hole = true},
                    .element = DetectorElementKey{"Pixel", 234}});
    track.addState({.location = StateLocation::Perigee});
    track.addHit(strip);
    track.addSegment(segment);
    segment.setReference({.position = {1, 2, 3}, .direction = Vec3{0, -3, 4}, .time = 0});
    auto scene = event.finish();
    rejects([&] { (void)event.finish(); });
    rejects([&] { tracks.add(); });
    rejects([&] { track.setReference({}); });
    rejects([&] { other.tracks("Fitted").add().addHit(hit); });
    auto expired = [] {
        EventBuilder temporary{"transient"};
        return temporary.tracks("T").add();
    }();
    rejects([&] { expired.addState({}); });

    auto copy = scene;
    auto moved = std::move(scene);
    check(!scene.valid() && copy.valid() && &EventAccess::get(moved) == &EventAccess::get(copy),
          "immutable scene copies");
    check(copy.key() == "same" && copy.runNumber() == "00017" && moved.eventNumber() == "42",
          "scene identity");
    rejects([&] { (void)scene.key(); }, "NH1407");
    rejects([] { (void)EventScene{}.runNumber(); }, "NH1407");
    rejects([] { (void)EventScene{}.eventNumber(); }, "NH1407");
    const auto &e = EventAccess::get(copy);
    check(e.tracks.size() == 65 && e.tracks.front().rows.size() == 67, "named collection reuse");
    const auto &t = e.tracks.front().rows.front();
    check(t.trajectory.empty() && t.states->size() == 3 && t.chi2 == 12.4 && t.ndof == 18 &&
              std::get<TrackParameters>(t.reference).time == 0,
          "track-level reference");
    const auto &state = t.states->front();
    const auto &params = std::get<TrackParameters>(state.parameters);
    const auto *measured = resolve(e.hits, *state.hit);
    check(state.location == StateLocation::FirstHit && state.flags.measurement &&
              state.flags.material && measured && measured->element->id == 9007199254740993ULL &&
              std::get<Vec3>(measured->shape).at(1) == 12 && params.position.at(1) == 12.02 &&
              params.momentum->at(0) == 1.1 && params.time == 0.2,
          "measurement and fit");
    const auto &hole = t.states->at(1);
    check(hole.flags.hole && !hole.hit && hole.element->id == 234 &&
              !std::get<TrackParameters>(hole.parameters).momentum &&
              t.states->back().location == StateLocation::Perigee,
          "unmeasured states");
    check(t.hits->size() == 1 &&
              std::holds_alternative<std::monostate>(resolve(e.hits, t.hits->front())->shape),
          "independent element-only hit");
    const auto &p = std::get<TrackParameters>(resolve(e.tracks, t.segments->front())->reference);
    check(p.position[0] == 1 && p.time == 0 && !p.momentum && p.direction == Vec3{0, -0.6, 0.8},
          "timed global reference with unknown momentum");
}

void globalParameters() {
    EventBuilder event{"cosmics"};
    auto tracks = event.tracks("T");
    const auto track = tracks.add({.d0 = 13, .z0 = -7});
    track.setReference({.position = {1, 2, 3}});
    const auto hit = event.hits("H").add({.position = Vec3{}});
    rejects([&] { track.setReference({.direction = Vec3{}}); });
    rejects([&] { track.setReference({.momentum = Vec3{1, 0, 0}, .direction = Vec3{1, 0, 0}}); });
    rejects([&] { track.addState({.flags = {.hole = true}, .hit = hit}); });
    rejects([&] { track.addState({.flags = {.measurement = true, .hole = true}}); });
    rejects([&] { track.addState({.element = DetectorElementKey{"", 1}}); });
    const auto inf = std::numeric_limits<double>::infinity();
    rejects([&] { track.addState({.parameters = TrackParameters{.direction = Vec3{0, inf, 0}}}); });

    const auto large = std::numeric_limits<double>::max();
    const auto small = std::numeric_limits<double>::min();
    const std::array states{
        TrackState{.parameters =
                       TrackParameters{.position = {4, 5, 6}, .direction = Vec3{large, 0, 0}},
                   .flags = {.outlier = true, .material = true},
                   .hit = hit},
        TrackState{.parameters = TrackParameters{.direction = Vec3{0, -small, 0}}},
    };
    track.setStates(states);
    rejects([&] {
        track.setStates(std::array{states.front(),
                                   TrackState{.parameters = TrackParameters{.direction = Vec3{}}}});
    });
    tracks.add().setReference({.momentum = Vec3{}});
    const auto scene = event.finish();
    check(!scene.runNumber() && !scene.eventNumber(), "missing header numbers");
    const auto &rows = EventAccess::get(scene).tracks.front().rows;
    const auto &p = std::get<TrackParameters>(rows.front().reference);
    check(p.position == Vec3{1, 2, 3} && !p.momentum && !p.direction && !p.time,
          "position alone and unchanged on invalid update");
    check(std::get<TrackParameters>(rows.back().reference).momentum == Vec3{},
          "known zero momentum");
    const auto &saved = *rows.front().states;
    const auto &first = std::get<TrackParameters>(saved.front().parameters);
    check(saved.size() == 2 && saved.front().flags.material && saved.front().flags.outlier &&
              !first.momentum && first.direction == Vec3{1, 0, 0} &&
              std::get<TrackParameters>(saved.back().parameters).direction == Vec3{0, -1, 0} &&
              states.front().parameters->direction->at(0) == large,
          "normalized direction-only states and unchanged input");
}

void caloAndParticles() {
    EventBuilder event{"event", {.timeStamp = 9007199254740993ULL}};
    auto mc = event.mcParticles("Truth");
    auto parent = mc.add({.pdg = 23});
    auto child = mc.add({.pdg = 11});
    parent.addDaughter(child);
    child.addParent(parent);
    event.hits("Sim").add({.position = Vec3{}}).setParticle(child);
    auto step = event.caloContributions("Steps").add({.energy = 0.4, .time = 0});
    step.setParticle(child);
    auto cells = event.caloCells("ECAL");
    auto first = cells.add({.energy = -0.2, .cellId = "0001"});
    auto second = cells.add({.energy = 1.2, .position = Vec3{1, 2, 3}});
    second.addContribution(step);
    auto clusters = event.caloClusters("Showers");
    auto cluster = clusters.add({.energy = 4.2, .position = Vec3{1, 2, 3}, .intrinsicPhi = 0.7});
    auto sub = clusters.add({.energy = 1});
    cluster.addCluster(sub);
    cluster.addCell(first);
    rejects([&] { cluster.addCell(second, std::numeric_limits<double>::infinity()); });
    cluster.addCell(second, 0.5);
    cluster.addCell(first);
    sub.addCell(first);
    auto vertex = event.vertices("V").add({.position = {1, 2, 3}});
    auto reco = event.reconstructedParticles("Reco");
    auto particle = reco.add({.pdg = 11, .energy = 5});
    particle.addCluster(cluster);
    particle.addTrack(event.tracks("T").add());
    particle.addParticle(reco.add({.pdg = 22}));
    particle.setStartVertex(vertex);
    particle.setDecayVertex(vertex);
    vertex.addParticle(particle);
    vertex.setAssociatedParticle(particle);

    auto scene = event.finish();
    const auto &e = EventAccess::get(scene);
    const auto &shower = e.caloClusters.front().rows.front();
    check(e.timeStamp == 9007199254740993ULL && shower.energy == 4.2 && shower.hits->size() == 3 &&
              shower.weights.size() == 3 && !shower.weights.front() &&
              shower.weights.at(1) == 0.5 && !shower.weights.back() &&
              resolve(e.caloClusters, shower.clusters->front())->weights.empty(),
          "weighted membership");
    const auto *cell = resolve(e.caloCells, shower.hits->at(1));
    const auto *contribution = resolve(e.caloContributions, cell->contributions->front());
    const auto *truth = resolve(e.mcParticles, *contribution->particle);
    check(cell->energy == 1.2 && contribution->time == 0 && truth->pdg == 11 &&
              resolve(e.mcParticles, truth->parents->front())->pdg == 23 &&
              resolve(e.mcParticles, *e.hits.front().rows.front().particle) == truth,
          "truth links");
    const auto &v = e.vertices.front().rows.front();
    const auto *r = resolve(e.reconstructedParticles, *v.associatedParticle);
    check(resolve(e.vertices, *r->startVertex) == &v &&
              resolve(e.caloClusters, r->clusters->front()) == &shower &&
              resolve(e.reconstructedParticles, r->particles->front())->pdg == 22,
          "reco links");
}

void columns() {
    EventBuilder event{"columns"};
    auto hits = event.hits("Tracker");
    auto cells = event.caloCells("AllCalo");
    constexpr std::array<Vec3, 2> positions{{{1, 2, 3}, {4, 5, 6}}};
    constexpr std::array energies{-1.5, 2.0}, eta{0.0, 1.5}, phi{1.2, -0.5};
    constexpr std::array times{0.0, 3.4};
    constexpr std::array<std::uint64_t, 2> ids{0, 18446744073709551615ULL};
    constexpr std::array shortColumn{1.0};
    check(hits.extend({}) == 0 && cells.extend({}) == 0, "empty input");
    rejects([&] { hits.add({.position = Vec3{}, .channelId = -1}); });
    rejects(
        [&] { cells.add({.energy = 1.2, .cellId = std::numeric_limits<std::int64_t>::min()}); });
    check(CellId{0}.number() == 0u && CellId{ids.back()}.number() == ids.back() &&
              CellId{"-1"}.toString() == "-1",
          "numeric ID boundaries and text labels");
    hits.add({.position = Vec3{}});
    cells.add({.energy = 1.2, .cellId = "0012"});
    rejects([&] { hits.extend({.position = positions, .time = shortColumn}); });
    rejects([&] { cells.extend({.energy = energies, .eta = eta}); });
    rejects([&] { cells.extend({.energy = energies, .eta = eta, .phi = shortColumn}); });
    rejects([&] { cells.extend({.energy = energies}); });
    constexpr std::array bad{1.0, std::numeric_limits<double>::quiet_NaN()};
    rejects([&] { cells.extend({.energy = bad, .position = positions}); });
    auto h = hits.extend(
        {.position = positions, .channelId = ids, .time = times, .energyDeposit = energies});
    auto c = cells.extend({.energy = energies,
                           .eta = eta,
                           .phi = phi,
                           .cellId = ids,
                           .position = positions,
                           .time = times});
    check(h == 1 && c == 1, "failed column validation left partial rows");
    rejects([&] { (void)hits.ref(3); });
    rejects([&] { (void)cells.ref(3); });
    const auto track = event.tracks("Fit").add();
    track.setAttribute("label", EventValue{"old"});
    track.setAttribute("label", EventValue{"new"});
    track.setHits(std::array{hits.ref(h + 1), hits.ref(h)});
    track.setStates(std::array{TrackState{.hit = hits.ref(h)}});
    const auto other = event.tracks("Fit").add();
    other.setHits({});
    other.setStates({});
    const auto vertex = event.vertices("V").add({});
    vertex.setTracks(std::array{other, track});
    const auto cluster = event.caloClusters("C").add({.energy = 7});
    cluster.setCells(std::array{cells.ref(c), cells.ref(c + 1)}, std::array{0., 0.75});
    rejects([&] { cluster.setCells(std::array{cells.ref(c), cells.ref(c + 1)}, shortColumn); });
    EventBuilder foreign{"columns"};
    auto invalidHit = foreign.hits("Tracker").add({.position = Vec3{}});
    rejects([&] { track.setHits(std::array{hits.ref(h), invalidHit}); });
    rejects([&] { track.setStates(std::array{TrackState{.hit = invalidHit}}); });
    const auto scene = event.finish();
    rejects([&] { (void)hits.ref(0); });
    const auto &e = EventAccess::get(scene);
    const auto &t = e.tracks.front().rows.front();
    const auto *hit = resolve(e.hits, t.hits->front());
    const auto &padded = e.caloCells.front().rows.front().cellId;
    check(padded.text() && *padded.text() == "0012", "padded source ID");
    check(!e.hits.front().rows.front().channelId &&
              e.hits.front().rows.at(h).channelId.number() == 0u &&
              e.caloCells.front().rows.at(c).cellId.number() == 0u,
          "zero and absent source IDs");
    check(t.hits->size() == 2 && hit->time == 3.4 && hit->energyDeposit == 2 &&
              hit->channelId.number() == ids.back() && t.states->front().hit->row == 1 &&
              t.attributes.size() == 1 &&
              std::get<std::string>(t.attributes.front().second.value) == "new",
          "bulk hits");
    check(e.tracks.front().rows.back().hits->empty() &&
              e.tracks.front().rows.back().states->empty() &&
              e.vertices.front().rows.front().tracks->front().rows ==
                  std::vector<std::size_t>{1, 0},
          "known empty relations and ordered tracks");
    const auto &cl = e.caloClusters.front().rows.front();
    const auto *cell = resolve(e.caloCells, cl.hits->back());
    check(cl.weights.front() == 0 && cl.weights.back() == 0.75 &&
              resolve(e.caloCells, cl.hits->front())->energy == -1.5 &&
              cell->position == positions.back() && cell->direction.eta == 1.5 &&
              cell->direction.phi == -0.5 && cell->cellId.number() == ids.back() &&
              cell->time == 3.4,
          "bulk calorimeter data");
}

void elementBatches() {
    EventBuilder event{"chunks"};
    auto hits = event.hits("Tracker");
    auto cells = event.caloCells("AllCalo");
    constexpr std::array<std::uint64_t, 2> ids{0, 18446744073709551615ULL};
    constexpr std::array<std::uint64_t, 2> source{13, 17};
    constexpr std::array energies{-1.5, 2.0};
    constexpr std::array<Vec3, 2> positions{};
    check(hits.extend({.readout = "Pixel"}) == 0 && cells.extend({.readout = "LAr"}) == 0,
          "empty readout batches");
    rejects([&] { hits.add({.element = DetectorElementKey{"", 1}}); });
    rejects([&] { hits.extend({.elementId = ids}); });
    rejects([&] {
        hits.extend(
            {.position = positions, .readout = "Pixel", .elementId = std::span(ids).first(1)});
    });
    rejects([&] { cells.extend({.energy = energies, .cellId = source, .readout = "LAr"}); });
    rejects([&] { cells.extend({.energy = energies, .elementId = ids}); });
    rejects([&] {
        cells.extend({.energy = energies, .readout = "LAr", .elementId = std::span(ids).first(1)});
    });
    hits.extend({.channelId = source, .readout = "Pixel", .elementId = ids});
    cells.extend({.energy = energies, .readout = "LAr", .elementId = ids});
    const auto firstHit = hits.ref(1);
    const auto firstCell = cells.ref(0);
    for (std::size_t i = 1; i <= 256; ++i) {
        check(hits.extend({.position = positions, .readout = "Strip", .elementId = ids}) == 2 * i,
              "hit batch offset");
        check(cells.extend(
                  {.energy = energies, .cellId = source, .readout = "Tile", .elementId = ids}) ==
                  2 * i,
              "cell batch offset");
    }
    event.tracks("T").add().addHit(firstHit);
    event.caloClusters("C").add({}).addCell(firstCell);
    const auto scene = event.finish();
    const auto &e = EventAccess::get(scene);
    const auto *hit = resolve(e.hits, e.tracks.front().rows.front().hits->front());
    const auto *cell = resolve(e.caloCells, e.caloClusters.front().rows.front().hits->front());
    check(hit && hit->element->readout == "Pixel" && hit->element->id == ids[1] &&
              hit->channelId.number() == source[1] &&
              std::holds_alternative<std::monostate>(hit->shape) &&
              e.hits.front().rows.back().element->readout == "Strip",
          "stable hit keys");
    const auto &last = e.caloCells.front().rows.back();
    check(cell && cell->element->readout == "LAr" && cell->element->id == 0 && !cell->cellId &&
              !cell->direction.phi && last.element->readout == "Tile" &&
              last.element->id == ids[1] && last.cellId.number() == source[1],
          "stable cell keys");
}

void directions() {
    EventBuilder event{"directions"};
    auto jets = event.jets("J");
    rejects([&] { jets.add({}); });
    rejects([&] { jets.add({.direction = {.eta = 1}}); });
    rejects([&] { jets.add({.direction = {.phi = 0}}); });
    rejects([&] { event.caloCells("C").add({.direction = {.phi = 0}, .position = Vec3{}}); });
    rejects([&] { event.caloClusters("C").add({.direction = {.theta = 0}}); });
    rejects([&] { event.planarCaloCells("P", {}); });
    event.caloCells("C").add({.energy = -1,
                              .direction = {.phi = 0, .theta = 0},
                              .element = DetectorElementKey{"Tile", 0}});
    const auto scene = event.finish();
    const auto &cell = EventAccess::get(scene).caloCells.front().rows.front();
    check(cell.direction.phi == 0 && cell.element->readout == "Tile",
          "explicit zero phi and element");
    rejects([&] { (void)toPhoenixJson(scene); }, "NH1401");
}

void interchange() {
    EventBuilder event{"run/\"17\"", {.eventNumber = "00017"}};
    event.setAttributes({{"test", EventValue{true}}});
    event.hits("empty");
    event.hits("strips").add({.segment = EventSegment{{1, 2, 3}, {4, 5, 6}}});
    event.hits("boxes").add({.box = EventBox{{1, 2, 3}, {4, 5, 6}}});
    auto tracks = event.tracks("Fitted");
    auto track = tracks.add({.chi2 = 1.5, .ndof = 2, .attributes = {{"color", EventValue{"red"}}}});
    std::array<Vec3, 2> path{{{1, 2, 3}, {4, 5, 6}}};
    track.setTrajectory(path);
    path.front().at(0) = 99;
    auto second = tracks.add();
    second.setTrajectory(path);
    auto vertex = event.vertices("Primary").add({.position = {1, 2, 3}});
    vertex.addTrack(track);
    vertex.addTrack(second);
    auto cluster =
        event.caloClusters("Towers").add({.energy = 4.5, .direction = {.phi = 1, .eta = 2}});
    event.caloCells("ECAL").add({.energy = -0.1, .direction = {.phi = 0, .theta = 0}});
    auto plane = event.planarCaloCells("Plane", {.normal = {0, 0, 1}, .distance = 32});
    plane.add({.position = {1, 2}, .cellSize = 0.5, .energy = 2});
    rejects([&] { event.planarCaloCells("Plane", {.normal = {0, 0, 1}, .distance = 42}); });
    event.irregularCaloCells("Corners").add({.energy = 3});
    event.jets("J").add({.direction = {.phi = 0, .eta = 1}, .pt = 1});
    event.missingEnergy("MET").add({.etx = 2, .ety = 3});
    event.muons("L").add().addTrack(second);
    event.electrons("L").add().addTrack(track);
    event.photons("L").add().addCluster(cluster);
    auto json = toPhoenixJson(event.finish());
    auto decoded = fromPhoenixJson(json);
    const auto &e = EventAccess::get(decoded.events.front());
    check(e.key == "run/\"17\"" && e.eventNumber == "00017" && e.hits.front().rows.empty() &&
              e.attributes.size() == 1 && e.planarCaloCells.front().cells.front().energy == 2,
          "header and cells");
    const auto &first = e.tracks.front().rows.front();
    check(first.trajectory.front().at(0) == 1 && first.ndof == 2 && first.chi2 == 1.5 &&
              std::get<std::string>(first.attributes.front().second.value) == "red",
          "track construction");
    check(e.vertices.front().rows.front().tracks->front().rows == std::vector<std::size_t>{0, 1} &&
              e.muons.front().rows.front().tracks->front().row == 1 &&
              e.electrons.front().rows.front().tracks->front().row == 0 &&
              e.photons.front().rows.front().clusters->front().collection == "Towers",
          "compound links");
    check(toPhoenixJson(decoded.events) == json, "Phoenix round trip");
}

void unsupported() {
    auto rejectTrack = [](auto set) {
        EventBuilder event{"test"};
        auto track = event.tracks("T").add();
        track.setTrajectory(std::array<Vec3, 2>{});
        set(track);
        rejects([&] { (void)toPhoenixJson(event.finish()); }, "NH1401");
    };
    rejectTrack([](auto track) { track.setReference({.direction = Vec3{0, 0, 1}}); });
    rejectTrack([](auto track) { track.setReference({.position = {1, 2, 3}}); });
    rejectTrack([](auto track) { track.addState({.flags = {.hole = true}}); });
}
} // namespace

int main() {
    try {
        tracksAndLifetime();
        globalParameters();
        caloAndParticles();
        elementBatches();
        directions();
        columns();
        interchange();
        unsupported();
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
