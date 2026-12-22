#include <viewer/event_render_data.hpp>
#include <viewer/event_source.hpp>

#include "event/event_data.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <span>

using namespace nodehammer;
using namespace nodehammer::viewer;
using Catch::Approx;

TEST_CASE("Event source preserves Phoenix order, units and reader diagnostics") {
    const auto source = loadEvents(R"({
        "B":{"CaloCells":{"E":[{"energy":-2500,"phi":0,"eta":1}]}},
        "A":{"Hits":{"H":[{"pos":[1,2,3],"time":null}]}}
    })",
                                   "phoenix", 0.001);
    REQUIRE(source.events.size() == 2);
    CHECK(source.events.front().key() == "B");
    CHECK(source.events.back().key() == "A");
    const auto data = prepareEvent(source.events.front());
    CHECK(data.layers.at(0).batches.at(0).instances.at(0).energy == Approx(-2.5));
    REQUIRE(source.diags.size() == 1);
    CHECK(source.diags.items().at(0).code == "NH1408");
}

TEST_CASE("Event source reads EDM4hep positions without applying Phoenix scales") {
    const auto source = loadEvents(R"({"Event 1":{"ECAL":{
        "collID":17,"collType":"edm4hep::CalorimeterHitCollection",
        "collection":[{"energy":1.5,"position":{"x":10,"y":20,"z":30}}]
    }}})",
                                   "edm4hep");
    REQUIRE(source.events.size() == 1);
    CHECK(source.events.front().key() == "Event 1");
    const auto data = prepareEvent(source.events.front(), {.world_scale = 0.1f});
    const auto &cell = data.layers.at(0).batches.at(0).instances.at(0);
    CHECK(cell.energy == Approx(1.5));
    CHECK(cell.transform[3].z == Approx(3.));
}

TEST_CASE("Event source rejects unusable maps and incompatible options") {
    CHECK_THROWS_AS((void)loadEvents("{}", "phoenix"), Error);
    CHECK_THROWS_AS((void)loadEvents("{}", "edm4hep"), Error);
    CHECK_THROWS_AS((void)loadEvents(R"({"e":{}})", "unknown"), Error);
    CHECK_THROWS_AS((void)loadEvents(R"({"e":{}})", "phoenix", 0.), Error);
    CHECK_THROWS_AS((void)loadEvents(R"({"e":{}})", "edm4hep", 0.001), Error);
}

TEST_CASE("Event source demo carries distinct drawable events and linked measurements") {
    const auto source = demoEvents();
    REQUIRE(source.events.size() == 3);
    CHECK(source.events.front().key() == "demo/1");
    CHECK(source.events.at(1).key() == "demo/2");
    CHECK(source.events.back().key() == "demo/sensors");
    for (const auto &scene : std::span{source.events}.first(2)) {
        const auto data = prepareEvent(scene, {.world_scale = 0.1f});
        REQUIRE_FALSE(data.layers.empty());
        for (const auto &layer : data.layers) {
            CAPTURE(layer.name);
            CHECK(layer.rows > 0);
            CHECK(layer.drawable_rows == layer.rows);
        }
        const auto &event = nodehammer::detail::EventAccess::get(scene);
        const auto &track = event.tracks.at(0).rows.at(0);
        REQUIRE(track.states.has_value());
        REQUIRE(track.states->size() == 10);
        const auto &state = track.states->front();
        REQUIRE(state.hit.has_value());
        const auto *hit = resolve(event.hits, *state.hit);
        REQUIRE(hit != nullptr);
        const auto &params = std::get<TrackParameters>(state.parameters);
        CHECK(params.direction.has_value());
        CHECK_FALSE(params.momentum.has_value());
        CHECK(params.position == std::get<Vec3>(hit->shape));
        CHECK(std::hypot(params.position[0], params.position[1]) == Approx(34.));
        const auto &cluster = event.caloClusters.at(0).rows.at(0);
        REQUIRE(cluster.hits.has_value());
        REQUIRE_FALSE(cluster.hits->empty());
        REQUIRE(cluster.weights.size() == cluster.hits->size());
        CHECK(cluster.weights.front() == 0.5);
        CHECK(resolve(event.caloCells, cluster.hits->front()) != nullptr);
    }
}

TEST_CASE("Event source retains a signed cell until its layer or energy is filtered out") {
    EventView view;
    view.source = loadEvents(R"({"evt":{"CaloCells":{"C":[{"energy":-2500,"phi":0,"eta":1}]}}})",
                             "phoenix", 0.001);
    view.current = view.prepare(0, {});
    auto &cells = view.current.layers.at(0);
    view.select(EventSelection{0, 0});
    cells.energy_cut = 2.5f;
    view.clearHiddenSelection();
    REQUIRE(view.current.selection);
    REQUIRE_FALSE(view.fields.empty());
    CHECK(view.fields.front().second == "-2.5 GeV");
    cells.energy_cut = 2.6f;
    view.clearHiddenSelection();
    CHECK_FALSE(view.current.selection);
    CHECK(view.fields.empty());

    cells.energy_cut = 0.f;
    view.select(EventSelection{0, 0});
    cells.visible = false;
    view.clearHiddenSelection();
    CHECK_FALSE(view.current.selection);
    CHECK(view.fields.empty());
}

