#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <ir/semantic/element_catalog.hpp>
#include <ir/semantic/flatbuffer.hpp>
#include <ir/semantic/occurrence_tree.hpp>
#include <nodehammer/nhb.hpp>
#include <shared_generated.h>

#include <glm/gtc/matrix_transform.hpp>

#include <filesystem>
#include <limits>

using namespace nodehammer::ir::semantic;

namespace {
// Each pair of siblings shares a name and prototype. Only the second
// daughter translates, so their source ordinals select distinct transforms.
std::shared_ptr<Scene> repeated(std::uint64_t levels) {
    auto scene = std::make_shared<Scene>();
    const ShapeId shape{1};
    const MaterialId material{1};
    scene->shapes.emplace(shape, Shape{shape, BoxShape{1, 2, 3}});
    scene->materials.emplace(material, SourceMaterial{material, "Silicon", std::nullopt, 2.33});
    scene->root = {"root", LogVolId{1}, glm::translate(glm::dmat4{1}, glm::dvec3{0, 5, 0})};
    for (std::uint64_t i = 1; i <= levels; ++i) {
        LogicalVolume volume{LogVolId{i}, "volume", shape, material};
        if (i != levels) {
            volume.daughters = {
                {"placement", LogVolId{i + 1}, glm::dmat4{1}},
                {"placement", LogVolId{i + 1}, glm::translate(glm::dmat4{1}, glm::dvec3{1, 0, 0})}};
        }
        scene->logVols.emplace(volume.id, std::move(volume));
    }
    return scene;
}
} // namespace

TEST_CASE("ElementCatalog resolves source ordinals with repeated placements and aliased keys",
          "[ir][elements]") {
    constexpr auto last = std::numeric_limits<std::uint64_t>::max();
    auto scene = repeated(3);
    ElementCatalog catalog{
        scene,
        {{{"pixel", last}, 6}, {{"pixel", 0}, 0}, {{"strip", 0}, 2}, {{"pixel", last - 1}, 2}}};
    scene.reset();
    const auto root = catalog.resolve({"pixel", 0});
    const auto left = catalog.resolve({"strip", 0});
    const auto right = catalog.resolve({"pixel", last});
    const auto alias = catalog.resolve({"pixel", last - 1});
    REQUIRE(root);
    REQUIRE(left);
    REQUIRE(right);
    REQUIRE(alias);
    CHECK(root->world == catalog.scene().root.localTransform);
    CHECK(left->ordinal == 2);
    CHECK(alias->ordinal == left->ordinal);
    CHECK(right->ordinal == 6);
    CHECK(left->shape == right->shape);
    CHECK(left->world[3][0] == 0.);
    CHECK(right->world[3][0] == 2.);
    CHECK(right->world[3][1] == 5.);
    CHECK_FALSE(catalog.resolve({"calo", 0}));
    CHECK_FALSE(catalog.resolve({"pixel", 1}));
    CHECK_FALSE(catalog.resolve({"strip", last}));
}

TEST_CASE("ElementCatalog reaches the last of a trillion placements without expansion",
          "[ir][elements]") {
    const auto last = (std::uint64_t{1} << 40) - 2;
    ElementCatalog catalog{repeated(40), {{{"strip", 0}, last}}};
    const auto placement = catalog.resolve({"strip", 0});
    REQUIRE(placement);
    CHECK(placement->ordinal == last);
    CHECK(placement->world[3][0] == 39.);
}

TEST_CASE("ElementCatalog rejects ambiguous or invalid bindings", "[ir][elements]") {
    const auto scene = repeated(2);
    const ElementCatalog empty{scene, {}};
    CHECK_FALSE(empty.resolve({"pixel", 0}));
    CHECK_THROWS_AS(ElementCatalog(nullptr, {}), std::invalid_argument);
    CHECK_THROWS_AS(ElementCatalog(scene, {{{"", 1}, 0}}), std::invalid_argument);
    CHECK_THROWS_AS(ElementCatalog(scene, {{{"pixel", 1}, 3}}), std::invalid_argument);
    CHECK_THROWS_AS(ElementCatalog(scene, {{{"pixel", 1}, 1}, {{"pixel", 1}, 2}}),
                    std::invalid_argument);
}

TEST_CASE("ElementCatalog resolves barrel and endcap sensors in the uncut ODD source",
          "[ir][elements]") {
    const auto path = std::filesystem::path{NODEHAMMER_FIXTURES_DIR}.parent_path() / "odd.nhb.zst";
    const auto scene = std::make_shared<Scene>(readFlatbuffer(path));
    const auto tree = scene->makeTree();
    const ElementCatalog catalog{scene, {{{"demo.pixel", 42}, 5255}, {{"demo.endcap", 7}, 8}}};
    const auto barrel = catalog.resolve({"demo.pixel", 42});
    const auto endcap = catalog.resolve({"demo.endcap", 7});
    REQUIRE(barrel);
    REQUIRE(endcap);
    CHECK(barrel->world == tree->materialize({0, 0, 1, 0, 0, 0, 0})->worldTransform);
    CHECK(endcap->world == tree->materialize({0, 0, 0, 0, 0, 0, 0, 0})->worldTransform);
    const auto &box = std::get<BoxShape>(scene->shapes.at(barrel->shape).data);
    CHECK(box.dx == Catch::Approx(0.84));
    CHECK(box.dy == Catch::Approx(3.6));
    const auto &trd = std::get<TrdShape>(scene->shapes.at(endcap->shape).data);
    CHECK(trd.dx1 == Catch::Approx(0.85));
    CHECK(trd.dx2 == Catch::Approx(1.45));
}

