#include <viewer/event_inspector.hpp>
#include <viewer/event_render_data.hpp>

#include <nodehammer/edm4hep_json.hpp>
#include <nodehammer/event_builder.hpp>
#include <nodehammer/phoenix_json.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <glm/geometric.hpp>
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
    const auto &barrel = cells.front().transform;
    CHECK((barrel[3] - 0.5f * barrel[2]).x == Approx(1800.));
    CHECK(cells.front().energy == -3.f);
    CHECK(barrel[2].x == Approx(300. * std::asinh(0.3)));
    CHECK(cells.at(1).transform[3].z == Approx(3620.)); // 40 mm minimum depth
    CHECK(cells.at(1).row == 1);
    CHECK(cells.back().transform[3].x == Approx(700.));
    CHECK(cells.back().transform[2].x == Approx(25.));
    const auto &shower = data.layers.at(1).batches.at(0).instances.at(0);
    CHECK(shower.transform[3].x == Approx(15.));
    CHECK(shower.transform[2].x == Approx(0.));
    CHECK(data.layers.at(1).energy_cut == 0.f);
}

TEST_CASE("Forward calorimeter clusters grow from the endcap without crossing the origin") {
    // The ATLAS event's largest cluster would span 36 m at 30 mm/GeV.
    for (double sign : {-1., 1.}) {
        EventBuilder event{"ATLAS"};
        event.caloClusters("CaloCalTopoClusters")
            .add({.energy = 1200.67, .direction = {.phi = 0., .eta = sign * 4.17}});
        const auto source = event.finish();
        const auto data = prepareEvent(source);
        CHECK(data.has_scaled_towers);
        CHECK(data.has_projected_towers);
        const auto &tower = data.layers.at(0).batches.at(0).instances.at(0).transform;
        CHECK((tower[3] - 0.5f * tower[2]).z == Approx(sign * 3600.));
        CHECK((tower[3] + 0.5f * tower[2]).z == Approx(sign * 5243.58));
        const auto transverse =
            prepareEvent(source, {.calo = {.quantity = CaloQuantity::TransverseEnergy}});
        const auto &cluster = transverse.layers.at(0).batches.at(0).instances.at(0);
        CHECK(glm::length(cluster.transform[2]) == Approx(606.54).margin(0.01));
        CHECK(cluster.energy == Approx(1200.67));
    }
}

TEST_CASE("Calorimeter height modes use a fixed energy scale and honor explicit lengths") {
    EventBuilder event{"calo"};
    auto cells = event.caloCells("C");
    cells.add({.energy = 40., .direction = {.phi = 0., .eta = 0.}});
    cells.add({.energy = 0., .direction = {.phi = 0., .eta = 0.}, .display = {.length = 2000.}});
    const auto source = event.finish();
    const auto checkHeight = [&](CaloScale scale, double expected, float cap = 1800.f) {
        const CaloStyle style{.scale = scale,
                              .direction = CaloDirection::Centered,
                              .length_per_gev = 20.f,
                              .max_length = cap};
        const auto data = prepareEvent(source, {.calo = style});
        CHECK(data.calo == style);
        const auto &boxes = data.layers.at(0).batches.at(0).instances;
        CHECK(boxes.at(0).transform[3].x == Approx(1800.));
        CHECK(boxes.at(1).transform[2].x == Approx(2000.));
        CHECK(boxes.at(0).transform[2].x == Approx(expected));
    };
    checkHeight(CaloScale::Linear, 800.);
    checkHeight(CaloScale::SquareRoot, 400.);
    checkHeight(CaloScale::Logarithmic, 200. * std::log(5.));
    checkHeight(CaloScale::Asinh, 20., 20.f); // cap below the cell width
}

TEST_CASE("Only projected towers with generated lengths can change direction") {
    EventBuilder event{"calo"};
    auto clusters = event.caloClusters("C");
    clusters.add({.energy = 40.,
                  .direction = {.phi = 0., .eta = -4.},
                  .intrinsicTheta = 0.,
                  .intrinsicPhi = 0.});
    const auto data = prepareEvent(event.finish());
    const auto &tower = data.layers.front().batches.front().instances.front().transform;
    CHECK((tower[3] - 0.5f * tower[2]).z == Approx(-3600.));
    CHECK(tower[2].z < 0.f);

    EventBuilder boxes{"explicit"};
    boxes.caloCells("C").add(
        {.energy = 40., .direction = {.phi = 0., .eta = 0.}, .display = {.length = 100.}});
    const auto fixed = prepareEvent(boxes.finish());
    CHECK_FALSE(fixed.has_scaled_towers);
    CHECK_FALSE(fixed.has_projected_towers);
}

