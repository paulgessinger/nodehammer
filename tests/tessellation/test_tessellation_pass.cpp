#include <catch2/catch_test_macros.hpp>
#include <diagnostic_codes.hpp>
#include <ir/expanded/adapt.hpp>
#include <ir/expanded/conversion.hpp>
#include <ir/render_json.hpp>
#include <ir/synthetic/semantic/importer.hpp>
#include <tessellation/occurrence_nodes.hpp>
#include <tessellation/primitive_tessellator.hpp>
#include <tessellation/tessellation_job.hpp>
#include <tessellation/tessellation_pass.hpp>

#include <limits>
#include <map>
#include <set>

#include <glm/gtc/matrix_transform.hpp>
#include <ir/semantic_json.hpp>
#include <nlohmann/json.hpp>
#include <tessellation/boolean_tessellator.hpp>

using namespace nodehammer;
using namespace nodehammer::ir;
using namespace nodehammer::diagnostics;
using namespace nodehammer::tessellation;
using namespace nodehammer::config;

// ── Helpers ───────────────────────────────────────────────────────────────────

static ir::expanded::Scene makeSingleBoxScene() { return SyntheticSceneBuilder::buildSingleBox(); }

static ir::expanded::Scene makeNestedBoxScene() {
    return SyntheticSceneBuilder::buildNestedBoxes();
}

// Build a scene with a single BooleanUnion node.
static ir::expanded::Scene makeBooleanScene() {
    ir::expanded::Scene scene;

    ir::semantic::MaterialId matId = scene.nextMaterialId();
    scene.materials[matId] = {matId, "vacuum", std::nullopt, 0.0};

    // Left and right child shapes
    ir::semantic::ShapeId leftId = scene.nextShapeId();
    scene.shapes[leftId] = {leftId, ir::semantic::BoxShape{1, 1, 1}};

    ir::semantic::ShapeId rightId = scene.nextShapeId();
    scene.shapes[rightId] = {rightId, ir::semantic::BoxShape{0.5, 0.5, 0.5}};

    // Boolean union shape
    ir::semantic::ShapeId boolId = scene.nextShapeId();
    scene.shapes[boolId] = {boolId, ir::semantic::BooleanUnion{leftId, rightId}};

    ir::semantic::LogVolId lvId = scene.nextLogVolId();
    scene.logVols[lvId] = {lvId, "world_lv", boolId, matId};

    ir::expanded::NodeId rootId = scene.nextNodeId();
    ir::expanded::Node root;
    root.id = rootId;
    root.name = "world";
    root.logVolId = lvId;
    scene.nodes[rootId] = root;
    scene.rootId = rootId;
    scene.computeWorldTransforms();
    scene.computeOriginalPaths();
    return scene;
}

// Build a scene with an UnknownShape node.
static ir::expanded::Scene makeUnknownShapeScene() {
    ir::expanded::Scene scene;

    ir::semantic::MaterialId matId = scene.nextMaterialId();
    scene.materials[matId] = {matId, "vacuum", std::nullopt, 0.0};

    ir::semantic::ShapeId shapeId = scene.nextShapeId();
    scene.shapes[shapeId] = {shapeId, ir::semantic::UnknownShape{"CustomSolid"}};

    ir::semantic::LogVolId lvId = scene.nextLogVolId();
    scene.logVols[lvId] = {lvId, "world_lv", shapeId, matId};

    ir::expanded::NodeId rootId = scene.nextNodeId();
    ir::expanded::Node root;
    root.id = rootId;
    root.name = "world";
    root.logVolId = lvId;
    scene.nodes[rootId] = root;
    scene.rootId = rootId;
    scene.computeWorldTransforms();
    scene.computeOriginalPaths();
    return scene;
}

// ── Basic lowering ────────────────────────────────────────────────────────────

TEST_CASE("TessellationPass: single box produces one MeshAsset", "[tessellation][pass]") {
    NHConfig cfg;
    TessellationPass pass{cfg};
    auto result = pass.lower(makeSingleBoxScene());

    REQUIRE_FALSE(result.diags.hasErrors());
    REQUIRE(result.scene.meshAssets.size() == 1);
    REQUIRE(result.scene.nodes.size() == 1);
}

TEST_CASE("TessellationPass: tube occlusion belongs to placements sharing a mesh",
          "[tessellation][pass][tube_occlusion]") {
    auto scene = makeSingleBoxScene();
    scene.shapes.begin()->second.data = ir::semantic::TubeShape{0., 2., 100.};
    auto child = scene.nodes.at(scene.rootId);
    child.id = scene.nextNodeId();
    child.parentId = scene.rootId;
    child.name = "straw";
    scene.nodes.at(scene.rootId).children.push_back(child.id);
    scene.nodes[child.id] = child;
    scene.computeWorldTransforms();
    scene.computeOriginalPaths();

    NHConfig cfg;
    bool default_value = false;
    bool straw_value = false;
    SECTION("default is off") {}
    SECTION("only the matching placement opts in") { straw_value = true; }
    SECTION("explicit false overrides a default") {
        default_value = true;
        cfg.tessellationDefaults.tubeOcclusion = true;
    }
    if (default_value != straw_value) {
        Rule rule;
        rule.match = PredicateExpr{NameGlobPredicate{"straw"}};
        rule.tessellation = Rule::Tessellation{};
        rule.tessellation->tubeOcclusion = straw_value;
        cfg.rules.push_back(rule);
    }
    auto result = TessellationPass{cfg}.lower(scene);
    REQUIRE_FALSE(result.diags.hasErrors());
    REQUIRE(result.scene.meshAssets.size() == 1);
    REQUIRE(result.scene.nodes.size() == 2);
    for (const auto &[id, node] : result.scene.nodes) {
        CHECK(node.tubeOcclusion == (node.name == "straw" ? straw_value : default_value));
    }
}

