#include <viewer/event_inspector.hpp>
#include <viewer/event_render_data.hpp>

#include <nodehammer/edm4hep_json.hpp>
#include <nodehammer/event_builder.hpp>
#include <nodehammer/phoenix_json.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <limits>

using namespace nodehammer;
using namespace nodehammer::viewer;
using Catch::Approx;

TEST_CASE("Event render data keeps source rows and converts positions and sizes together") {
    EventBuilder event{"demo"};
    auto hits = event.hits("pixel");
    hits.add({.element = DetectorElementKey{"p", 3}});
    hits.add({.position = Vec3{100., 0., 20.}});
    hits.add({.box = EventBox{{0., 50., 0.}, {20., 40., 6.}}});
    auto track = event.tracks("fit").add();
    track.setTrajectory(
        std::array<Vec3, 4>{{{0., 0., 0.}, {0., 40., 0.}, {0., 40., 0.}, {0., 40., -60.}}});
    event.vertices("vertices").add({.position = {10., 20., 0.}});
    const auto data = prepareEvent(event.finish(), {.world_scale = 0.1f, .hit_diameter = 10.f});
    CHECK(data.source.key() == "demo");
    REQUIRE(data.layers.size() == 3);
    CHECK(data.instance_count == 5);
    const auto &pixels = data.layers.front();
    CHECK(pixels.drawable_rows == 2);
    CHECK(pixels.rows == 3);
    REQUIRE(pixels.batches.size() == 2);
    const auto &p = pixels.batches.front().instances.at(0);
    CHECK(p.row == 1);
    CHECK(p.transform[3].x == Approx(10.));
    CHECK(p.transform[0].x == Approx(1.));
    CHECK(pixels.batches.back().instances.at(0).transform[2].z == Approx(0.6));
    const auto &lines = data.layers.at(1).batches.at(0).instances;
    REQUIRE(lines.size() == 2);
    CHECK(lines.back().row == 0);
    CHECK(lines.front().transform[3].y == Approx(2.));
    CHECK(lines.back().transform[2].z == Approx(-6.));
    CHECK(data.min.z == Approx(-6.));
    CHECK(data.max.x == Approx(10.5));
}

TEST_CASE("Event render data never invents a trajectory or detector placement") {
    EventBuilder event{"test"};
    const auto t = event.tracks("states").add();
    t.setReference({.position = {20., 0., 0.}, .direction = Vec3{0., 1., 0.}});
    t.addState({.parameters = TrackParameters{.position = {80., 0., 0.}}});
    t.addHit(event.hits("H").add({.position = Vec3{70., 0., 0.}}));
    event.caloCells("unresolved").add({.cellId = "007"});
    const auto data = prepareEvent(event.finish());
    const auto &markers = data.layers.at(1).batches.at(0);
    CHECK(markers.shape == EventShape::Sphere);
    CHECK(markers.instances.size() == 2);
    CHECK(data.layers.back().drawable_rows == 0);
    const auto phoenix =
        fromPhoenixJson(R"({"e":{"Tracks":{"T":[{"dparams":[0,0,0,0,0]},{"pos":[[1,2,3]]}]}}})");
    const auto p = prepareEvent(phoenix.events.at(0));
    REQUIRE(p.instance_count == 1);
    CHECK(p.layers.at(0).batches.at(0).instances.at(0).row == 1);
    const auto edm = fromEdm4hepJson(R"({"e":{"T":{"collID":1,"collType":"edm4hep::TrackCollection",
        "collection":[{"trackStates":[{"referencePoint":{"x":1,"y":2,"z":3}}]}]}}})");
    CHECK(prepareEvent(edm.events.at(0)).instance_count == 0);
}

TEST_CASE("Event render data projects angular cells and preserves signed energy under cuts") {
    EventBuilder event{"calo"};
    auto c = event.caloCells("all");
    c.add({.energy = -3., .direction = {.phi = 0., .eta = 0.}});
    c.add({.energy = 0., .direction = {.phi = 0., .eta = 0., .theta = 0.}});
    c.add({.energy = 5.,
           .direction = {.phi = 0., .eta = 0.},
           .display = {.radius = 700., .length = 25.}});
    event.caloClusters("topo").add(
        {.energy = 3., .position = Vec3{15., 0., 4.}, .intrinsicTheta = 0., .intrinsicPhi = 0.});
    const auto data = prepareEvent(event.finish(), {.cell_cut = 4.f});
    const auto &layer = data.layers.at(0);
    CHECK(layer.energy_cut == 4.f);
    REQUIRE(layer.batches.size() == 1);
    const auto &cells = layer.batches.front().instances;
    REQUIRE(cells.size() == 3);
    CHECK(cells.front().transform[3].x == Approx(1800.));
    CHECK(cells.front().energy == -3.f);
    CHECK(cells.front().transform[2].x == Approx(90.));
    CHECK(cells.at(1).transform[3].z == Approx(3600.));
    CHECK(cells.at(1).row == 1);
    CHECK(cells.back().transform[3].x == Approx(700.));
    CHECK(cells.back().transform[2].x == Approx(25.));
    const auto &shower = data.layers.at(1).batches.at(0).instances.at(0);
    CHECK(shower.transform[3].x == Approx(15.));
    CHECK(shower.transform[2].x == Approx(0.));
    CHECK(data.layers.at(1).energy_cut == 0.f);
}