TEST_CASE("Transverse energy uses the deposit direction independently of the shower axis") {
    EventBuilder event{"calo"};
    event.planarCaloCells("P", {.normal = {0., 0., 1.}, .distance = 400.})
        .add({.position = {300., 0.}, .cellSize = 10., .energy = 10.});
    event.caloClusters("C").add({.energy = 10.,
                                 .position = Vec3{300., 0., 400.},
                                 .intrinsicTheta = 0.,
                                 .intrinsicPhi = 0.});
    const auto data = prepareEvent(
        event.finish(),
        {.calo = {.quantity = CaloQuantity::TransverseEnergy, .scale = CaloScale::Linear}});
    CHECK(data.has_scaled_towers);
    CHECK_FALSE(data.has_projected_towers);
    // Both deposits have 6 GeV transverse energy, with different placement conventions.
    const auto &plane = data.layers.at(0).batches.at(0).instances.at(0).transform;
    const auto &cluster = data.layers.at(1).batches.at(0).instances.at(0).transform;
    CHECK(plane[2].z == Approx(180.));
    CHECK(plane[3].z == Approx(490.));
    CHECK(cluster[2].z == Approx(180.));
    CHECK(cluster[3].z == Approx(400.));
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

TEST_CASE("Missing ET arrows use a common transverse scale and skip zero vectors") {
    EventBuilder event{"missing"};
    auto met = event.missingEnergy("MET");
    met.add({});
    met.add({.etx = -30., .ety = 40.});
    met.add({.etx = 150.});
    const auto data = prepareEvent(event.finish(), {.world_scale = 0.1f, .barrel_radius = 1000.f});
    const auto &layer = data.layers.at(0);
    CHECK(layer.kind == EventKind::MissingEnergy);
    CHECK(layer.rows == 3);
    CHECK(layer.drawable_rows == 2);
    CHECK(data.instance_count == 4);
    const auto &shafts = layer.batches.at(0);
    const auto &heads = layer.batches.at(1);
    CHECK(shafts.shape == EventShape::Cylinder);
    CHECK(heads.shape == EventShape::Cone);
    const auto &shaft = shafts.instances.at(0).transform;
    const auto &head = heads.instances.at(0).transform;
    CHECK(glm::length(shaft[3] - 0.5f * shaft[2] - glm::vec4{0, 0, 0, 1}) < 1.e-5f);
    CHECK(glm::length(shaft[3] + 0.5f * shaft[2] - head[3] - 0.5f * head[2]) < 1.e-5f);
    const auto tip = head[3] - 0.5f * head[2];
    CHECK(tip.x == Approx(-33.));
    CHECK(tip.y == Approx(44.));
    CHECK(tip.z == 0.f);
    const auto &larger = heads.instances.at(1).transform;
    CHECK((larger[3] - 0.5f * larger[2]).x == Approx(77.5));
}

TEST_CASE("Particle arrows mark eta and phi at the nominal barrel and endcaps") {
    EventBuilder event{"particles"};
    auto muons = event.muons("M");
    muons.add({.eta = 1.});
    muons.add({.phi = 0.});
    muons.add({.eta = 0., .phi = 0.});
    event.electrons("E").add({.eta = -std::asinh(3.), .phi = 0., .pt = 20.});
    event.photons("P").add({.energy = 500., .eta = std::asinh(3.), .phi = std::acos(0.)});
    const auto data = prepareEvent(
        event.finish(), {.world_scale = 0.1f, .barrel_radius = 1000.f, .endcap_z = 2000.f});
    REQUIRE(data.layers.size() == 3);
    CHECK(data.instance_count == 6);
    CHECK(eventRowVisible(data, {0, 0}));
    CHECK(eventRowLabel(data, {0, 2}) == "[2]  eta 0, phi 0");
    const auto tip = [&](std::size_t index, std::size_t row) {
        const auto &layer = data.layers.at(index);
        CHECK_FALSE(layer.inspect_only);
        CHECK_FALSE(layer.has_energy);
        CHECK(layer.drawable_rows == 1);
        const auto &shaft = layer.batches.at(0).instances.at(0);
        const auto &head = layer.batches.at(1).instances.at(0);
        CHECK(shaft.row == row);
        CHECK(head.row == row);
        const auto start = shaft.transform[3] - 0.5f * shaft.transform[2];
        const auto end = head.transform[3] - 0.5f * head.transform[2];
        CHECK(glm::length(end - start) == Approx(20.));
        return end;
    };
    CHECK(tip(0, 2).x == Approx(100.));
    const auto electron = tip(1, 0);
    CHECK(electron.x == Approx(200. / 3.));
    CHECK(electron.z == Approx(-200.));
    const auto photon = tip(2, 0);
    CHECK(photon.y == Approx(200. / 3.));
    CHECK(photon.z == Approx(200.));
    CHECK(data.layers.at(0).color != data.layers.at(1).color);
    CHECK(data.layers.at(1).color != data.layers.at(2).color);
    CHECK(data.layers.at(0).color != data.layers.at(2).color);
}

TEST_CASE("Hidden endcap arrows do not widen the frame around visible hits") {
    EventBuilder event{"forward"};
    event.hits("pixel").add({.position = Vec3{0., 0., 15.}});
    auto muons = event.muons("forward muons");
    muons.add({.eta = 1000., .phi = 0.});
    muons.add({.eta = -1000., .phi = 1.});
    auto data = prepareEvent(event.finish(), {.endcap_z = 3000.f, .hit_diameter = 2.f});
    const auto full = data.visibleLayerBounds();
    REQUIRE(full);
    CHECK(full->min.z == Approx(-3000.));
    CHECK(full->max.z == Approx(3000.));
    data.layers.at(1).visible = false;
    const auto hits = data.visibleLayerBounds();
    REQUIRE(hits);
    CHECK(hits->min.z == Approx(14.));
    CHECK(hits->max.z == Approx(16.));
    CHECK(data.min == full->min);
    CHECK(data.max == full->max);
    data.layers.at(0).visible = false;
    CHECK_FALSE(data.visibleLayerBounds());
}

TEST_CASE("Event render data rejects invalid scales and never contaminates bounds") {
    CHECK_THROWS(prepareEvent({}));
    EventBuilder event{"bounds"};
    event.hits("H").add({.position = Vec3{std::numeric_limits<double>::max(), 0., 0.}});
    const auto scene = event.finish();
    CHECK_THROWS(prepareEvent(scene, {.world_scale = 0.f}));
    CHECK_THROWS(prepareEvent(scene, {.cell_cut = -1.f}));
    for (float invalid : {0.f, std::numeric_limits<float>::infinity()}) {
        CHECK_THROWS(prepareEvent(scene, {.calo = {.length_per_gev = invalid}}));
        CHECK_THROWS(prepareEvent(scene, {.calo = {.max_length = invalid}}));
    }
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

TEST_CASE("Drift circles preserve wire orientation, radius and wire hits") {
    EventBuilder event{"drift"};
    auto hits = event.hits("straws");
    CHECK_THROWS_AS(hits.addDriftCircle({{}, -1}), Error);
    CHECK_THROWS_AS(hits.addDriftCircle({{}, 1, {}}), Error);
    hits.addDriftCircle({{2, 4, 6}, 1.5, {10, 0, 0}});
    hits.addDriftCircle({{2, 4, 6}, 0});
    auto json = toPhoenixJson(event.finish(), {.lengthToMm = 10});
    auto decoded = fromPhoenixJson(json, {.lengthToMm = 10});
    auto data = prepareEvent(decoded.events.front(), {.world_scale = 0.1f});
    const auto &batches = data.layers.at(0).batches;
    REQUIRE(batches.at(0).shape == EventShape::Ring);
    const auto &matrix = batches.at(0).instances.at(0).transform;
    CHECK(glm::length(matrix[0]) == Approx(0.3));
    CHECK(matrix[2].x == Approx(0.024));
    CHECK(matrix[3].z == Approx(0.6));
    CHECK(batches.at(1).shape == EventShape::Sphere);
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
