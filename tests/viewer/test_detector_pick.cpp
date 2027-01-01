#include <viewer/detector_pick.hpp>

#include <ir/semantic/flatbuffer.hpp>
#include <scene_build.hpp>
#include <viewer/detector_tree.hpp>

#include <catch2/catch_test_macros.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <filesystem>
#include <limits>

using namespace nodehammer;
using namespace nodehammer::viewer;

namespace {

constexpr glm::vec2 viewport{400, 200};
constexpr glm::vec2 center = viewport * 0.5f;

struct DetectorFixture {
    DetectorPicker picker;
    ir::render::Scene scene;
    Camera camera;
    Config cfg;
    RenderQualitySettings quality;
    const ir::render::MeshAssetId triangle = addMesh();
    const ir::render::MaterialId material = scene.nextMaterialId();

    DetectorFixture() { scene.materials[material].id = material; }

    ir::render::MeshAssetId addMesh(float dx = 0.f) {
        const auto id = scene.nextMeshId();
        auto &mesh = scene.meshAssets[id];
        mesh.id = id;
        mesh.vertices = {{{dx - 1.f, -1, 0}, {}}, {{dx + 1.f, -1, 0}, {}}, {{dx, 1, 0}, {}}};
        mesh.indices = {0, 1, 2};
        return id;
    }

    ir::render::NodeId add(glm::vec3 at) {
        const auto id = scene.nextNodeId();
        auto &node = scene.nodes[id];
        node.id = id;
        node.worldTransform = glm::translate(glm::mat4{1.f}, at);
        node.meshBindings.push_back({triangle, material});
        return id;
    }

    auto pick(glm::vec2 at = center, bool cutReady = false,
              const DetectorPicker::Filter &accept = {}) {
        return picker.pick(scene, camera, cfg, at, viewport, cutReady, accept, quality);
    }
};
} // namespace

TEST_CASE("Detector picking selects the nearest triangle after bounds and visibility",
          "[viewer][detector_pick]") {
    DetectorFixture f;
    const auto back = f.add({0, 0, 0});
    const auto front = f.add({0, 0, 1});
    const auto miss = f.add({8, 8, 2});
    f.add({-0.8f, -0.8f, 4}); // bounds contain the ray but the triangle misses
    CHECK(f.pick() == front);
    const auto visible = [&](const auto &node) {
        CHECK(node.id != miss);
        return node.id != front;
    };
    CHECK(f.pick(center, false, visible) == back);
    f.camera.near_plane = 9.5f;
    CHECK(f.pick() == back);
    f.camera.far_plane = 9.75f;
    CHECK_FALSE(f.pick());
}

TEST_CASE("Detector picking uses camera depth, pixel orientation and both projections",
          "[viewer][detector_pick]") {
    DetectorFixture f;
    f.camera.fov_deg = 90.f;
    f.camera.near_plane = 4.5f;
    f.camera.far_plane = 5.5f;
    const auto perspective = f.add({5, 2.5f, 5});
    const auto orthographic = f.add({10, 5, 5});
    CHECK(f.pick({300, 50}) == perspective);
    CHECK_FALSE(f.pick({300, 150}));
    f.camera.projection = ProjectionMode::Orthographic;
    CHECK(f.pick({300, 50}) == orthographic);
    f.camera.near_plane = -5.f;
    const auto behind = f.add({10, 5, 13});
    CHECK(f.pick({300, 50}) == behind);
}

TEST_CASE("Detector picking respects mirrored surfaces, culling and material masks",
          "[viewer][detector_pick]") {
    DetectorFixture f;
    const auto id = f.add({0, 0, 2});
    auto &world = f.scene.nodes.at(id).worldTransform;
    world = glm::scale(world, glm::vec3{-3.f, 2.f, 0.5f});
    CHECK_FALSE(f.pick());
    auto &mat = f.scene.materials.at(f.material);
    mat.doubleSided = true;
    CHECK(f.pick() == id);
    f.cfg.cull = CullOverride::ForceCull;
    CHECK_FALSE(f.pick());
    f.cfg.cull = CullOverride::ForceNoCull;
    CHECK(f.pick() == id);
    mat.alphaMode = "MASK";
    mat.baseColorFactor.a = 0.1f;
    CHECK_FALSE(f.pick());
    mat.baseColorFactor.a = 0.9f;
    CHECK(f.pick() == id);
}

