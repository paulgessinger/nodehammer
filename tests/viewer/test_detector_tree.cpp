#include <viewer/detector_tree.hpp>

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <glm/gtc/matrix_transform.hpp>

using namespace nodehammer;
using namespace nodehammer::viewer;
namespace {
namespace sem = ir::semantic;
namespace render = ir::render;

struct Detector {
    std::shared_ptr<sem::Scene> source = std::make_shared<sem::Scene>();
    std::shared_ptr<render::Scene> scene = std::make_shared<render::Scene>();

    Detector() {
        const sem::LogVolId world{1}, calo{2}, stave{3}, sensor{4};
        const sem::ShapeId shape{1};
        const sem::MaterialId material{1};
        source->shapes.emplace(shape, sem::Shape{shape, sem::BoxShape{1, 2, 0.1}});
        source->materials.emplace(material, sem::SourceMaterial{material, "Silicon", {}, 2.33});
        for (auto volume : {world, calo, stave, sensor}) {
            source->logVols.emplace(volume, sem::LogicalVolume{volume, "LV", shape, material});
        }
        source->root = {"World", world};
        source->logVols.at(world).daughters = {
            {"Filtered", sensor}, {"ECal", calo}, {"HCal", calo}, {"Tracker", sensor}};
        source->logVols.at(calo).daughters = {{"stave", stave}, {"stave", stave}};
        source->logVols.at(stave).daughters = {{"chip", sensor}, {"omitted", sensor}};
        source->metadata.tagSets.push_back({{"sensitive", "true"}});
        source->metadata.occurrenceTags[{1, 0, 0}] = 0;
        source->metadata.displayNames[{1, 1}] = "renamed";
        source->detector.emplace();
        source->detector->readouts["experiment"].push_back({42, 14});
        REQUIRE(source->validate() == 17);
        const auto mesh = scene->nextMeshId();
        auto &asset = scene->meshAssets[mesh];
        asset.vertices = {{{-1, -2, -3}, {}}, {{1, 2, 3}, {}}};
        // ECal and HCal themselves were hoisted out of the render hierarchy.
        for (const std::uint64_t ordinal : {3u, 6u, 10u, 13u, 16u}) {
            auto id = scene->nextNodeId();
            auto &n = scene->nodes[id];
            n.id = id;
            n.sourceOrdinal = ordinal;
            n.worldTransform[3].x = static_cast<float>(ordinal);
            n.meshBindings.push_back({mesh, {}});
            if (ordinal != 16) {
                n.mergedDescendants = true;
                n.mergedOrdinals = {ordinal + 1};
            }
        }
    }
};

} // namespace

TEST_CASE("Detector tree restores filtered ancestors and hides by placement", "[detector_tree]") {
    Detector f;
    DetectorTree tree(f.scene, f.source);
    REQUIRE(tree.rows().size() == 12);
    CHECK(tree.find(1) == DetectorTree::none);
    CHECK(tree.find(5) == DetectorTree::none);
    const auto ecal = tree.find(2);
    const auto hcal = tree.find(9);
    REQUIRE(tree.rows().at(ecal).name == "ECal");
    REQUIRE(tree.rows().at(hcal).name == "HCal");
    CHECK(tree.rows().at(tree.find(6)).name == "renamed");
    CHECK(tree.rows().front().total == 5);
    REQUIRE(tree.lines("").size() == 4);
    tree.expand(ecal);
    tree.expand(hcal);
    const auto &lines = tree.lines("");
    REQUIRE(lines.size() == 8);
    CHECK(lines.at(5).depth == 2);
    CHECK(lines.back().depth == 1);
    CHECK(tree.lines("CaL").size() == 2);
    tree.toggle(ecal);
    CHECK(tree.rows().at(ecal).visible == 0);
    CHECK(tree.rows().at(hcal).visible == 2);
    CHECK(tree.rows().front().visible == 3);
    for (const auto &[id, n] : f.scene->nodes) {
        CHECK(tree.hidden(n) == (*n.sourceOrdinal < 9));
    }
    // A cut bake has different render IDs. Matching uses the source only.
    render::Node cut;
    cut.id = render::NodeId{130};
    cut.sourceOrdinal = 3;
    CHECK(tree.hidden(cut));
    tree.toggle(tree.find(3));
    CHECK_FALSE(tree.hidden(cut));
    CHECK(tree.rows().at(ecal).visible == 1);
    tree.isolate(hcal);
    CHECK(tree.rows().front().visible == 2);
    CHECK(tree.hidden(cut));
    tree.showAll();
    CHECK(tree.rows().front().visible == 5);
    tree.select(ecal);
    CHECK(tree.highlighted(cut));
    REQUIRE(tree.bounds());
    CHECK(tree.bounds()->min.x == 2.f);
    CHECK(tree.bounds()->max.x == 7.f);
}

