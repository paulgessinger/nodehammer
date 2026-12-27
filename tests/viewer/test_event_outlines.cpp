#include <viewer/event_outlines.hpp>
#include <viewer/event_source.hpp>

#include <ir/semantic/flatbuffer.hpp>
#include <nodehammer/event_record.hpp>
#include <nodehammer/nhb.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <filesystem>

using namespace nodehammer;
using namespace nodehammer::ir::semantic;
using namespace nodehammer::viewer;

namespace {
std::shared_ptr<Scene> sensor() {
    auto scene = std::make_shared<Scene>();
    const ShapeId shape{1};
    const MaterialId material{1};
    const LogVolId volume{1};
    scene->root = {"sensor", volume, glm::dmat4{1}};
    scene->shapes.emplace(shape, Shape{shape, BoxShape{1., 2., 0.01}});
    scene->materials.emplace(material, SourceMaterial{material, "Silicon", std::nullopt, 2.33});
    scene->logVols.emplace(volume, LogicalVolume{volume, "sensor", shape, material});
    return scene;
}
} // namespace

TEST_CASE("Event outlines share ODD sensor meshes across hits, placements and events") {
    const auto path = std::filesystem::path{NODEHAMMER_FIXTURES_DIR}.parent_path() / "odd.nhb.zst";
    EventView view;
    view.source = demoEvents();
    const auto binding = view.source.detector;
    REQUIRE(binding);
    CHECK(binding->matches(0x1dc9407b4584e87aULL, 0.1f));
    CHECK_FALSE(binding->matches(0x1dc9407b4584e87aULL, 1.f));
    CHECK_FALSE(binding->matches(0x1dc9407b4584e87bULL, 0.1f));
    EventOutlines outlines{
        ElementCatalog{std::make_shared<Scene>(readFlatbuffer(path)), binding->bindings}};
    view.current = view.prepare(2, {.world_scale = binding->world_scale});
    auto &data = view.current;
    REQUIRE(data.has_elements);
    REQUIRE(data.layers.size() == 3);
    CHECK(data.layers.at(0).rows == 3);
    CHECK(data.layers.at(0).drawable_rows == 2);
    CHECK(data.layers.at(1).drawable_rows == 2);
    CHECK(eventRowLabel(data, {2, 0}) == "[0]  1 state");
    outlines.prepare(data);
    REQUIRE(outlines.unresolved() == 0);
    REQUIRE(outlines.size() == 5);
    REQUIRE(outlines.meshes().size() == 2);
    const auto links = outlines.contributors(5255);
    CHECK(std::ranges::find(links, EventSelection{0, 0}) != links.end());
    CHECK(std::ranges::find(links, EventSelection{0, 1}) != links.end());
    CHECK(outlines.contributors(0).empty());
    const auto visible = outlines.visible(data);
    REQUIRE(visible.size() == 5);
    CHECK(visible.at(0).mesh == visible.at(1).mesh);
    CHECK(visible.at(0).mesh != visible.at(2).mesh);
    CHECK(visible.at(0).world[3].z == Catch::Approx(-47.125));
    CHECK(visible.at(1).world[3].z == Catch::Approx(-39.875));
    // The ID-only barrel row contributes an entire module to framing.
    CHECK(outlines.max().z == Catch::Approx(-36.275));
    CHECK(outlines.min().z < -61.f);
    for (std::size_t row : {0u, 1u, 2u}) {
        view.select(EventSelection{0, row});
        const auto picked = outlines.visible(data);
        CHECK(std::ranges::count(picked, true, &OutlineInstance::selected) == 1);
        CHECK(picked.at(row == 2 ? 1 : 0).selected);
    }
    view.select(EventSelection{2, 0});
    const auto linked = outlines.visible(data);
    CHECK(std::ranges::count(linked, true, &OutlineInstance::selected) == 2);
    CHECK(linked.at(0).selected); // Track state -> hit.
    CHECK(linked.at(2).selected); // Direct track -> hit.
    data.layers.at(0).visible = false;
    const auto filtered = outlines.visible(data);
    CHECK(filtered.size() == 3);
    CHECK(std::ranges::count(filtered, true, &OutlineInstance::selected) == 1);
    const auto *edges = outlines.meshes().front().edges.data();
    view.current = view.prepare(1, {});
    outlines.prepare(data);
    CHECK(outlines.visible(data).empty());
    view.current = view.prepare(2, {.world_scale = binding->world_scale});
    outlines.prepare(data);
    CHECK(outlines.visible(data).size() == 3);
    CHECK(outlines.meshes().front().edges.data() == edges);
}