TEST_CASE("NHB detector bindings preserve source ordinals, aliases and exact IDs",
          "[ir][elements][serialization]") {
    using namespace nodehammer;
    constexpr auto last = std::numeric_limits<std::uint64_t>::max();
    const auto bare = sceneToBytes(*repeated(64));
    const auto handle = fromNhb(bare).scene;
    CHECK(detectorCatalog(handle).elements.empty());
    CHECK_THROWS_AS(detectorRevision(bare), Error);
    auto tagged = withDetectorCatalog(handle, {.worldUnitsPerMillimeter = 0.1,
                                               .alignment = "alignment-42",
                                               .elements = {{"pixel", 0, last - 1},
                                                            {"pixel", last, 0},
                                                            {"strip", last, 1},
                                                            {"pixel", 17, last - 1}}});
    const auto raw = toNhb(tagged);
    CHECK(shared_fbs::GetSharedGeometry(raw.data())->required_features() == 4);
    CHECK(toNhb(handle) == bare);
    CHECK(toNhb(withDetectorCatalog(tagged, {})) == bare);
    const auto compressed = toNhbZstd(tagged);
    CHECK(detectorRevision(raw) == detectorRevision(compressed));
    CHECK(detectorRevision(raw) == detectorRevision(toNhbZstd(tagged, 8)));
    const auto imported = fromNhb(compressed).scene;
    REQUIRE(toNhb(imported) == raw);
    auto catalog = detectorCatalog(imported);
    CHECK(catalog.worldUnitsPerMillimeter == 0.1);
    CHECK(catalog.alignment == "alignment-42");
    REQUIRE(catalog.elements.size() == 4);
    CHECK(catalog.elements.front().readout == "pixel");
    CHECK(catalog.elements.front().id == 0);
    CHECK(catalog.elements.front().ordinal == last - 1);
    const ElementCatalog lookup{std::make_shared<Scene>(sceneFromBytes(compressed))};
    REQUIRE(lookup.resolve({"pixel", 0}));
    CHECK(lookup.resolve({"pixel", 0})->ordinal == last - 1);
    CHECK(lookup.resolve({"pixel", 17})->ordinal == last - 1);
    CHECK(lookup.resolve({"pixel", last})->ordinal == 0);
    CHECK(lookup.resolve({"strip", last})->ordinal == 1);
    CHECK_FALSE(lookup.resolve({"pixel", 1}));
    catalog.alignment = "alignment-43";
    CHECK(detectorRevision(toNhb(withDetectorCatalog(handle, catalog))) != detectorRevision(raw));
}

TEST_CASE("NHB detector annotations reject invalid scales and keys at the SDK boundary",
          "[ir][elements][serialization]") {
    using namespace nodehammer;
    const auto handle = fromNhb(sceneToBytes(*repeated(2))).scene;
    DetectorCatalog catalog{.elements = {{"p", 8, 0}}};
    SECTION("empty readout") { catalog.elements.front().readout.clear(); }
    SECTION("ordinal at occurrence count") { catalog.elements.front().ordinal = 3; }
    SECTION("ambiguous ID") { catalog.elements.push_back({"p", 8, 2}); }
    SECTION("zero scale") { catalog.worldUnitsPerMillimeter = 0.; }
    SECTION("nonfinite scale") {
        catalog.worldUnitsPerMillimeter = std::numeric_limits<double>::quiet_NaN();
    }
    CHECK_THROWS_AS(withDetectorCatalog(handle, catalog), Error);
}

TEST_CASE("NHS9 checks malformed ordinal gaps at the full uint64 boundary",
          "[ir][elements][serialization]") {
    constexpr auto last = std::numeric_limits<std::uint64_t>::max() - 1;
    auto scene = repeated(64);
    scene->detector.emplace().readouts["R"] = {{0, last}, {1, last}};
    auto bytes = sceneToBytes(*scene);
    const auto *root = nodehammer::shared_fbs::GetSharedGeometry(bytes.data());
    auto *gaps = const_cast<flatbuffers::Vector<std::uint8_t> *>(
        root->detector()->readouts()->Get(0)->ordinal_gaps());
    REQUIRE(gaps->size() == 11);
    SECTION("gap overflows uint64") { gaps->Mutate(9, 2); }
    SECTION("sum overflows uint64") { gaps->Mutate(10, 2); }
    SECTION("non-minimal gap") { gaps->Mutate(9, 0); }
    SECTION("truncated gap") { gaps->Mutate(10, 128); }
    SECTION("trailing bytes") { gaps->Mutate(0, 1); }
    CHECK_THROWS(sceneFromBytes(bytes));
}