TEST_CASE("Event source keeps layer settings across gaps without mixing collection kinds") {
    EventView view;
    view.source = loadEvents(R"({
        "one":{"CaloCells":{"C":[{"energy":1,"eta":0,"phi":0}]}},
        "two":{"Hits":{"C":[[1,2,3]]}}
    })",
                             "phoenix");
    view.current = view.prepare(0, {});
    view.current.layers.at(0).visible = false;
    view.current.layers.at(0).energy_cut = 1.5f;
    view.current = view.prepare(1, {});
    CHECK(view.current.layers.at(0).visible);
    view.current = view.prepare(0, {});
    CHECK_FALSE(view.current.layers.at(0).visible);
    CHECK(view.current.layers.at(0).energy_cut == 1.5f);
}

TEST_CASE("Event source switches retain layer preferences but clear selection") {
    EventView view;
    view.source = loadEvents(R"({
        "one":{"Hits":{"H":[[1,2,3]]},"CaloCells":{"C":[{"energy":1,"eta":0,"phi":0}]}},
        "two":{"CaloCells":{"C":[{"energy":2,"eta":0,"phi":0}]}}
    })",
                             "phoenix");
    view.current = view.prepare(0, {});
    auto &cells = view.current.layers.at(1);
    cells.visible = false;
    cells.color = {1.f, 0.f, 0.f};
    cells.energy_cut = 0.5f;
    view.select(EventSelection{1, 0});
    REQUIRE_FALSE(view.fields.empty());
    const auto next = view.prepare(1, {.world_scale = 0.1f});
    REQUIRE(next.layers.size() == 1);
    CHECK_FALSE(next.selection.has_value());
    CHECK_FALSE(next.layers.front().visible);
    CHECK(next.layers.front().color == cells.color);
    CHECK(next.layers.front().energy_cut == 0.5f);
    CHECK(next.layers.front().batches.at(0).instances.at(0).transform[3].x == Approx(180.));
    CHECK(view.current.selection.has_value());
    CHECK(view.current.source.key() == "one");
    view.select(std::nullopt);
    CHECK_FALSE(view.current.selection.has_value());
    CHECK(view.fields.empty());
}

TEST_CASE("Event tree labels identify source rows independent of display geometry or cuts") {
    EventBuilder event{"tree"};
    event.hits("H").add({.element = DetectorElementKey{"pixel", 9007199254740993ULL}});
    auto cells = event.caloCells("C");
    cells.add({.cellId = "unknown"});
    cells.add({.energy = -2.5, .position = Vec3{0., 1., 2.}});
    const auto data = prepareEvent(event.finish(), {.cell_cut = 4.f});
    CHECK(eventRowLabel(data, {0, 0}) == "[0]  Element 9007199254740993");
    CHECK(eventRowLabel(data, {1, 1}) == "[1]  -2.5 GeV");
    CHECK(eventRowLabel(data, {1, 2}).empty());
    CHECK(eventRowLabel(data, {2, 0}).empty());
    CHECK(eventRowLabel({}, {0, 0}).empty());
}

TEST_CASE("Event tree exposes typed source collections without generating display geometry") {
    EventBuilder event{"source"};
    event.caloContributions("C").add({.energy = 5.});
    event.missingEnergy("MET").add({.etx = 1., .ety = -2.});
    event.muons("M").add({.pt = 3.});
    event.electrons("E").add({.energy = 4.});
    event.photons("P").add({.energy = 5.});
    event.reconstructedParticles("R").add({.pdg = 211});
    event.mcParticles("T").add({.pdg = 1000020040});
    EventView view;
    view.current = prepareEvent(event.finish());
    REQUIRE(view.current.layers.size() == 7);
    CHECK(view.current.instance_count == 0);
    for (std::size_t i = 0; i < view.current.layers.size(); ++i) {
        const auto &layer = view.current.layers[i];
        CAPTURE(layer.name);
        CHECK(layer.inspect_only);
        CHECK(layer.batches.empty());
        REQUIRE(layer.rows == 1);
        CHECK_FALSE(eventRowLabel(view.current, {i, 0}).empty());
        view.select(EventSelection{i, 0});
        view.clearHiddenSelection();
        REQUIRE_FALSE(view.fields.empty());
    }
    CHECK(view.fields.front().second == "1000020040");
}