TEST_CASE("Detector picking follows instance cuts, fragment cuts and the current Boolean bake",
          "[viewer][detector_pick]") {
    DetectorFixture f;
    f.camera.target = {3, -0.2f, 0};
    const auto id = f.add(f.camera.target);
    f.cfg.angle_cut = true;
    f.cfg.angle_cut_start_deg = 350;
    f.cfg.angle_cut_end_deg = 10;
    f.cfg.event_full_azimuth = true;
    CHECK_FALSE(f.pick()); // the click lies inside the wedge
    f.cfg.shader_angle_cut = false;
    CHECK(f.pick() == id); // this instance straddles the boundary
    f.cfg.angle_cut_start_deg = 310;
    f.cfg.angle_cut_end_deg = 50;
    CHECK_FALSE(f.pick()); // now the entire instance is inside
    f.cfg.angle_cut = false;
    f.cfg.boolean_cut = true;
    f.cfg.angle_cut_start_deg = 350;
    f.cfg.angle_cut_end_deg = 10;
    CHECK_FALSE(f.pick());             // preview clips fragments until the bake is ready
    CHECK(f.pick(center, true) == id); // the new mesh contains the baked faces
    f.cfg.angle_cut_start_deg = 10;
    f.cfg.angle_cut_end_deg = 350;
    CHECK(f.pick() == id); // all four corners are cut, yet the middle remains visible
    f.cfg.angle_cut_end_deg = 359;
    CHECK_FALSE(f.pick());
}

TEST_CASE("Detector picks use the rendered hull or detail and omit faded wires",
          "[viewer][detector_pick]") {
    DetectorFixture f;
    const auto id = f.add({0, 0, 0});
    auto &node = f.scene.nodes.at(id);
    node.lodProxyBindings.push_back({f.addMesh(4.f), f.material});
    f.quality.lod_hull_enable = false;
    CHECK(f.pick() == id);
    f.quality.lod_hull_force = true;
    CHECK_FALSE(f.pick());
    f.quality.lod_hull_force = false;
    f.quality.lod_hull_enable = true;
    f.quality.lod_hull_screen_px = 500.f;
    CHECK_FALSE(f.pick());
    f.quality.lod_hull_screen_px = 2.f;
    f.quality.lod_hull_band_px = 1.f;
    CHECK(f.pick() == id);
    node.wireLod = ir::render::WireLod{.radius = 0.01, .halfLength = 1, .minPixels = 10};
    CHECK_FALSE(f.pick());
}

TEST_CASE("Detector picking discards invalid geometry and clears cached mesh bounds",
          "[viewer][detector_pick]") {
    DetectorFixture f;
    CHECK_FALSE(f.pick());
    const auto id = f.add({0, 0, 0});
    CHECK_FALSE(f.pick({viewport.x, 0}));
    CHECK_FALSE(f.pick({-1, 0}));
    CHECK_FALSE(f.pick({0, std::numeric_limits<float>::quiet_NaN()}));
    CHECK_FALSE(f.picker.pick(f.scene, f.camera, f.cfg, center, {400, 0}, false, {}));
    CHECK(f.pick() == id);
    auto &mesh = f.scene.meshAssets.at(f.triangle);
    mesh.indices = {0, 1, 7};
    CHECK_FALSE(f.pick());
    mesh.indices = {0, 1, 2};
    for (auto &vertex : mesh.vertices) {
        vertex.position.x += 8.f;
    }
    auto &world = f.scene.nodes.at(id).worldTransform;
    world[3].x = -8.f;
    f.picker.clear();
    CHECK(f.pick() == id);
    world[2].z = 0.f;
    CHECK_FALSE(f.pick());
}

