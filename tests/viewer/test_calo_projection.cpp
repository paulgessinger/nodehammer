#include <viewer/calo_projection.hpp>
#include <viewer/event_session.hpp>

#include <ir/expanded/adapt.hpp>
#include <ir/synthetic/semantic/importer.hpp>
#include <nodehammer/event_builder.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

using namespace nodehammer;
using namespace nodehammer::viewer;
using namespace nodehammer::ir::semantic;
using Catch::Approx;

namespace {
auto surfaces(std::vector<std::string> names = {"innerLV"}) {
    // A single marked box spanning z = 90..110 in detector units.
    const auto scene = fromExpanded(ir::SyntheticSceneBuilder::buildNestedBoxes());
    return CaloProjection::build(scene, names);
}

EventScene energy() {
    EventBuilder event{"partial"};
    auto cells = event.caloCells("C");
    cells.add({.energy = -17., .direction = {.phi = 0., .theta = 0.}});
    cells.add({.energy = 15., .direction = {.phi = 0., .eta = 0.}});
    event.caloClusters("K").add({.energy = 200., .direction = {.phi = 0., .eta = -5.}});
    return event.finish();
}

glm::vec3 base(const EventInstance &instance) {
    return glm::vec3(instance.transform[3] - 0.5f * instance.transform[2]);
}
} // namespace

TEST_CASE("Partial calorimeter markup retains every cell and cluster on missed rays") {
    const auto source = energy();
    const auto nominal = prepareEvent(source, {.world_scale = 0.1f});
    EventDisplayOptions options{.world_scale = 0.1f,
                                .projection = surfaces({"missing", "innerLV", "innerLV"})};
    bool hit = true;
    SECTION("partial coverage") {}
    SECTION("disabled in the UI") {
        options.calo.use_detector = false;
        hit = false;
    }
    SECTION("no matching name") {
        options.projection = surfaces({"inner"});
        hit = false;
    }
    SECTION("no markings") {
        options.projection = surfaces({});
        CHECK_FALSE(options.projection);
        hit = false;
    }
    const auto view = prepareEvent(source, options);
    REQUIRE(view.instance_count == 3);
    CHECK(view.surface_towers == (hit ? 1 : 0));
    CHECK(view.fallback_towers == (hit ? 2 : 3));
    const auto &cells = view.layers.at(0).batches.at(0).instances;
    CHECK(base(cells.at(0)).z == Approx(hit ? 90. : 360.));
    CHECK(cells.at(0).energy == -17.f);
    CHECK(base(cells.at(1)).x == Approx(180.));
    CHECK(cells.at(1).row == 1);
    CHECK(cells.at(1).transform == nominal.layers.at(0).batches.at(0).instances.at(1).transform);
    const auto &cluster = view.layers.at(1).batches.at(0).instances.at(0);
    CHECK(cluster.transform == nominal.layers.at(1).batches.at(0).instances.at(0).transform);
    CHECK(cluster.energy == 200.f);
}

TEST_CASE("Supplied calorimeter positions and display anchors win over marked surfaces") {
    EventBuilder event{"explicit"};
    auto c = event.caloCells("C");
    const EventDirection ray{.phi = 0., .theta = 0.};
    c.add({.energy = 1., .direction = ray, .display = {.z = 250.}});
    c.add({.energy = 2., .direction = ray, .display = {.radius = 350.}});
    c.add({.energy = 3., .direction = ray, .position = Vec3{1., 2., 450.}});
    const auto view = prepareEvent(event.finish(), {.projection = surfaces()});
    const auto &cells = view.layers.at(0).batches.at(0).instances;
    CHECK(view.surface_towers + view.fallback_towers == 0);
    CHECK(base(cells.at(0)).z == Approx(250.));
    CHECK(base(cells.at(1)).z == Approx(350.));
    CHECK(cells.at(2).transform[3].z == Approx(450.));
}

TEST_CASE("Projection takes the nearest profile or repeated transformed mesh on either side") {
    auto scene = fromExpanded(ir::SyntheticSceneBuilder::buildNestedBoxes());
    auto &world = scene.logVols.at(scene.root.logVolId);
    scene.shapes.at(world.shapeId).data = TubeShape{0., 50., 120.};
    auto other = world.daughters.front();
    other.localTransform[3].z = -70.;
    world.daughters.push_back(other);
    const std::vector<std::string> names{"worldLV", "innerLV"};
    const auto projection = CaloProjection::build(scene, names);
    CHECK(projection->distance({0., 0., 1.}) == 90.);
    CHECK(projection->distance({0., 0., -1.}) == 60.);
    CHECK(projection->distance({1., 0., 0.}) == 50.);
}

TEST_CASE("A placement limit preserves covered rays and falls back on the rest") {
    auto scene = fromExpanded(ir::SyntheticSceneBuilder::buildNestedBoxes());
    auto &placements = scene.logVols.at(scene.root.logVolId).daughters;
    const auto copy = placements.front();
    placements.resize(4100, copy);
    const std::vector<std::string> names{"innerLV"};
    const auto projection = CaloProjection::build(scene, names);
    REQUIRE(projection->truncated());
    const auto view = prepareEvent(energy(), {.projection = projection});
    CHECK(view.surface_towers == 1);
    CHECK(view.fallback_towers == 2);
    CHECK(view.instance_count == 3);
}

TEST_CASE("Calorimeter projection does not guess across a detector revision mismatch") {
    EventBuilder event{"mismatch"};
    event.setDetectorRevision("other");
    event.caloCells("C").add({.energy = 1., .direction = {.phi = 0., .theta = 0.}});
    const auto view = prepareEvent(event.finish(), {.projection = surfaces()});
    CHECK(view.projection_mismatch);
    CHECK(view.fallback_towers == 1);
    CHECK(view.instance_count == 1);
}

TEST_CASE("A detector swap reprojects a live step without losing selection or releasing it") {
    EventSession session;
    const auto step = std::make_shared<EventStep>("test", 0);
    REQUIRE(session.begin(step));
    const auto upload = [](const EventRenderData &) {};
    EventSource source;
    source.events.push_back(energy());
    const EventDisplayOptions with_detector{.projection = surfaces()};
    REQUIRE(session.show({step, source, prepareEvent(source.read(0)), {}}, with_detector, upload));
    auto &view = session.view;
    session.presented();
    CHECK(view.current.surface_towers == 1);
    view.select(EventSelection{0, 0});
    view.current.layers.at(0).energy_cut = 10.f;
    session.rebuild({}, upload);
    CHECK(view.current.fallback_towers == 3);
    session.rebuild(with_detector, upload);
    CHECK(view.current.surface_towers == 1);
    CHECK(view.current.selection == EventSelection{0, 0});
    CHECK(view.current.layers.at(0).energy_cut == 10.f);
    CHECK(step->status() == StepStatus::Presented);
}
