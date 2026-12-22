#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <ir/semantic/element_catalog.hpp>
#include <ir/semantic/flatbuffer.hpp>
#include <ir/semantic/occurrence_tree.hpp>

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