TEST_CASE("Sensitive picking resolves original placements inside visible merged modules",
          "[viewer][detector_pick]") {
    DetectorFixture f;
    using namespace ir::semantic;
    Scene source;
    const ShapeId shape{1};
    const MaterialId material{1};
    const LogVolId module{1}, sensor{2};
    f.camera.target = {5, 0, 0};
    source.root = {"module", module, glm::translate(glm::dmat4{1}, glm::dvec3{5, 0, 0})};
    source.shapes.emplace(shape, Shape{shape, BoxShape{1, 1, 0.01}});
    source.materials.emplace(material, SourceMaterial{material, "Silicon", std::nullopt, 2.33});
    source.logVols.emplace(module, LogicalVolume{module, "module", shape, material});
    source.logVols.emplace(sensor, LogicalVolume{sensor, "sensor", shape, material});
    for (double z : {0., 2.}) {
        source.logVols.at(module).daughters.push_back(
            {"same", sensor, glm::translate(glm::dmat4{1}, glm::dvec3{0, 0, z})});
    }
    source.metadata.tagSets.push_back({{"sensitive", "true"}});
    source.metadata.volumeTags[sensor] = 0;
    const auto owner = f.add(f.camera.target);
    const auto passive = f.add({5, 0, 4});
    auto &node = f.scene.nodes.at(owner);
    node.mergedDescendants = true;
    node.mergedOrdinals = {1, 2};
    node.sourceOrdinal = 0;
    f.scene.nodes.at(passive).sourceOrdinal = 0;
    CHECK(f.pick() == passive);
    auto pick = [&](bool hideOwner = false, bool baked = false) {
        DetectorTree tree(std::make_shared<ir::render::Scene>(f.scene),
                          std::make_shared<Scene>(source));
        if (hideOwner) {
            tree.toggle(tree.find(node));
        }
        return f.picker.pickSensitive(f.scene, f.camera, f.cfg, center, viewport, baked, tree);
    };
    CHECK(pick() == 2u);
    CHECK_FALSE(pick(true));
    node.mergedOrdinals = {1};
    CHECK(pick() == 2u); // the nearer sensitive interior is excluded from rendering
    CHECK_FALSE(pick(true));
    node.mergedOrdinals.clear();
    CHECK_FALSE(pick()); // no fabricated children for a replacement hull
    node.sourceOrdinal = 2;
    CHECK(pick() == 2u); // a sensitive replacement hull picks its own mesh
    node.sourceOrdinal = 0;
    node.mergedOrdinals = {1, 2};
    f.cfg.boolean_cut = true;
    f.cfg.angle_cut_start_deg = 350;
    f.cfg.angle_cut_end_deg = 10;
    CHECK_FALSE(pick(false, true)); // the original sensors still need clipping
    f.cfg.boolean_cut = false;
    f.scene.nodes.at(passive).sourceOrdinal = 1;
    CHECK(pick() == 1u); // ordinary rendered surface beats the more distant merge
}