TEST_CASE("Event render data uses back endcap axes and anchors the jet tip") {
    EventBuilder event{"plane"};
    event.planarCaloCells("P", {.normal = {0., 0., -2.}, .distance = 100.})
        .add({.position = {20., 30.}, .cellSize = 10.});
    event.jets("J").add({.direction = {.phi = 0., .eta = 0.}, .originX = 10.});
    auto data = prepareEvent(event.finish());
    const auto plane = data.layers.at(0).batches.at(0).instances.at(0).transform;
    CHECK(plane[3].x == Approx(-20.));
    CHECK(plane[3].y == Approx(30.));
    CHECK(plane[3].z == Approx(-105.));
    const auto cone = data.layers.at(1).batches.at(0).instances.at(0).transform;
    CHECK((cone[3] - cone[2] * 0.5f).x == Approx(10.));
}

TEST_CASE("Event render data rejects invalid scales and never contaminates bounds") {
    CHECK_THROWS(prepareEvent({}));
    EventBuilder event{"bounds"};
    event.hits("H").add({.position = Vec3{std::numeric_limits<double>::max(), 0., 0.}});
    const auto scene = event.finish();
    CHECK_THROWS(prepareEvent(scene, {.world_scale = 0.f}));
    CHECK_THROWS(prepareEvent(scene, {.cell_cut = -1.f}));
    CHECK(prepareEvent(scene).instance_count == 0);
}

TEST_CASE("Track appearance uses source charge and momentum without inventing Phoenix positions") {
    const auto phoenix = fromPhoenixJson(R"({"e":{"Tracks":{"T":[
        {"dparams":[0,0,0,0,-0.1]},
        {"pos":[[0,0,0],[1,1,1]],"dparams":[1,2,3,4,0.5],"mom":100,"charge":-1},
        {"pos":[[1,2,3]]}]}}})",
                                         {.energyToGeV = 1.});
    const auto data = prepareEvent(phoenix.events.at(0));
    const auto &tracks = data.layers.at(0).tracks;
    REQUIRE(tracks.size() == 3);
    CHECK(tracks.front().charge_sign == -1.f);
    CHECK(tracks.front().log_momentum == Approx(1.f));
    CHECK(tracks.at(1).charge_sign == -1.f);
    CHECK(tracks.at(1).log_momentum == Approx(2.f));
    CHECK(tracks.back().charge_sign == 0.f);
    CHECK(tracks.back().log_momentum < -1.f);
    CHECK(data.instance_count == 2);
}

TEST_CASE("Pathless tracks keep pickable positions by default") {
    EventBuilder event{"test"};
    const auto t = event.tracks("states").add();
    t.setReference({.position = {2., 0., 0.}});
    t.addState({.parameters = TrackParameters{.position = {3., 0., 0.}}});
    const auto scene = event.finish();
    CHECK_THROWS(prepareEvent(scene, {.field_z = std::numeric_limits<float>::infinity()}));
    auto data = prepareEvent(scene);
    const auto &batch = data.layers.front().batches.front();
    CHECK(batch.instances.size() == 2);
    CHECK(data.batchStyle(0, batch).visibility == EventVisibility::All);
    data.style.states = EventVisibility::Hidden;
    CHECK(data.batchStyle(0, batch).visibility == EventVisibility::Hidden);
}

TEST_CASE("Track markers and bounds use accepted measurements while inspection keeps every state") {
    EventBuilder event{"fit"};
    const auto track = event.tracks("ckf").add();
    track.setReference({.position = {-100., 0., 0.}});
    const auto append = [&](double x, StateFlags flags) {
        track.addState({.parameters = TrackParameters{.position = {x, 0., 0.}}, .flags = flags});
    };
    append(10., {.measurement = true, .material = true});
    append(175., {.material = true});
    append(180., {.hole = true});
    append(185., {.measurement = true, .outlier = true});
    append(190., {});
    append(20., {.measurement = true});
    const auto source = event.finish();
    const auto data = prepareEvent(source);
    const auto &batches = data.layers.front().batches;
    REQUIRE(batches.size() == 2);
    CHECK(batches.front().instances.size() == 1);
    const auto &markers = batches.back();
    REQUIRE(markers.state_markers);
    REQUIRE(markers.instances.size() == 2);
    CHECK(markers.instances.front().transform[3].x == 10.f);
    CHECK(markers.instances.back().transform[3].x == 20.f);
    CHECK(data.min.x > 0.f);
    CHECK(data.max.x < 30.f);
    const auto passive = inspectTrackState(data, {0, 0}, 1);
    REQUIRE(passive);
    CHECK(passive->count == 6);
    CHECK(passive->index == 1);

    const auto all = prepareEvent(source, {.all_states = true});
    CHECK(all.layers.front().batches.back().instances.size() == 7);
    CHECK(all.min.x < -100.f);
    CHECK(all.max.x > 190.f);
}

TEST_CASE("A lone measurement stays pickable without drawing through passive states") {
    EventBuilder event{"sparse"};
    auto tracks = event.tracks("fit");
    const auto track = tracks.add();
    track.addState(
        {.parameters = TrackParameters{.position = {10., 0., 0.}}, .flags = {.measurement = true}});
    track.addState(
        {.parameters = TrackParameters{.position = {20., 0., 0.}}, .flags = {.material = true}});
    tracks.add().addState(
        {.parameters = TrackParameters{.position = {30., 0., 0.}}, .flags = {.outlier = true}});
    const auto data = prepareEvent(event.finish());
    const auto &layer = data.layers.front();
    CHECK(layer.rows == 2);
    CHECK(layer.drawable_rows == 1);
    REQUIRE(data.instance_count == 1);
    const auto &batch = layer.batches.front();
    CHECK(batch.shape == EventShape::Sphere);
    CHECK(batch.instances.front().transform[3].x == 10.f);
    CHECK(data.batchStyle(0, batch).visibility == EventVisibility::All);
}