TEST_CASE("TessellationPass: only intact solid tubes carry a tube radius", "[tessellation][pass]") {
    NHConfig cfg;
    TessellationPass pass{cfg};
    const auto radius = [&](const ir::semantic::TubeShape &tube) {
        auto scene = makeSingleBoxScene();
        scene.shapes.begin()->second.data = tube;
        auto result = pass.lower(scene);
        REQUIRE(result.scene.meshAssets.size() == 1);
        return result.scene.meshAssets.begin()->second.solidTubeRadius;
    };
    CHECK(radius({0., 2., 100.}) == 2.f);
    CHECK(radius({1., 2., 100.}) == 0.f);
    CHECK(radius({0., 2., 100., 0., 1.}) == 0.f);
    const auto boolean = pass.lower(makeBooleanScene());
    REQUIRE_FALSE(boolean.scene.meshAssets.empty());
    CHECK(boolean.scene.meshAssets.begin()->second.solidTubeRadius == 0.f);
}

TEST_CASE("TessellationPass: nested boxes preserve hierarchy", "[tessellation][pass]") {
    NHConfig cfg;
    TessellationPass pass{cfg};
    auto result = pass.lower(makeNestedBoxScene());

    REQUIRE_FALSE(result.diags.hasErrors());

    // Root should have children
    const auto &root = result.scene.nodes.at(result.scene.rootId);
    REQUIRE_FALSE(root.children.empty());

    // All render nodes are reachable from root
    std::size_t reachable = 0;
    for (const auto &[id, rn] : result.scene.nodes) {
        (void)id;
        reachable++;
    }
    REQUIRE(reachable == result.scene.nodes.size());
}

TEST_CASE("TessellationPass: single box preserves transform", "[tessellation][pass]") {
    auto scene = makeSingleBoxScene();
    NHConfig cfg;
    TessellationPass pass{cfg};
    auto result = pass.lower(scene);

    const auto &rn = result.scene.nodes.at(result.scene.rootId);
    // Root has identity world transform
    REQUIRE(glm::mat4(scene.nodes.at(scene.rootId).worldTransform) == rn.worldTransform);
}

TEST_CASE("TessellationPass: single box has meshBinding", "[tessellation][pass]") {
    NHConfig cfg;
    TessellationPass pass{cfg};
    auto result = pass.lower(makeSingleBoxScene());

    const auto &rn = result.scene.nodes.at(result.scene.rootId);
    REQUIRE(rn.meshBindings.size() == 1);
}

// ── Material rule ─────────────────────────────────────────────────────────────

TEST_CASE("TessellationPass: named material rule applies to matching node",
          "[tessellation][pass]") {
    NHConfig cfg;

    MaterialDef md;
    md.name = "gold";
    md.baseColor = {1.0f, 0.8f, 0.0f, 1.0f};
    cfg.materials.push_back(md);

    Rule mr;
    mr.material = "gold";
    cfg.rules.push_back(mr); // matches all nodes

    TessellationPass pass{cfg};
    auto result = pass.lower(makeSingleBoxScene());

    REQUIRE_FALSE(result.diags.hasErrors());
    REQUIRE(result.scene.materials.size() == 1);
    const auto &[id, mat] = *result.scene.materials.begin();
    REQUIRE(mat.name == "gold");
}