TEST_CASE("A baked wedge exposes a pickable cap on a merged sensor", "[viewer][detector_pick]") {
    DetectorFixture f;
    using namespace ir::semantic;
    Scene source;
    const ShapeId shape{1};
    const MaterialId material{1};
    const LogVolId module{1}, sensor{2};
    f.camera.target = {0, 5, 0};
    f.camera.yaw = glm::radians(90.f);
    f.camera.far_plane = 10.5f;
    source.root = {"module", module, glm::translate(glm::dmat4{1}, glm::dvec3{0, 5, 0})};
    source.shapes.emplace(shape, Shape{shape, BoxShape{1, 1, 0.1}});
    source.materials.emplace(material, SourceMaterial{material, "Silicon", std::nullopt, 2.33});
    source.logVols.emplace(module, LogicalVolume{module, "module", shape, material});
    source.logVols.emplace(sensor, LogicalVolume{sensor, "sensor", shape, material});
    source.logVols.at(module).daughters.push_back({"sensor", sensor, glm::dmat4{1}});
    source.metadata.tagSets.push_back({{"sensitive", "true"}});
    source.metadata.volumeTags[sensor] = 0;
    auto &node = f.scene.nodes.at(f.add(f.camera.target));
    node.worldTransform = glm::rotate(node.worldTransform, glm::radians(90.f), glm::vec3{0, 1, 0});
    node.mergedDescendants = true;
    node.mergedOrdinals = {1};
    node.sourceOrdinal = 0;
    f.cfg.boolean_cut = true; // remove +X,+Y
    DetectorTree tree(std::make_shared<ir::render::Scene>(f.scene),
                      std::make_shared<Scene>(source));
    auto pick = [&](bool baked) {
        return f.picker.pickSensitive(f.scene, f.camera, f.cfg, center, viewport, baked, tree);
    };
    // The front face is gone and the original back face is past the far plane.
    // Only the Boolean bake creates a visible cap on X=0.
    CHECK_FALSE(pick(false));
    CHECK(pick(true) == 1u);
    f.camera.target.z = 0.4f;
    CHECK_FALSE(pick(true)); // inside the merge bounds but outside this sensor
    f.camera.target.z = 0.f;
    f.camera.yaw = glm::radians(-90.f);
    f.camera.near_plane = 9.5f;
    CHECK_FALSE(pick(true)); // looking at the back of the cap
    f.scene.materials.at(f.material).doubleSided = true;
    CHECK(pick(true) == 1u);
    f.cfg.cull = CullOverride::ForceCull;
    CHECK_FALSE(pick(true));
    f.cfg.cull = CullOverride::ForceNoCull;
    CHECK(pick(true) == 1u);
    CHECK_FALSE(pick(false));
}

TEST_CASE("ODD gas tubes remain selectable inside merged muon chambers",
          "[viewer][detector_pick]") {
    const auto fixtures = std::filesystem::path{NODEHAMMER_FIXTURES_DIR};
    const auto path = fixtures.parent_path() / "odd.nhb.zst";
    const auto source = std::make_shared<ir::semantic::Scene>(ir::semantic::readFlatbuffer(path));
    const auto scene = pipeline::buildSceneFromPaths(fixtures / "configs/odd.toml", path).scene;
    REQUIRE(scene);
    REQUIRE(source->detector);
    DetectorTree tree(scene, source);
    DetectorPicker picker;
    for (const auto *readout : {"MuonBarrelHits", "MuonEndcapHits"}) {
        CAPTURE(readout);
        const auto &entries = source->detector->readouts.at(readout);
        REQUIRE_FALSE(entries.empty());
        const auto ordinal = entries.front().ordinal;
        const auto index = tree.find(ordinal);
        REQUIRE(index != DetectorTree::none);
        const auto &row = tree.rows().at(index);
        REQUIRE(row.sensitive);
        CHECK_FALSE(row.drawable);
        REQUIRE(row.owner != DetectorTree::none);
        tree.isolate(row.owner);

        // Approach the gas from the side, avoiding the central wire hole.
        const auto placement = tree.nodes()->geometryAt(ir::expanded::NodeId{ordinal + 1});
        const auto shape = source->logVols.at(placement.volume).shapeId;
        const auto &tube = std::get<ir::semantic::TubeShape>(source->shapes.at(shape).data);
        Camera camera;
        camera.target = glm::vec3{placement.world[3]};
        camera.distance = static_cast<float>(tube.rMax) + 0.1f;
        const auto axis = placement.world[2];
        camera.yaw = static_cast<float>(std::atan2(axis.z, -axis.x));
        auto pick = [&] {
            return picker.pickSensitive(*scene, camera, {}, center, viewport, false, tree);
        };
        CHECK(pick() == ordinal);
        tree.select(index, true);
        CHECK(tree.hasOutline());
        tree.toggle(row.owner);
        CHECK(tree.rows().at(index).hidden);
        CHECK_FALSE(pick());
        tree.showAll();
    }
}
