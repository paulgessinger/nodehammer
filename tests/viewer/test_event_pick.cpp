#include <viewer/config.hpp>
#include <viewer/event_pick.hpp>

#include <nodehammer/event_builder.hpp>

#include <catch2/catch_test_macros.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <limits>

using namespace nodehammer::viewer;

namespace {

struct PickScene {
    EventRenderData event;
    Camera camera;
    Config config;

    EventLayer &add(EventShape shape, glm::vec3 center, std::size_t row = 0,
                    glm::vec3 size = glm::vec3{1.f}) {
        auto &layer = event.layers.emplace_back();
        const auto world = glm::scale(glm::translate(glm::mat4{1.f}, center), size);
        layer.batches.push_back({shape, {{world, row, 0.f}}});
        return layer;
    }

    auto pick(glm::vec2 pixel = {200.f, 100.f}) const {
        return pickEvent(event, camera, config, pixel, {400.f, 200.f});
    }
};

} // namespace

TEST_CASE("event picking resolves the nearest visible surface to its original row",
          "[viewer][event_pick]") {
    PickScene scene;
    scene.add(EventShape::Sphere, {0, 0, 2}, 17);
    scene.add(EventShape::Box, {0, 0, 0}, 140003, {1, 1, 6});
    scene.add(EventShape::Box, {3, 0, 8});
    auto &cells = scene.event.layers.at(1);
    cells.has_energy = true;
    cells.energy_cut = 5.f;
    cells.batches.front().instances.front().energy = -5.f;
    // The box center is behind the marker, but its front surface is closer.
    CHECK((scene.pick() == EventSelection{1, 140003}));
    cells.energy_cut = 5.1f;
    CHECK((scene.pick() == EventSelection{0, 17}));
    scene.event.layers.front().visible = false;
    CHECK_FALSE(scene.pick());
    cells.energy_cut = 0.f;
    CHECK((scene.pick() == EventSelection{1, 140003}));
}

TEST_CASE("event picking keeps row identity across missing geometry and energy cuts",
          "[viewer][event_pick]") {
    nodehammer::EventBuilder builder{"event"};
    auto cells = builder.caloCells("AllCalo");
    cells.add({.cellId = "unknown"});
    cells.add({.energy = -2., .position = nodehammer::Vec3{0., 0., 100.}});
    cells.add({.energy = 0.1, .position = nodehammer::Vec3{0., 0., 300.}});
    PickScene scene;
    scene.event = prepareEvent(builder.finish());
    scene.camera.distance = 500.f;
    CHECK((scene.pick() == EventSelection{0, 2}));
    scene.event.layers.front().energy_cut = 1.f;
    CHECK((scene.pick() == EventSelection{0, 1}));
}

TEST_CASE("Both parts of a direction arrow pick the same visible source row",
          "[viewer][event_pick]") {
    nodehammer::EventBuilder builder{"arrows"};
    auto met = builder.missingEnergy("MET");
    met.add({});
    met.add({.etx = 50.});
    builder.photons("P").add({.eta = 0., .phi = 0.});
    PickScene scene;
    scene.event = prepareEvent(builder.finish(), {.world_scale = 0.1f, .barrel_radius = 1000.f});
    scene.camera.distance = 500.f;
    for (const float x : {20.f, 51.f}) {
        scene.camera.target.x = x;
        CHECK((scene.pick() == EventSelection{0, 1}));
    }
    scene.event.layers.at(0).visible = false;
    CHECK_FALSE(scene.pick());
    for (const float x : {85.f, 96.f}) {
        scene.camera.target.x = x;
        CHECK((scene.pick() == EventSelection{1, 0}));
    }
}

TEST_CASE("Arrow shafts retain a 1.5 pixel pick diameter at detector scale",
          "[viewer][event_pick]") {
    nodehammer::EventBuilder builder{"arrows"};
    builder.missingEnergy("MET").add({.etx = 50.});
    builder.photons("P").add({.eta = 0., .phi = 0.});
    PickScene scene;
    scene.event = prepareEvent(builder.finish(), {.world_scale = 0.1f, .barrel_radius = 1000.f});
    scene.camera.distance = 500.f;
    scene.camera.fov_deg = 90.f; // five world units per pixel at the target
    for (auto projection : {ProjectionMode::Perspective, ProjectionMode::Orthographic}) {
        scene.camera.projection = projection;
        for (std::size_t layer : {0u, 1u}) {
            scene.camera.target.x = layer == 0 ? 20.f : 85.f;
            const auto &batches = scene.event.layers.at(layer).batches;
            CHECK(scene.event.batchStyle(layer, batches.at(0)).min_pixels == 1.5f);
            CHECK(scene.event.batchStyle(layer, batches.at(1)).min_pixels == 0.f);
            CHECK((scene.pick({200.f, 100.5f}) == EventSelection{layer, 0}));
            CHECK_FALSE(scene.pick({200.f, 101.f}));
        }
    }
}