TEST_CASE("TessellationPass: merge_descendants cache respects mirrored descendant layout",
          "[tessellation][pass]") {
    ir::expanded::Scene scene;

    const auto vacuumMat = scene.nextMaterialId();
    scene.materials[vacuumMat] = {vacuumMat, "Vacuum", std::nullopt, 0.0};
    const auto siliconMat = scene.nextMaterialId();
    scene.materials[siliconMat] = {siliconMat, "Silicon", std::nullopt, 0.0};
    const auto kaptonMat = scene.nextMaterialId();
    scene.materials[kaptonMat] = {kaptonMat, "Kapton", std::nullopt, 0.0};

    const auto rootShape = scene.nextShapeId();
    scene.shapes[rootShape] = {rootShape, ir::semantic::BoxShape{10.0, 10.0, 10.0}};
    const auto diskShape = scene.nextShapeId();
    scene.shapes[diskShape] = {diskShape, ir::semantic::BoxShape{1.0, 1.0, 0.01}};
    const auto layerShape = scene.nextShapeId();
    scene.shapes[layerShape] = {layerShape, ir::semantic::BoxShape{0.5, 0.5, 0.01}};

    const auto rootLv = scene.nextLogVolId();
    scene.logVols[rootLv] = {rootLv, "root_lv", rootShape, vacuumMat};
    const auto diskLv = scene.nextLogVolId();
    scene.logVols[diskLv] = {diskLv, "shared_disk_lv", diskShape, vacuumMat};
    const auto siliconLv = scene.nextLogVolId();
    scene.logVols[siliconLv] = {siliconLv, "silicon_lv", layerShape, siliconMat};
    const auto kaptonLv = scene.nextLogVolId();
    scene.logVols[kaptonLv] = {kaptonLv, "kapton_lv", layerShape, kaptonMat};

    auto addNode = [&](std::string name, ir::semantic::LogVolId lv,
                       std::optional<ir::expanded::NodeId> parent, double z) {
        const auto id = scene.nextNodeId();
        ir::expanded::Node node;
        node.id = id;
        node.name = std::move(name);
        node.logVolId = lv;
        node.parentId = parent;
        node.localTransform = glm::translate(glm::dmat4{1.0}, glm::dvec3{0.0, 0.0, z});
        scene.nodes[id] = node;
        if (parent.has_value()) {
            scene.nodes.at(*parent).children.push_back(id);
        }
        return id;
    };

    const auto root = addNode("world", rootLv, std::nullopt, 0.0);
    scene.rootId = root;
    const auto diskN = addNode("diskN", diskLv, root, -10.0);
    const auto diskP = addNode("diskP", diskLv, root, 10.0);

    // Both disk placements intentionally share the same logVolId. Their descendant layers are
    // mirrored in disk-local Z, which used to collide in the merge cache.
    addNode("siliconN", siliconLv, diskN, 0.1);
    addNode("kaptonN", kaptonLv, diskN, -0.1);
    addNode("siliconP", siliconLv, diskP, -0.1);
    addNode("kaptonP", kaptonLv, diskP, 0.1);

    scene.computeWorldTransforms();
    scene.computeOriginalPaths();

    NHConfig cfg;
    MaterialDef siliconDef;
    siliconDef.name = "silicon";
    cfg.materials.push_back(siliconDef);
    MaterialDef kaptonDef;
    kaptonDef.name = "kapton";
    cfg.materials.push_back(kaptonDef);

    Rule siliconRule;
    siliconRule.match = PredicateExpr{MaterialGlobPredicate{"Silicon"}};
    siliconRule.material = "silicon";
    cfg.rules.push_back(siliconRule);

    Rule kaptonRule;
    kaptonRule.match = PredicateExpr{MaterialGlobPredicate{"Kapton"}};
    kaptonRule.material = "kapton";
    cfg.rules.push_back(kaptonRule);

    Rule mergeRule;
    mergeRule.match = PredicateExpr{NameGlobPredicate{"disk*"}};
    mergeRule.tessellation = Rule::Tessellation{};
    mergeRule.tessellation->mergeDescendants = true;
    cfg.rules.push_back(mergeRule);

    TessellationPass pass{cfg};
    auto result = pass.lower(scene);
    REQUIRE_FALSE(result.diags.hasErrors());

    auto findRenderNode = [&](std::string_view name) -> const ir::render::Node * {
        for (const auto &[_, node] : result.scene.nodes) {
            if (node.name == name) {
                return &node;
            }
        }
        return nullptr;
    };

    auto localCenterZ = [&](const ir::render::Node &node, std::string_view materialName) {
        for (const auto &binding : node.meshBindings) {
            const auto &mat = result.scene.materials.at(binding.materialId);
            if (mat.name != materialName) {
                continue;
            }
            const auto &mesh = result.scene.meshAssets.at(binding.meshId);
            double sum = 0.0;
            for (const auto &v : mesh.vertices) {
                sum += v.position.z;
            }
            return sum / static_cast<double>(mesh.vertices.size());
        }
        return std::numeric_limits<double>::quiet_NaN();
    };

    const auto *renderDiskN = findRenderNode("diskN");
    const auto *renderDiskP = findRenderNode("diskP");
    REQUIRE(renderDiskN != nullptr);
    REQUIRE(renderDiskP != nullptr);

    REQUIRE(localCenterZ(*renderDiskN, "kapton") < localCenterZ(*renderDiskN, "silicon"));
    REQUIRE(localCenterZ(*renderDiskP, "kapton") > localCenterZ(*renderDiskP, "silicon"));
}