TEST_CASE("Detector tree reveals a merged sensitive placement without hiding its owner",
          "[detector_tree]") {
    Detector f;
    DetectorTree tree(f.scene, f.source);
    const auto chip = tree.find(4);
    const auto owner = tree.find(3);
    CHECK(tree.sensitive(4));
    CHECK_FALSE(tree.sensitive(7));
    CHECK(tree.sensitive(14));
    CHECK(tree.rows().at(chip).owner == owner);
    CHECK(tree.rows().at(chip).total == 0);
    tree.select(chip, true);
    CHECK(tree.details().path == "/World/ECal/stave/chip");
    REQUIRE(tree.hasOutline());
    REQUIRE(tree.bounds());
    CHECK(tree.bounds()->max.y == 2.f);
    CHECK(tree.rows().at(owner).expanded);
    CHECK(tree.rows().at(tree.find(2)).expanded);
    CHECK_FALSE(tree.highlighted(f.scene->nodes.at(render::NodeId{1})));
    tree.toggle(chip);
    tree.isolate(chip);
    CHECK(tree.rows().front().visible == 5);
    tree.toggle(owner);
    CHECK(tree.rows().at(chip).hidden);
    tree.select(DetectorTree::none);
    CHECK_FALSE(tree.hasOutline());
    CHECK_FALSE(tree.bounds());
}

TEST_CASE("Render-only geometry keeps separate instances with repeated names", "[detector_tree]") {
    Detector f;
    auto &scene = *f.scene;
    scene.rootId = scene.nextNodeId();
    auto &root = scene.nodes[scene.rootId];
    root.name = "World";
    for (auto &[id, node] : scene.nodes) {
        if (id != scene.rootId) {
            node.name = "Sensor";
            root.children.push_back(id);
        }
    }
    DetectorTree tree(f.scene, nullptr);
    CHECK_FALSE(tree.hasSensitive());
    REQUIRE(tree.rows().size() == 6);
    REQUIRE(tree.lines("sensor").size() == 5);
    tree.toggle(1);
    CHECK(tree.hidden(scene.nodes.at(root.children.front())));
    CHECK_FALSE(tree.hidden(scene.nodes.at(root.children.back())));
    tree.select(2);
    CHECK(tree.details().path == "/World/Sensor");
}

TEST_CASE("A detector rebuild retains view state by source ordinal across merge changes",
          "[detector_tree]") {
    Detector f;
    DetectorTree before(f.scene, f.source);
    REQUIRE(before.hasSensitive());
    before.toggle(before.find(2));
    before.select(before.find(14), true);

    // Rebuild with the first stave filtered out, and split the second.
    auto next = std::make_shared<render::Scene>(*f.scene);
    next->nodes.erase(std::ranges::find_if(
        next->nodes, [](const auto &item) { return item.second.sourceOrdinal == 3u; }));
    for (auto &[id, n] : next->nodes) {
        if (n.sourceOrdinal == 6u) {
            n.sourceOrdinal = 7;
            n.mergedDescendants = false;
            n.mergedOrdinals.clear();
        }
    }
    DetectorTree after(next, f.source);
    after.restore(before);
    CHECK(after.find(3) == DetectorTree::none);
    CHECK(after.rows().at(after.find(7)).hidden);
    CHECK(after.rows().at(after.find(2)).visible == 0);
    CHECK(after.rows().at(after.find(9)).expanded);
    CHECK(after.selection() == after.find(14));
    CHECK(after.hasOutline());
    CHECK(after.rows().front().visible == 3);
    before.select(before.find(3));
    after.restore(before);
    CHECK(after.selection() == DetectorTree::none);
    CHECK_FALSE(after.hasOutline());
}

TEST_CASE("Intermediate rows in a merged branch frame the merged parent", "[detector_tree]") {
    Detector f;
    for (auto &[id, n] : f.scene->nodes) {
        if (n.sourceOrdinal == 3u) {
            n.sourceOrdinal = 2;
        }
    }
    f.scene->nodes.erase(std::ranges::find_if(
        f.scene->nodes, [](const auto &item) { return item.second.sourceOrdinal == 6u; }));
    DetectorTree tree(f.scene, f.source);
    tree.select(tree.find(3));
    CHECK_FALSE(tree.hasOutline());
    REQUIRE(tree.bounds());
    CHECK(tree.bounds()->min.x == 2.f);
    CHECK(tree.bounds()->max.x == 4.f);
}