TEST_CASE("event picking follows the capped outward tower in detector world units",
          "[viewer][event_pick]") {
    nodehammer::EventBuilder event{"calo"};
    event.caloCells("AllCalo").add({.energy = -410., .direction = {.phi = 0., .eta = 0.}});
    PickScene scene;
    scene.event =
        prepareEvent(event.finish(), {.world_scale = 0.1f, .calo = {.max_length = 200.f}});
    scene.camera.target.x = 175.f; // tower spans x = 180 to 200
    CHECK_FALSE(scene.pick());
    scene.camera.target.x = 195.f;
    CHECK(scene.pick() == EventSelection{0, 0});
    scene.event.layers.front().energy_cut = 411.f;
    CHECK_FALSE(scene.pick());
    scene.event.layers.front().energy_cut = 410.f;
    CHECK(scene.pick() == EventSelection{0, 0});
    scene.camera.target.x = 205.f;
    CHECK_FALSE(scene.pick());
}

TEST_CASE("event picking uses camera depth and top-left viewport coordinates",
          "[viewer][event_pick]") {
    PickScene scene;
    scene.camera.fov_deg = 90.f;
    scene.camera.near_plane = 4.5f;
    scene.camera.far_plane = 5.5f;
    scene.add(EventShape::Sphere, {5, 2.5f, 5}, 31);
    scene.add(EventShape::Cylinder, {10, 5, 5}, 32);
    CHECK((scene.pick({300, 50}) == EventSelection{0, 31}));
    CHECK_FALSE(scene.pick({300, 150}));
    scene.camera.projection = ProjectionMode::Orthographic;
    CHECK((scene.pick({300, 50}) == EventSelection{1, 32}));
    scene.camera.near_plane = 5.6f;
    scene.camera.far_plane = 10.f;
    CHECK_FALSE(scene.pick({300, 50}));
    scene.camera.near_plane = -5.f;
    scene.add(EventShape::Sphere, {10, 5, 13}, 33);
    CHECK((scene.pick({300, 50}) == EventSelection{2, 33}));
}

TEST_CASE("event picking rejects empty or invalid viewports and singular transforms",
          "[viewer][event_pick]") {
    PickScene scene;
    CHECK_FALSE(scene.pick());
    scene.add(EventShape::Box, {0, 0, 0}, 0, {0, 1, 1});
    CHECK_FALSE(scene.pick());
    scene.add(EventShape::Box, {0, 0, 0}, 0, {100, 100, 1});
    CHECK_FALSE(scene.pick({-1, 100}));
    CHECK_FALSE(scene.pick({400, 100}));
    CHECK_FALSE(scene.pick({200, 200}));
    CHECK_FALSE(scene.pick({200, std::numeric_limits<float>::quiet_NaN()}));
    CHECK_FALSE(pickEvent(scene.event, scene.camera, scene.config, {0, 0}, {0, 100}));
}

TEST_CASE("event picking distinguishes round shapes from their bounding boxes",
          "[viewer][event_pick]") {
    PickScene scene;
    scene.camera.projection = ProjectionMode::Orthographic;
    scene.add(EventShape::Sphere, {0.4f, 0.4f, 0});
    scene.add(EventShape::Cylinder, {0.4f, 0.4f, 0});
    CHECK_FALSE(scene.pick());
    scene.add(EventShape::Box, {0.4f, 0.4f, 0}, 3);
    CHECK((scene.pick() == EventSelection{2, 3}));
}

TEST_CASE("event picking respects the direction and taper of a rotated jet cone",
          "[viewer][event_pick]") {
    PickScene scene;
    scene.camera.projection = ProjectionMode::Orthographic;
    auto &layer = scene.add(EventShape::Cone, {0.35f, 0.2f, 0}, 71);
    auto &world = layer.batches.front().instances.front().transform;
    world = glm::rotate(world, glm::radians(90.f), glm::vec3{0, 1, 0});
    CHECK_FALSE(scene.pick()); // narrow end
    world[3].x = -0.35f;
    CHECK((scene.pick() == EventSelection{0, 71})); // broad end
}