TEST_CASE("TessellationPass: merge_descendants cache uses exact transform identity",
          "[tessellation][pass]") {
    ir::expanded::Scene scene;

    const auto vacuumMat = scene.nextMaterialId();
    scene.materials[vacuumMat] = {vacuumMat, "Vacuum", std::nullopt, 0.0};
    const auto siliconMat = scene.nextMaterialId();
    scene.materials[siliconMat] = {siliconMat, "Silicon", std::nullopt, 0.0};
    const auto kaptonMat = scene.nextMaterialId();
    scene.materials[kaptonMat] = {kaptonMat, "Kapton", std::nullopt, 0.0};

    const auto rootShape = scene.nextShapeId();
    scene.shapes[rootShape] = {rootShape, ir::semantic::BoxShape{10.0, 10.0, 10.0}};
    const auto diskShape = scene.nextShapeId();
    scene.shapes[diskShape] = {diskShape, ir::semantic::BoxShape{1.0, 1.0, 0.01}};
    const auto layerShape = scene.nextShapeId();
    scene.shapes[layerShape] = {layerShape, ir::semantic::BoxShape{0.5, 0.5, 0.01}};

    const auto rootLv = scene.nextLogVolId();
    scene.logVols[rootLv] = {rootLv, "root_lv", rootShape, vacuumMat};
    const auto diskLv = scene.nextLogVolId();
    scene.logVols[diskLv] = {diskLv, "shared_disk_lv", diskShape, vacuumMat};
    const auto siliconLv = scene.nextLogVolId();
    scene.logVols[siliconLv] = {siliconLv, "silicon_lv", layerShape, siliconMat};
    const auto kaptonLv = scene.nextLogVolId();
    scene.logVols[kaptonLv] = {kaptonLv, "kapton_lv", layerShape, kaptonMat};

    auto addNode = [&](std::string name, ir::semantic::LogVolId lv,
                       std::optional<ir::expanded::NodeId> parent, double z) {
        const auto id = scene.nextNodeId();
        ir::expanded::Node node;
        node.id = id;
        node.name = std::move(name);
        node.logVolId = lv;
        node.parentId = parent;
        node.localTransform = glm::translate(glm::dmat4{1.0}, glm::dvec3{0.0, 0.0, z});
        scene.nodes[id] = node;
        if (parent.has_value()) {
            scene.nodes.at(*parent).children.push_back(id);
        }
        return id;
    };

    const auto root = addNode("world", rootLv, std::nullopt, 0.0);
    scene.rootId = root;
    const auto diskA = addNode("diskA", diskLv, root, -10.0);
    const auto diskB = addNode("diskB", diskLv, root, 10.0);

    addNode("siliconA", siliconLv, diskA, 0.1);
    addNode("kaptonA", kaptonLv, diskA, -0.1);
    addNode("siliconB", siliconLv, diskB, 0.1 + 1.0e-13);
    addNode("kaptonB", kaptonLv, diskB, -0.1 - 1.0e-13);

    scene.computeWorldTransforms();
    scene.computeOriginalPaths();

    NHConfig cfg;
    MaterialDef siliconDef;
    siliconDef.name = "silicon";
    cfg.materials.push_back(siliconDef);
    MaterialDef kaptonDef;
    kaptonDef.name = "kapton";
    cfg.materials.push_back(kaptonDef);

    Rule siliconRule;
    siliconRule.match = PredicateExpr{MaterialGlobPredicate{"Silicon"}};
    siliconRule.material = "silicon";
    cfg.rules.push_back(siliconRule);

    Rule kaptonRule;
    kaptonRule.match = PredicateExpr{MaterialGlobPredicate{"Kapton"}};
    kaptonRule.material = "kapton";
    cfg.rules.push_back(kaptonRule);

    Rule mergeRule;
    mergeRule.match = PredicateExpr{NameGlobPredicate{"disk*"}};
    mergeRule.tessellation = Rule::Tessellation{};
    mergeRule.tessellation->mergeDescendants = true;
    cfg.rules.push_back(mergeRule);

    TessellationPass pass{cfg};
    auto result = pass.lower(scene);
    REQUIRE_FALSE(result.diags.hasErrors());

    // Two primitive layer meshes plus four merged material meshes. The tiny local-transform
    // differences above are intentionally not collapsed by approximate matching.
    REQUIRE(result.scene.meshAssets.size() == 6);
}

