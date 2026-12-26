#include <viewer/detector_inspector.hpp>

#include <tessellation/occurrence_nodes.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <string_view>

using namespace nodehammer;
using namespace nodehammer::ir::semantic;
using namespace nodehammer::viewer;

namespace {

Scene twoSensors(ShapeVariant shape) {
    Scene scene;
    const LogVolId world{1}, sensor{2};
    const MaterialId silicon{1};
    const ShapeId box{1}, solid{2};
    scene.root = {"World", world};
    scene.root.localTransform[3].x = 1.;
    scene.materials.emplace(silicon, SourceMaterial{silicon, "Silicon", std::nullopt, 2.329});
    scene.shapes.emplace(box, Shape{box, BoxShape{100., 100., 100.}});
    scene.shapes.emplace(solid, Shape{solid, std::move(shape)});
    scene.logVols.emplace(sensor, LogicalVolume{sensor, "Pixel", solid, silicon});
    LogicalVolume top{world, "World", box, silicon};
    top.daughters = {{"sensor", sensor}, {"sensor", sensor}};
    top.daughters.at(0).localTransform[3].y = 2.;
    top.daughters.at(1).localTransform[3].y = -2.;
    scene.logVols.emplace(world, std::move(top));
    return scene;
}

bool has(const DetectorDetails &details, std::string_view label, std::string_view value) {
    return std::ranges::any_of(details.fields, [&](const auto &field) {
        return field.first == label && field.second == value;
    });
}

} // namespace

TEST_CASE("Detector inspector keeps original names, placement tags and unknown units") {
    auto source = twoSensors(BoxShape{1., 2., 0.1});
    source.metadata.tagSets.push_back({{"sensitive", "true"}, {"subdetector", "Barrel"}});
    source.metadata.occurrenceTags[{0}] = 0;
    source.metadata.originalPaths[{0}] = "/Tracker/Module/Sensor";
    const tessellation::OccurrenceNodes nodes{source};
    const auto details = inspectDetector(source, nodes.at({2}), 1);
    CHECK(details.path == "/Tracker/Module/Sensor");
    CHECK(has(details, "Logical volume", "Pixel"));
    CHECK(has(details, "Material", "Silicon"));
    CHECK(has(details, "Density", "2.329 g/cm^3"));
    CHECK(has(details, "Shape", "Box"));
    CHECK(has(details, "Size (XYZ)", "2 x 4 x 0.2 world units"));
    CHECK(has(details, "Position", "(1, 2, 0) world units"));
    CHECK(has(details, "Sensitive", "true"));
    CHECK(has(details, "Subdetector", "Barrel"));
    CHECK_FALSE(has(inspectDetector(source, nodes.at({3}), 2), "Sensitive", "true"));
}

TEST_CASE("Detector inspector shows all readout aliases for only the selected placement") {
    auto source = twoSensors(TrdShape{0.85, 1.45, 0.01, 0.01, 3.6});
    auto &catalog = source.detector.emplace();
    catalog.worldUnitsPerMillimeter = 0.1;
    catalog.readouts["ACTS"] = {{1152921779484754177ULL, 2}};
    catalog.readouts["Pixel"] = {{0, 2}, {7, 1}, {18446744073709551615ULL, 2}};
    const tessellation::OccurrenceNodes nodes{source};
    const auto details = inspectDetector(source, nodes.at({3}), 2);
    CHECK(has(details, "Source ordinal", "2"));
    CHECK(has(details, "Position", "(10, -20, 0) mm"));
    CHECK(has(details, "Shape", "Trapezoid"));
    CHECK(has(details, "X (-Z / +Z)", "17 / 29 mm"));
    CHECK(has(details, "Y", "0.2 mm"));
    CHECK(has(details, "Z", "72 mm"));
    CHECK(has(details, "Element", "ACTS[1152921779484754177]"));
    // No implicit layout, even for an old file with this readout name.
    CHECK_FALSE(std::ranges::any_of(details.fields,
                                    [](const auto &field) { return field.first == "ACTS"; }));
    CHECK(has(details, "Element", "Pixel[0]"));
    CHECK(has(details, "Element", "Pixel[18446744073709551615]"));
    CHECK_FALSE(has(details, "Element", "Pixel[7]"));
    CHECK(has(inspectDetector(source, nodes.at({2}), 1), "Element", "Pixel[7]"));
}

TEST_CASE("Detector inspector decodes only the selected readout's declared ID fields") {
    auto source = twoSensors(BoxShape{1., 2., 0.1});
    auto &catalog = source.detector.emplace();
    constexpr std::uint64_t id = 2089670364539128576ULL;
    catalog.readouts["tracker.A"] = {{id, 1}};
    catalog.idSpecs["tracker.A"] = "extra:8,sensitive:20,approach:8,layer:12,boundary:8,volume:8";
    catalog.readouts["local"] = {{id, 1}, {id + 1, 1}};
    catalog.idSpecs["local"] = "pad number:8, plane-ID:12";
    catalog.readouts["raw"] = {{id, 1}};
    const tessellation::OccurrenceNodes nodes{source};
    const auto details = inspectDetector(source, nodes.at({2}), 1);
    CHECK(has(details, "Element", "tracker.A[2089670364539128576]"));
    CHECK(has(details, "tracker.A",
              "volume 29, boundary 0, layer 2, approach 0, sensitive 1035, extra 0"));
    CHECK(has(details, "local", "plane-ID 1035, pad number 0"));
    CHECK(has(details, "local", "plane-ID 1035, pad number 1"));
    CHECK(has(details, "Element", "raw[2089670364539128576]"));
}

TEST_CASE("Detector inspector bounds an extrusion across all scaled and shifted sections") {
    ExtrudedShape solid;
    solid.polygon = {{-1., 0.}, {1., 0.}, {1., 2.}, {-1., 2.}};
    solid.sections = {{-1., {}, 1.}, {0., {2., -2.}, 2.}, {2., {}, 1.}};
    const auto source = twoSensors(std::move(solid));
    const tessellation::OccurrenceNodes nodes{source};
    const auto details = inspectDetector(source, nodes.at({2}), 1);
    CHECK(has(details, "Shape", "Extruded polygon"));
    CHECK(has(details, "Size (XYZ)", "5 x 4 x 3 world units"));
}