TEST_CASE("event picking skips discarded surfaces on wrapped and wide wedges",
          "[viewer][event_pick]") {
    PickScene scene;
    scene.camera.target = {3, -1, 0};
    scene.add(EventShape::Box, scene.camera.target);
    scene.config.angle_cut = true;
    scene.config.angle_cut_start_deg = 330.f;
    scene.config.angle_cut_end_deg = 20.f;
    CHECK(scene.pick());
    scene.config.event_full_azimuth = false;
    CHECK_FALSE(scene.pick());
    scene.config.angle_cut_start_deg = 20.f;
    scene.config.angle_cut_end_deg = 330.f;
    CHECK(scene.pick());
    scene.config.angle_cut_end_deg = 355.f;
    CHECK_FALSE(scene.pick());
    scene.config.event_full_azimuth = true;
    CHECK(scene.pick());
}

TEST_CASE("event picking can see the back surface when the front is clipped",
          "[viewer][event_pick]") {
    PickScene scene;
    scene.camera.yaw = glm::radians(90.f);
    scene.camera.target = {0, 1, 0};
    scene.add(EventShape::Box, scene.camera.target);
    scene.camera.far_plane = 10.f;
    CHECK(scene.pick());
    scene.config.boolean_cut = true;
    CHECK(scene.pick());
    scene.config.event_full_azimuth = false; // discard the front at positive X and Y
    CHECK_FALSE(scene.pick());
    scene.camera.far_plane = 11.f;
    CHECK(scene.pick());
}

TEST_CASE("Event picking follows projected hit size in both projections", "[viewer][event_pick]") {
    nodehammer::EventBuilder builder{"event"};
    builder.hits("pixels").add({.position = nodehammer::Vec3{}});
    PickScene scene;
    scene.event = prepareEvent(builder.finish());
    scene.camera.distance = 500.f;
    scene.camera.fov_deg = 90.f;
    for (auto projection : {ProjectionMode::Perspective, ProjectionMode::Orthographic}) {
        scene.camera.projection = projection;
        auto &style = scene.event.style;
        style.min_hit_pixels = 3.f;
        style.hit_scale = 1.f;
        CHECK(scene.pick({201, 100}));
        CHECK_FALSE(scene.pick({202, 100}));
        style.min_hit_pixels = 0.f;
        CHECK_FALSE(scene.pick({201, 100}));
        style.hit_scale = 5.f;
        CHECK(scene.pick({201, 100}));
        style.hit_opacity = 0.f;
        CHECK_FALSE(scene.pick());
        style.hit_opacity = 1.f;
    }
}

TEST_CASE("Picking shares track isolation, state markers and linked-hit filters with drawing",
          "[viewer][event_pick]") {
    using namespace nodehammer;
    EventBuilder event{"test"};
    const auto hits = event.hits("hits");
    const auto a = hits.add({.position = Vec3{-20., 0., 0.}});
    hits.add({.position = Vec3{}});
    const auto b = hits.add({.position = Vec3{20., 0., 0.}});
    const auto tracks = event.tracks("tracks");
    const auto t = tracks.add();
    t.setTrajectory(std::array<Vec3, 3>{{{-20., 10., 0.}, {0., 10., 0.}, {20., 10., 0.}}});
    t.addState({.parameters = TrackParameters{.position = {0., 20., 0.}}, .hit = a});
    t.addHit(b);
    tracks.add().setTrajectory(std::array<Vec3, 2>{{{-20., -10., 0.}, {20., -10., 0.}}});
    PickScene scene;
    scene.event = prepareEvent(event.finish());
    scene.camera.distance = 100.f;
    scene.camera.fov_deg = 90.f;
    auto &data = scene.event;
    CHECK(scene.pick() == EventSelection{0, 1});
    CHECK_FALSE(scene.pick({200, 80}));
    data.style.hits = EventVisibility::Selected;
    CHECK_FALSE(scene.pick({180, 100}));
    data.style.isolate_track = true;
    CHECK(scene.pick({200, 110}) == EventSelection{1, 1});
    data.selection = scene.pick({192, 90});
    REQUIRE(data.selection == EventSelection{1, 0});
    CHECK(scene.pick({210, 90}) == data.selection);
    CHECK_FALSE(scene.pick({200, 110}));
    CHECK(scene.pick({200, 80}) == data.selection);
    CHECK(scene.pick({180, 100}) == EventSelection{0, 0});
    CHECK_FALSE(scene.pick());
    CHECK(scene.pick({220, 100}) == EventSelection{0, 2});
    data.style.hits = EventVisibility::Hidden;
    CHECK_FALSE(scene.pick({220, 100}));
    data.style.states = EventVisibility::Hidden;
    CHECK_FALSE(scene.pick({200, 80}));
    data.style.states = EventVisibility::All;
    data.selection.reset();
    CHECK(scene.pick({200, 80}) == EventSelection{1, 0});
    CHECK_FALSE(scene.pick({200, 92}));
    data.style.track_scale = 5.f;
    CHECK(scene.pick({200, 92}) == EventSelection{1, 0});
    CHECK_FALSE(scene.pick({222, 90})); // Track width does not lengthen the path.
    data.style.track_opacity = 0.f;
    CHECK_FALSE(scene.pick({200, 90}));
}