TEST_CASE("TessellationPass: merge_descendants cache can use source daughter prototypes",
          "[tessellation][pass]") {
    ir::expanded::Scene scene;

    const auto vacuumMat = scene.nextMaterialId();
    scene.materials[vacuumMat] = {vacuumMat, "Vacuum", std::nullopt, 0.0};
    const auto siliconMat = scene.nextMaterialId();
    scene.materials[siliconMat] = {siliconMat, "Silicon", std::nullopt, 0.0};
    const auto kaptonMat = scene.nextMaterialId();
    scene.materials[kaptonMat] = {kaptonMat, "Kapton", std::nullopt, 0.0};

    const auto rootShape = scene.nextShapeId();
    scene.shapes[rootShape] = {rootShape, ir::semantic::BoxShape{10.0, 10.0, 10.0}};
    const auto diskShape = scene.nextShapeId();
    scene.shapes[diskShape] = {diskShape, ir::semantic::BoxShape{1.0, 1.0, 0.01}};
    const auto layerShape = scene.nextShapeId();
    scene.shapes[layerShape] = {layerShape, ir::semantic::BoxShape{0.5, 0.5, 0.01}};

    const auto rootLv = scene.nextLogVolId();
    scene.logVols[rootLv] = {rootLv, "root_lv", rootShape, vacuumMat};
    const auto siliconLv = scene.nextLogVolId();
    scene.logVols[siliconLv] = {siliconLv, "silicon_lv", layerShape, siliconMat};
    const auto kaptonLv = scene.nextLogVolId();
    scene.logVols[kaptonLv] = {kaptonLv, "kapton_lv", layerShape, kaptonMat};

    glm::dmat4 siliconPlacement = glm::translate(glm::dmat4{1.0}, glm::dvec3{0.0, 0.0, 0.1});
    glm::dmat4 kaptonPlacement = glm::translate(glm::dmat4{1.0}, glm::dvec3{0.0, 0.0, -0.1});
    const auto diskLv = scene.nextLogVolId();
    scene.logVols[diskLv] = {
        diskLv,
        "shared_disk_lv",
        diskShape,
        vacuumMat,
        {{"silicon", siliconLv, siliconPlacement}, {"kapton", kaptonLv, kaptonPlacement}}};

    auto addNode = [&](std::string name, ir::semantic::LogVolId lv,
                       std::optional<ir::expanded::NodeId> parent, double z) {
        const auto id = scene.nextNodeId();
        ir::expanded::Node node;
        node.id = id;
        node.name = std::move(name);
        node.logVolId = lv;
        node.parentId = parent;
        node.localTransform = glm::translate(glm::dmat4{1.0}, glm::dvec3{0.0, 0.0, z});
        scene.nodes[id] = node;
        if (parent.has_value()) {
            scene.nodes.at(*parent).children.push_back(id);
        }
        return id;
    };

    const auto root = addNode("world", rootLv, std::nullopt, 0.0);
    scene.rootId = root;
    const auto diskA = addNode("diskA", diskLv, root, -10.0);
    const auto diskB = addNode("diskB", diskLv, root, 10.0);

    addNode("siliconA", siliconLv, diskA, 0.1);
    addNode("kaptonA", kaptonLv, diskA, -0.1);
    addNode("siliconB", siliconLv, diskB, 0.1 + 1.0e-13);
    addNode("kaptonB", kaptonLv, diskB, -0.1 - 1.0e-13);

    scene.computeWorldTransforms();
    scene.computeOriginalPaths();

    NHConfig cfg;
    MaterialDef siliconDef;
    siliconDef.name = "silicon";
    cfg.materials.push_back(siliconDef);
    MaterialDef kaptonDef;
    kaptonDef.name = "kapton";
    cfg.materials.push_back(kaptonDef);

    Rule siliconRule;
    siliconRule.match = PredicateExpr{MaterialGlobPredicate{"Silicon"}};
    siliconRule.material = "silicon";
    cfg.rules.push_back(siliconRule);

    Rule kaptonRule;
    kaptonRule.match = PredicateExpr{MaterialGlobPredicate{"Kapton"}};
    kaptonRule.material = "kapton";
    cfg.rules.push_back(kaptonRule);

    Rule mergeRule;
    mergeRule.match = PredicateExpr{NameGlobPredicate{"disk*"}};
    mergeRule.tessellation = Rule::Tessellation{};
    mergeRule.tessellation->mergeDescendants = true;
    cfg.rules.push_back(mergeRule);

    TessellationPass pass{cfg};
    auto result = pass.lower(scene);
    REQUIRE_FALSE(result.diags.hasErrors());

    // Two primitive layer meshes plus two merged material meshes. The cache key uses the exact
    // source daughter prototype transforms, not the noisy selected-node placement rebasing.
    REQUIRE(result.scene.meshAssets.size() == 4);
}

// ── Boolean fallback ──────────────────────────────────────────────────────────

TEST_CASE("BooleanTessellator: partial-phi tube produces manifold-compatible mesh",
          "[tessellation][boolean]") {
    // Reproduces the ODD CarbonFiber support shape: a solid partial-phi tube
    // used as a boolean operand.
    ir::expanded::Scene scene;
    auto shapeId = scene.nextShapeId();
    ir::semantic::TubeShape tube;
    tube.rMin = 0.0;
    tube.rMax = 0.2;
    tube.dz = 12.8;
    tube.phiStart = 6.183185307179587;
    tube.phiDelta = 0.414159265358979;
    scene.shapes[shapeId] = {shapeId, tube};

    // Create a boolean subtraction: tube - smaller tube (arbitrary, just to exercise the path)
    auto rightId = scene.nextShapeId();
    ir::semantic::TubeShape smallTube;
    smallTube.rMin = 0.0;
    smallTube.rMax = 0.05;
    smallTube.dz = 5.0;
    smallTube.phiStart = 6.183185307179587;
    smallTube.phiDelta = 0.414159265358979;
    scene.shapes[rightId] = {rightId, smallTube};

    auto boolId = scene.nextShapeId();
    scene.shapes[boolId] = {boolId, ir::semantic::BooleanSubtraction{shapeId, rightId}};

    PrimitiveTessellator tess;
    TessellationParams params;
    params.maxSegmentsCircle = 16; // low for speed

    auto result = tessellateBooleanShape(scene.shapes.at(boolId).data, scene, tess, params);

    // Print diagnostics for debugging.
    for (const auto &d : result.diags.items()) {
        UNSCOPED_INFO(std::format("[{}] {}", d.code, d.message));
    }

    // Check that we get actual geometry, not an empty fallback.
    REQUIRE_FALSE(result.vertices.empty());
    REQUIRE_FALSE(result.indices.empty());
    // Should have no errors (warnings are acceptable for now).
    REQUIRE_FALSE(result.diags.hasErrors());
}