TEST_CASE("Event outlines keep aliases together and report distinct unresolved keys") {
    EventBuilder event{"aliases"};
    event.hits("H").add({.element = DetectorElementKey{"A", 0}});
    event.hits("I").add({.element = DetectorElementKey{"B", 0}});
    const auto other = event.hits("Other");
    other.add({.position = Vec3{1., 2., 3.}, .element = DetectorElementKey{"Missing", 5}});
    other.add({.element = DetectorElementKey{"Missing", 5}});
    auto data = prepareEvent(event.finish());
    EventOutlines outlines{ElementCatalog{sensor(), {{{"A", 0}, 0}, {{"B", 0}, 0}}}};
    outlines.prepare(data);
    CHECK(outlines.unresolved() == 1);
    CHECK(data.instance_count == 1);
    CHECK(outlines.visible(data).size() == 1);
    data.layers.at(0).visible = false;
    CHECK(outlines.visible(data).size() == 1);
    data.layers.at(1).visible = false;
    CHECK(outlines.visible(data).empty());
    CHECK(outlines.contributors(0).size() == 2);
    outlines.prepare({});
    CHECK(outlines.size() == 0);
    CHECK(outlines.unresolved() == 0);
    CHECK(outlines.contributors(0).empty());
}

TEST_CASE("Framing filters sensor contributors and falls back when all layers are hidden") {
    EventBuilder event{"frame"};
    event.hits("sensor").add({.element = DetectorElementKey{"A", 0}});
    event.hits("points").add({.position = Vec3{100., 0., 0.}});
    auto data = prepareEvent(event.finish(), {.hit_diameter = 2.f});
    EventOutlines outlines{ElementCatalog{sensor(), {{{"A", 0}, 0}}}};
    outlines.prepare(data);
    REQUIRE(outlines.size() == 1);
    const auto all = eventFrameBounds(data, &outlines);
    REQUIRE(all);
    CHECK(all->min.x == outlines.min().x);
    CHECK(all->max.x == 101.f);

    data.layers.at(0).visible = false;
    CHECK(outlines.visible(data).empty());
    const auto points = eventFrameBounds(data, &outlines);
    REQUIRE(points);
    CHECK(points->min.x == 99.f);
    CHECK(points->max.x == 101.f);

    data.layers.at(1).visible = false;
    const auto hidden = eventFrameBounds(data, &outlines);
    REQUIRE(hidden);
    CHECK(hidden->min == all->min);
    CHECK(hidden->max == all->max);
    data.layers.at(0).visible = true;
    const auto sensors = eventFrameBounds(data, &outlines);
    REQUIRE(sensors);
    CHECK(sensors->min == outlines.min());
    CHECK(sensors->max == outlines.max());
}

TEST_CASE("Event outlines honor signed cuts on ID-only cells linked to a cluster") {
    EventBuilder event{"ECAL"};
    const auto cell =
        event.caloCells("Cells").add({.energy = -2., .element = DetectorElementKey{"E", 1}});
    event.caloClusters("Clusters").add({.energy = 5.}).addCell(cell);
    auto data = prepareEvent(event.finish());
    CHECK(data.instance_count == 0);
    EventOutlines outlines{ElementCatalog{sensor(), {{{"E", 1}, 0}}}};
    outlines.prepare(data);
    CHECK(outlines.placement(data, {0, 0}) == 0u);
    CHECK_FALSE(outlines.placement(data, {1, 0}));
    CHECK_FALSE(outlines.stateAt(data, {0, 0}, 0));
    data.layers.at(0).energy_cut = 2.f;
    data.selection = EventSelection{1, 0};
    const auto instances = outlines.visible(data);
    REQUIRE(instances.size() == 1);
    CHECK(instances.front().selected);
    CHECK(outlines.visibleBounds(data));
    data.layers.at(0).energy_cut = 2.1f;
    CHECK_FALSE(outlines.visibleBounds(data));
    CHECK_FALSE(eventRowVisible(data, {0, 0}));
    CHECK(outlines.visible(data).empty());
}

TEST_CASE("Event outlines navigate to the first matching track state in the prepared event") {
    EventBuilder event{"states"};
    event.hits("Pixels").add({.element = DetectorElementKey{"P", 7}});
    const auto tracks = event.tracks("Tracks");
    const auto track = tracks.add();
    track.addState({.flags = {.hole = true}, .element = DetectorElementKey{"P", 6}});
    track.addState({.flags = {.hole = true}, .element = DetectorElementKey{"P", 7}});
    track.addState({.flags = {.hole = true}, .element = DetectorElementKey{"Alias", 7}});
    tracks.add();
    const auto data = prepareEvent(event.finish());
    EventOutlines outlines{ElementCatalog{sensor(), {{{"P", 7}, 0}, {{"Alias", 7}, 0}}}};
    outlines.prepare(data);
    const EventSelection hit{0, 0}, fitted{1, 0};
    CHECK(outlines.placement(data, hit) == 0u);
    CHECK_FALSE(outlines.stateAt(data, hit, 0));
    CHECK_FALSE(outlines.placement(data, fitted));
    CHECK(outlines.placement(data, fitted, 1) == 0u);
    CHECK(outlines.placement(data, fitted, 2) == 0u);
    CHECK_FALSE(outlines.placement(data, fitted, 3));
    CHECK(outlines.stateAt(data, fitted, 0) == 1u);
    CHECK_FALSE(outlines.stateAt(data, fitted, 1));
    CHECK(outlines.contributors(0).size() == 2);
    for (const EventSelection row :
         {EventSelection{1, 1}, EventSelection{1, 2}, EventSelection{2, 0}}) {
        CHECK_FALSE(outlines.placement(data, row));
        CHECK_FALSE(outlines.stateAt(data, row, 0));
    }

    EventBuilder next{"new"};
    next.hits("Pixels").add({.element = DetectorElementKey{"P", 7}});
    outlines.prepare(prepareEvent(next.finish()));
    CHECK_FALSE(outlines.placement(data, hit));
    CHECK_FALSE(outlines.stateAt(data, fitted, 0));
}