TEST_CASE("Picking ignores discarded state markers even on supplied paths",
          "[viewer][event_pick]") {
    using namespace nodehammer;
    EventBuilder event{"test"};
    const auto track = event.tracks("fit").add();
    track.setTrajectory(std::array<Vec3, 2>{{{-20., 10., 0.}, {20., 10., 0.}}});
    track.addState(
        {.parameters = TrackParameters{.position = {0., 20., 0.}}, .flags = {.material = true}});
    track.addState(
        {.parameters = TrackParameters{.position = {0., 30., 0.}}, .flags = {.measurement = true}});
    const auto source = event.finish();
    PickScene scene;
    scene.camera.distance = 100.f;
    scene.camera.fov_deg = 90.f;
    for (bool all : {false, true}) {
        scene.event = prepareEvent(source, {.all_states = all});
        scene.event.selection = EventSelection{0, 0};
        CHECK(scene.pick({200, 90}) == scene.event.selection);
        CHECK(scene.pick({200, 80}).has_value() == all);
        CHECK(scene.pick({200, 70}) == scene.event.selection);
    }
}

TEST_CASE("Track picking sizes each end independently in perspective", "[viewer][event_pick]") {
    nodehammer::EventBuilder event{"long"};
    const auto t = event.tracks("tracks").add();
    // Two points 100 and 900 mm from the eye project 100 pixels apart.
    t.setTrajectory(std::array<nodehammer::Vec3, 2>{{{0., 0., 0.}, {900., 0., -800.}}});
    PickScene scene;
    scene.event = prepareEvent(event.finish());
    scene.event.style.min_track_pixels = 4.f;
    scene.camera.distance = 100.f;
    scene.camera.fov_deg = 90.f;
    for (const float x : {210.f, 290.f}) {
        CHECK(scene.pick({x, 101.5f}));
        CHECK_FALSE(scene.pick({x, 103.f}));
    }
}

TEST_CASE("Drift circle picking respects the open center", "[viewer][event_pick]") {
    PickScene scene;
    scene.add(EventShape::Ring, {0, 0, 0}, 9);
    CHECK_FALSE(scene.pick());
    scene.add(EventShape::Ring, {0.46f, 0, 0}, 10);
    CHECK((scene.pick() == EventSelection{1, 10}));
}

TEST_CASE("Event focus frames only the selected track and its visible markers",
          "[viewer][event_pick]") {
    using namespace nodehammer;
    EventBuilder event{"test"};
    const auto tracks = event.tracks("tracks");
    const auto track = tracks.add();
    track.setTrajectory(std::array<Vec3, 3>{{{-20., 0., 0.}, {0., 0., 0.}, {30., 0., 0.}}});
    track.addState({.parameters = TrackParameters{.position = {0., 50., 0.}}});
    tracks.add().setTrajectory(std::array<Vec3, 2>{{{0., 100., 0.}, {30., 100., 0.}}});
    auto data = prepareEvent(event.finish());
    CHECK_FALSE(eventSelectionBounds(data));
    data.selection = EventSelection{0, 0};
    data.style.track_scale = 2.f;
    data.style.states = EventVisibility::Hidden;
    auto box = eventSelectionBounds(data);
    REQUIRE(box);
    CHECK(box->min == glm::vec3{-20.f, -1.f, -1.f});
    CHECK(box->max == glm::vec3{30.f, 1.f, 1.f});
    data.style.states = EventVisibility::Selected;
    box = eventSelectionBounds(data);
    REQUIRE(box);
    CHECK(box->max.y == 53.5f);
    data.layers.front().visible = false;
    CHECK_FALSE(eventSelectionBounds(data));
    data.selection = EventSelection{9, 0};
    CHECK_FALSE(eventSelectionBounds(data));
}