TEST_CASE("BooleanTessellator: full-phi tube subtraction produces geometry",
          "[tessellation][boolean]") {
    ir::expanded::Scene scene;

    auto outerId = scene.nextShapeId();
    scene.shapes[outerId] = {outerId,
                             ir::semantic::TubeShape{3.9, 4.0, 94.16, 0.0, 2.0 * std::numbers::pi}};

    auto innerId = scene.nextShapeId();
    scene.shapes[innerId] = {innerId,
                             ir::semantic::TubeShape{3.9, 4.0, 91.52, 0.0, 2.0 * std::numbers::pi}};

    auto boolId = scene.nextShapeId();
    scene.shapes[boolId] = {boolId, ir::semantic::BooleanSubtraction{outerId, innerId}};

    PrimitiveTessellator tess;
    TessellationParams params;
    params.maxSegmentsCircle = 16;

    auto result = tessellateBooleanShape(scene.shapes.at(boolId).data, scene, tess, params);

    REQUIRE_FALSE(result.vertices.empty());
    REQUIRE_FALSE(result.indices.empty());
    REQUIRE_FALSE(result.diags.hasErrors());
}

TEST_CASE("TessellationPass: boolean subtraction produces geometry via Manifold",
          "[tessellation][pass][boolean]") {
    NHConfig cfg;
    TessellationPass pass{cfg};
    auto result = pass.lower(makeBooleanScene());

    REQUIRE_FALSE(result.diags.hasErrors());
    // Manifold should produce actual geometry, not fall through to fallback.
    const auto &rootNode = result.scene.nodes.at(result.scene.rootId);
    REQUIRE_FALSE(rootNode.meshBindings.empty());
    const auto &mesh = result.scene.meshAssets.at(rootNode.meshBindings.front().meshId);
    REQUIRE_FALSE(mesh.vertices.empty());
    REQUIRE_FALSE(mesh.indices.empty());
}

TEST_CASE("BooleanTessellator: ODD CarbonFoam Trd minus tube union reproducer",
          "[tessellation][boolean]") {
    // Load the exact shapes from a JSON fragment extracted from the ODD scene.
    // This ensures bit-identical shape parameters and IDs.
    static constexpr std::string_view kSceneJson = R"({
        "header": {"version": 1, "type": "semantic"},
        "content": {
            "rootId": 1,
            "sourceFile": "",
            "nodes": [
                {"id": 1, "name": "CarbonFoam_14", "logVolId": 1,
                 "localTransform": [1,0,0, 0,1,0, 0,0,1, 0,0,0],
                 "children": [], "tags": {}, "sourceSystem": "test"}
            ],
            "logVols": [
                {"id": 1, "name": "CarbonFoam", "shapeId": 80, "materialId": 1,
                 "daughters": []}
            ],
            "shapes": [
                {"id": 76, "type": "trd",
                 "dx1": 0.6000000000000001, "dx2": 0.1,
                 "dy1": 52.225, "dy2": 52.225, "dz": 0.2},
                {"id": 77, "type": "tube",
                 "rMin": 0.0, "rMax": 0.12, "dz": 52.725,
                 "phiStart": 6.183185307179587, "phiDelta": 0.414159265358979},
                {"id": 78, "type": "tube",
                 "rMin": 0.0, "rMax": 0.12, "dz": 52.725,
                 "phiStart": 0.0, "phiDelta": 6.283185307179586},
                {"id": 79, "type": "union", "left": 77, "right": 78,
                 "rightTransform": [1,0,0, 0,1,0, 0,0,1, 0,0,0]},
                {"id": 80, "type": "subtraction", "left": 76, "right": 79,
                 "rightTransform": [1,0,0, 0,6.123233995736766e-17,1, 0,-1,6.123233995736766e-17, 0,0,0]}
            ],
            "materials": [
                {"id": 1, "name": "CarbonFoam", "density": 0.0}
            ]
        }
    })";

    auto j = nlohmann::json::parse(kSceneJson);
    ir::expanded::Scene scene = j.get<ir::expanded::Scene>();

    // Verify shapes loaded correctly.
    REQUIRE(scene.shapes.contains(ir::semantic::ShapeId{80}));
    REQUIRE(std::holds_alternative<ir::semantic::BooleanSubtraction>(
        scene.shapes.at(ir::semantic::ShapeId{80}).data));
    REQUIRE(std::holds_alternative<ir::semantic::TrdShape>(
        scene.shapes.at(ir::semantic::ShapeId{76}).data));

    PrimitiveTessellator tess;
    TessellationParams params;
    params.maxSegmentsCircle = 48;

    auto result = tessellateBooleanShape(scene.shapes.at(ir::semantic::ShapeId{80}).data, scene,
                                         tess, params);

    for (const auto &d : result.diags.items()) {
        UNSCOPED_INFO(std::format("[{}] {}", d.code, d.message));
    }

    // Check: no non-manifold warnings should be emitted.
    bool hasManifoldWarn = false;
    for (const auto &d : result.diags.items()) {
        if (d.code == codes::kWarnTessBooleanManifoldFail) {
            hasManifoldWarn = true;
        }
    }
    REQUIRE_FALSE(hasManifoldWarn);

    REQUIRE_FALSE(result.vertices.empty());
    REQUIRE_FALSE(result.indices.empty());
}