TEST_CASE("Event outlines accept a hole without inventing a measurement") {
    EventBuilder event{"hole"};
    const auto track = event.tracks("Tracks").add();
    track.addState({.flags = {.hole = true}, .element = DetectorElementKey{"P", 27}});
    auto data = prepareEvent(event.finish());
    CHECK(data.instance_count == 0);
    REQUIRE(data.has_elements);
    EventOutlines outlines{ElementCatalog{sensor(), {{{"P", 27}, 0}}}};
    outlines.prepare(data);
    data.selection = EventSelection{0, 0};
    const auto instances = outlines.visible(data);
    REQUIRE(instances.size() == 1);
    CHECK(instances.front().selected);
}

TEST_CASE("External NHE outlines bind to the exact annotated ODD source and scale") {
    const auto path = std::filesystem::path{NODEHAMMER_FIXTURES_DIR}.parent_path() / "odd.nhb.zst";
    const auto original = readNhb(path).scene;
    constexpr std::uint64_t id = 9007199254740993ULL;
    DetectorCatalog bindings{.worldUnitsPerMillimeter = 0.1,
                             .alignment = "alignment-A",
                             .elements = {{"pixel", id, 5255}}};
    const auto detector = toNhbZstd(withDetectorCatalog(original, bindings));
    const auto scene = std::make_shared<Scene>(sceneFromBytes(detector));
    EventBuilder event{"external"};
    event.setDetectorRevision(detectorRevision(detector));
    const auto hit = event.hits("Pixels").add({.position = Vec3{32.51222, -2.69750, -482.25},
                                               .element = DetectorElementKey{"pixel", id}});
    event.tracks("Fitted").add().addHit(hit);
    auto data =
        prepareEvent(decodeEventRecord(encodeEventRecord(event.finish())), {.world_scale = 0.1f});
    REQUIRE(data.has_elements);
    REQUIRE(data.instance_count == 1);
    std::string note;
    CHECK(eventDetectorScale(data.source, *scene) == 0.1f);
    CHECK_FALSE(eventDetectorScale(EventBuilder{"missing"}.finish(), *scene));
    CHECK_FALSE(matchEventDetector(data.source, *scene, nullptr, 0, 1.f, note));
    CHECK_FALSE(note.empty());
    CHECK_FALSE(
        matchEventDetector(EventBuilder{"missing"}.finish(), *scene, nullptr, 0, 0.1f, note));
    CHECK_FALSE(matchEventDetector(data.source, *sensor(), nullptr, 0, 0.1f, note));
    bindings.alignment = "alignment-B";
    const auto realigned = sceneFromBytes(toNhb(withDetectorCatalog(original, bindings)));
    CHECK_FALSE(eventDetectorScale(data.source, realigned));
    CHECK_FALSE(matchEventDetector(data.source, realigned, nullptr, 0, 0.1f, note));
    CHECK_FALSE(note.empty());
    bindings.alignment = "alignment-A";
    bindings.elements.front().ordinal = 5259;
    const auto remapped = sceneFromBytes(toNhb(withDetectorCatalog(original, bindings)));
    CHECK_FALSE(matchEventDetector(data.source, remapped, nullptr, 0, 0.1f, note));
    auto moved = *scene;
    moved.root.localTransform[3][0] += 1.;
    const auto restored = sceneFromBytes(sceneToBytes(moved));
    CHECK_FALSE(matchEventDetector(data.source, restored, nullptr, 0, 0.1f, note));
    REQUIRE(matchEventDetector(data.source, *scene, nullptr, 0, 0.1f, note));
    CHECK(note.empty());
    EventOutlines outlines{eventCatalog(scene, nullptr)};
    outlines.prepare(data);
    REQUIRE(outlines.size() == 1);
    CHECK(outlines.unresolved() == 0);
    data.selection = EventSelection{1, 0};
    const auto instances = outlines.visible(data);
    REQUIRE(instances.size() == 1);
    CHECK(instances.front().selected);
}