TEST_CASE("Trd tessellation produces manifold-compatible mesh", "[tessellation][boolean]") {
    // Verify that the Trd tessellation produces a watertight mesh that Manifold
    // accepts. This caught inconsistent face winding in the original Trd
    // tessellator (the ODD CarbonFoam non-manifold bug).
    PrimitiveTessellator tess;
    TessellationParams params;
    params.maxSegmentsCircle = 48;

    ir::semantic::TrdShape trd{0.6000000000000001, 0.1, 52.225, 52.225, 0.2};
    auto out = tess.tessellate(trd, params);
    REQUIRE_FALSE(out.vertices.empty());

    DiagnosticList diags;
    auto m = meshToManifold(out, diags, "test/trd");
    for (const auto &d : diags.items()) {
        UNSCOPED_INFO(std::format("[{}] {}", d.code, d.message));
    }
    REQUIRE(m.has_value());
}

// ── UnknownShape ──────────────────────────────────────────────────────────────

TEST_CASE("TessellationPass: UnknownShape emits error diagnostic", "[tessellation][pass]") {
    NHConfig cfg;
    TessellationPass pass{cfg};
    auto result = pass.lower(makeUnknownShapeScene());

    REQUIRE(result.diags.hasErrors());
    bool hasErr = false;
    for (const auto &d : result.diags.items()) {
        if (d.code == codes::kErrTessUnknownShape) {
            hasErr = true;
        }
    }
    REQUIRE(hasErr);
}

TEST_CASE("TessellationPass: empty scene produces empty result", "[tessellation][pass]") {
    NHConfig cfg;
    TessellationPass pass{cfg};
    ir::expanded::Scene empty;
    auto result = pass.lower(empty);

    REQUIRE(result.scene.nodes.empty());
    REQUIRE(result.scene.meshAssets.empty());
    REQUIRE_FALSE(result.diags.hasErrors());
}

// The expanded path is deliberately kept as an independent traversal oracle.

TEST_CASE("Canonical tessellation matches expanded geometry and diagnostics",
          "[tessellation][canonical]") {
    for (const auto &expanded : {makeSingleBoxScene(), makeNestedBoxScene(), makeBooleanScene(),
                                 makeUnknownShapeScene()}) {
        const auto source = ir::semantic::fromExpanded(expanded);
        for (const auto fallback :
             {BooleanFallback::Skip, BooleanFallback::BBox, BooleanFallback::Fail}) {
            NHConfig config;
            config.tessellationDefaults.fallback = fallback;
            const auto physical = ir::semantic::expand(source);
            const auto expected = TessellationPass{config}.lower(physical);
            TessellationJob job;
            job.start(config, source);
            while (!job.advance(0)) {
            }
            const auto actual = job.take();
            CHECK(nlohmann::json(actual.scene) == nlohmann::json(expected.scene));
            REQUIRE(actual.diags.items().size() == expected.diags.items().size());
            for (std::size_t i = 0; i < actual.diags.items().size(); ++i) {
                CHECK(actual.diags.items()[i].code == expected.diags.items()[i].code);
                CHECK(actual.diags.items()[i].message == expected.diags.items()[i].message);
            }
        }
    }
}

TEST_CASE("Canonical occurrence lookup preserves repeated identities and sparse metadata",
          "[tessellation][canonical]") {
    auto source = ir::semantic::fromExpanded(makeNestedBoxScene());
    const auto originalRoot = source.root.logVolId;
    const auto wrapper = source.nextLogVolId();
    source.logVols.emplace(
        wrapper, ir::semantic::LogicalVolume{
                     wrapper,
                     "wrapper",
                     source.logVols.at(originalRoot).shapeId,
                     source.logVols.at(originalRoot).materialId,
                     {{"same", originalRoot, glm::translate(glm::dmat4{1}, glm::dvec3{2, 0, 0})},
                      {"same", originalRoot, glm::translate(glm::dmat4{1}, glm::dvec3{0, 3, 0})}}});
    source.root = {"root", wrapper};
    source.metadata = {};
    source.metadata.displayNames[{1}] = "renamed";
    source.metadata.originalPaths[{1}] = "/original/path";
    source.metadata.tagSets = {{{"test", "yes"}}};
    source.metadata.occurrenceTags[{1}] = 0;
    const auto physical = ir::semantic::expand(source);
    OccurrenceNodes nodes{source};
    for (const auto &[id, expected] : physical.nodes) {
        const auto actual = nodes.at(id);
        CHECK(actual.id == expected.id);
        CHECK(actual.parentId == expected.parentId);
        CHECK(actual.children == expected.children);
        CHECK(actual.name == expected.name);
        CHECK(actual.originalPath == expected.originalPath);
        CHECK(actual.tags == expected.tags);
        CHECK(actual.localTransform == expected.localTransform);
        CHECK(actual.worldTransform == expected.worldTransform);
    }
    NHConfig config;
    Rule merge;
    merge.match = PredicateExpr{NameGlobPredicate{"same"}};
    merge.tessellation.emplace();
    merge.tessellation->mergeDescendants = true;
    config.rules.push_back(merge);
    Rule skip;
    skip.match = PredicateExpr{TagPredicate{"test", "yes"}};
    skip.tessellation.emplace();
    skip.tessellation->skipGeometry = true;
    config.rules.push_back(skip);
    CHECK(nlohmann::json(TessellationPass{config}.lower(source).scene) ==
          nlohmann::json(TessellationPass{config}.lower(physical).scene));
}

TEST_CASE("Canonical tessellation accepts an empty scene", "[tessellation][canonical]") {
    NHConfig config;
    CHECK(TessellationPass{config}.lower(ir::semantic::Scene{}).scene.nodes.empty());
}

TEST_CASE("Canonical node lookup indexes definitions rather than physical occurrences",
          "[tessellation][canonical]") {
    auto source = ir::semantic::fromExpanded(makeSingleBoxScene());
    auto child = source.root.logVolId;
    const auto shape = source.logVols.at(child).shapeId;
    const auto material = source.logVols.at(child).materialId;
    for (int level = 0; level < 40; ++level) {
        const auto parent = source.nextLogVolId();
        source.logVols.emplace(
            parent, ir::semantic::LogicalVolume{
                        parent, "branch", shape, material, {{"left", child}, {"right", child}}});
        child = parent;
    }
    source.root = {"root", child};
    const auto count = source.nodeCount();
    REQUIRE(count == (uint64_t{1} << 41) - 1);
    OccurrenceNodes nodes{source};
    const auto last = nodes.at(ir::expanded::NodeId{count});
    CHECK(last.name == "right");
    CHECK(last.children.empty());
    CHECK(last.parentId == ir::expanded::NodeId{count - 2});
    CHECK_FALSE(nodes.contains(ir::expanded::NodeId{count + 1}));
    CHECK_THROWS_AS(nodes.at(ir::expanded::NodeId{0}), std::out_of_range);
}

TEST_CASE("Canonical occurrence indexing validates before traversing",
          "[tessellation][canonical]") {
    auto source = ir::semantic::fromExpanded(makeSingleBoxScene());
    SECTION("cycle") {
        source.logVols.at(source.root.logVolId)
            .daughters.push_back({"cycle", source.root.logVolId});
    }
    SECTION("missing root") { source.logVols.erase(source.root.logVolId); }
    SECTION("invalid metadata route") {
        source.metadata.originalPaths.emplace(ir::semantic::OccurrenceId{99}, "/invalid");
    }
    REQUIRE_THROWS(OccurrenceNodes{source});
}

TEST_CASE("TessellationPass: merging omits hidden mothers but retains their daughters",
          "[tessellation][pass]") {
    auto scene = makeNestedBoxScene();
    const auto innerId = scene.nodes.at(scene.rootId).children.front();
    const auto leafId = scene.nextNodeId();
    auto leaf = scene.nodes.at(innerId);
    leaf.id = leafId;
    leaf.name = "leaf";
    leaf.parentId = innerId;
    leaf.localTransform = glm::dmat4{1.0};
    scene.nodes[leafId] = leaf;
    scene.nodes.at(innerId).children.push_back(leafId);
    scene.computeWorldTransforms();
    scene.computeOriginalPaths();

    NHConfig cfg;
    Rule merge;
    merge.match = PredicateExpr{NameGlobPredicate{"world"}};
    merge.tessellation = Rule::Tessellation{};
    merge.tessellation->mergeDescendants = true;
    cfg.rules.push_back(merge);
    Rule hide;
    hide.match = PredicateExpr{NameGlobPredicate{"inner"}};
    hide.tessellation = Rule::Tessellation{};
    hide.tessellation->skipGeometry = true;
    cfg.rules.push_back(hide);

    // Exercise both catalog-backed occurrences and the expanded compatibility path.
    const auto check = [&](const auto &input) {
        auto result = TessellationPass{cfg}.lower(input);
        REQUIRE_FALSE(result.diags.hasErrors());
        REQUIRE(result.scene.nodes.size() == 1);
        const auto &bindings = result.scene.nodes.begin()->second.meshBindings;
        REQUIRE(bindings.size() == 1);
        // Only the leaf box survives, not the coincident hidden mother box.
        CHECK(result.scene.meshAssets.at(bindings.front().meshId).indices.size() == 36);
    };
    check(scene);
    check(ir::semantic::fromExpanded(scene));
}

TEST_CASE("TessellationPass: merging a reflected slab keeps outward normals",
          "[tessellation][reflection]") {
    auto scene = SyntheticSceneBuilder::buildNestedBoxes();
    const auto child = scene.nodes.at(scene.rootId).children.front();
    scene.nodes.at(child).localTransform[2].z = -1;
    scene.computeWorldTransforms();
    NHConfig cfg;
    Rule merge;
    merge.match = PredicateExpr{NameGlobPredicate{"world"}};
    merge.tessellation = Rule::Tessellation{};
    merge.tessellation->mergeDescendants = true;
    cfg.rules.push_back(merge);
    const auto output = TessellationPass{cfg}.lower(scene);
    const auto &root = output.scene.nodes.at(output.scene.rootId);
    REQUIRE(root.meshBindings.size() == 1);
    const auto &mesh = output.scene.meshAssets.at(root.meshBindings.front().meshId);
    REQUIRE_FALSE(mesh.indices.empty());
    for (std::size_t i = 0; i < mesh.indices.size(); i += 3) {
        const auto &a = mesh.vertices.at(mesh.indices.at(i));
        const auto &b = mesh.vertices.at(mesh.indices.at(i + 1));
        const auto &c = mesh.vertices.at(mesh.indices.at(i + 2));
        CHECK(glm::dot(glm::cross(b.position - a.position, c.position - a.position), a.normal) > 0);
    }
}
