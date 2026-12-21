#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <diagnostic_codes.hpp>
#include <ir/expanded/conversion.hpp>
#include <ir/semantic.hpp>
#include <ir/semantic/flatbuffer.hpp>
#include <ir/semantic/importer.hpp>
#include <ir/tgeo/semantic/importer.hpp>

#include <TGeoArb8.h>
#include <TGeoBBox.h>
#include <TGeoCompositeShape.h>
#include <TGeoEltu.h>
#include <TGeoHype.h>
#include <TGeoManager.h>
#include <TGeoMatrix.h>
#include <TGeoPara.h>
#include <TGeoSphere.h>
#include <TGeoTube.h>
#include <TGeoVolume.h>
#include <TGeoXtru.h>
#include <cmath>
#include <ir/tgeo/semantic/shape_dispatch.hpp>
#include <numbers>

// ── Helpers ───────────────────────────────────────────────────────────────────

/// Delete any lingering gGeoManager and start fresh.
static void resetManager() {
    delete gGeoManager;
    gGeoManager = nullptr;
}

// ── Tests ─────────────────────────────────────────────────────────────────────

TEST_CASE("TGeoImporter: formatName and supportedExtensions", "[import][tgeo]") {
    nodehammer::ir::TGeoImporter imp;
    REQUIRE(imp.formatName() == "tgeo");
    REQUIRE(imp.supportedExtensions() == std::vector<std::string>{"root"});
    nodehammer::ir::ImporterRegistry registry;
    registry.registerImporter(std::make_unique<nodehammer::ir::TGeoImporter>());
    REQUIRE(registry.resolve("detector.root") != nullptr);
    REQUIRE(registry.resolve("detector.ROOT") != nullptr);
}

TEST_CASE("TGeoImporter: TGeoBBox -> BoxShape", "[import][tgeo]") {
    resetManager();
    auto *mgr = new TGeoManager("testBox", "testBox");
    auto *mat = new TGeoMaterial("vacuum", 0, 0, 0);
    auto *med = new TGeoMedium("vacuum", 1, mat);
    auto *top = mgr->MakeBox("world", med, 10.0, 20.0, 30.0);
    mgr->SetTopVolume(top);
    mgr->CloseGeometry();

    nodehammer::ir::TGeoImporter imp;
    auto resultImport = imp.import(gGeoManager);
    nodehammer::ir::expanded::ImportResult result{
        nodehammer::ir::semantic::expand(resultImport.scene), std::move(resultImport.diags)};
    REQUIRE_FALSE(result.diags.hasErrors());

    bool found = false;
    for (const auto &[id, s] : result.scene.shapes) {
        if (std::holds_alternative<nodehammer::ir::semantic::BoxShape>(s.data)) {
            const auto &bs = std::get<nodehammer::ir::semantic::BoxShape>(s.data);
            REQUIRE(bs.dx == Catch::Approx(10.0));
            REQUIRE(bs.dy == Catch::Approx(20.0));
            REQUIRE(bs.dz == Catch::Approx(30.0));
            found = true;
        }
    }
    REQUIRE(found);
}

TEST_CASE("TGeoImporter: TGeoTube -> TubeShape", "[import][tgeo]") {
    resetManager();
    auto *mgr = new TGeoManager("testTube", "testTube");
    auto *mat = new TGeoMaterial("vacuum", 0, 0, 0);
    auto *med = new TGeoMedium("vacuum", 1, mat);
    auto *top = new TGeoVolume("world", new TGeoTube("tube", 5.0, 10.0, 25.0), med);
    mgr->SetTopVolume(top);
    mgr->CloseGeometry();

    nodehammer::ir::TGeoImporter imp;
    auto resultImport = imp.import(gGeoManager);
    nodehammer::ir::expanded::ImportResult result{
        nodehammer::ir::semantic::expand(resultImport.scene), std::move(resultImport.diags)};
    REQUIRE_FALSE(result.diags.hasErrors());

    bool found = false;
    for (const auto &[id, s] : result.scene.shapes) {
        if (std::holds_alternative<nodehammer::ir::semantic::TubeShape>(s.data)) {
            const auto &ts = std::get<nodehammer::ir::semantic::TubeShape>(s.data);
            REQUIRE(ts.rMin == Catch::Approx(5.0));
            REQUIRE(ts.rMax == Catch::Approx(10.0));
            REQUIRE(ts.dz == Catch::Approx(25.0));
            found = true;
        }
    }
    REQUIRE(found);
}

TEST_CASE("TGeoImporter: nested volumes -> correct parent-child hierarchy", "[import][tgeo]") {
    resetManager();
    auto *mgr = new TGeoManager("nested", "nested");
    auto *mat = new TGeoMaterial("vacuum", 0, 0, 0);
    auto *med = new TGeoMedium("vacuum", 1, mat);
    auto *top = mgr->MakeBox("world", med, 500, 500, 500);
    auto *child = mgr->MakeBox("inner", med, 10, 10, 10);
    top->AddNode(child, 1, new TGeoTranslation(0, 0, 100));
    mgr->SetTopVolume(top);
    mgr->CloseGeometry();

    nodehammer::ir::TGeoImporter imp;
    auto resultImport = imp.import(gGeoManager);
    nodehammer::ir::expanded::ImportResult result{
        nodehammer::ir::semantic::expand(resultImport.scene), std::move(resultImport.diags)};
    REQUIRE_FALSE(result.diags.hasErrors());
    REQUIRE(result.scene.nodes.size() == 2);

    const auto &root = result.scene.nodes.at(result.scene.rootId);
    REQUIRE(root.children.size() == 1);

    const auto childId = root.children.front();
    const auto &childNode = result.scene.nodes.at(childId);
    REQUIRE(childNode.parentId == result.scene.rootId);
    REQUIRE(childNode.worldTransform[3].z == Catch::Approx(100.0));
}

TEST_CASE("TGeoImporter: same TGeoVolume placed twice -> one LV, two nodes", "[import][tgeo]") {
    resetManager();
    auto *mgr = new TGeoManager("reuse", "reuse");
    auto *mat = new TGeoMaterial("vacuum", 0, 0, 0);
    auto *med = new TGeoMedium("vacuum", 1, mat);
    auto *top = mgr->MakeBox("world", med, 500, 500, 500);
    auto *child = mgr->MakeBox("brick", med, 10, 10, 10);
    top->AddNode(child, 1, new TGeoTranslation(50, 0, 0));
    top->AddNode(child, 2, new TGeoTranslation(-50, 0, 0));
    mgr->SetTopVolume(top);
    mgr->CloseGeometry();

    nodehammer::ir::TGeoImporter imp;
    auto resultImport = imp.import(gGeoManager);
    nodehammer::ir::expanded::ImportResult result{
        nodehammer::ir::semantic::expand(resultImport.scene), std::move(resultImport.diags)};
    REQUIRE(result.scene.nodes.size() == 3);   // world + 2 placements
    REQUIRE(result.scene.logVols.size() == 2); // world LV + brick LV (deduplicated)
}

TEST_CASE("TGeoImporter: TGeoCompositeShape -> BooleanUnion", "[import][tgeo]") {
    resetManager();
    auto *mgr = new TGeoManager("bool", "bool");
    auto *mat = new TGeoMaterial("vacuum", 0, 0, 0);
    auto *med = new TGeoMedium("vacuum", 1, mat);
    auto *top = mgr->MakeBox("world", med, 500, 500, 500);

    // Constituent shapes are referenced by name from the global shape list
    new TGeoBBox("boolBoxA", 10, 10, 10);
    new TGeoBBox("boolBoxB", 5, 5, 5);
    auto *comp = new TGeoCompositeShape("boolComp", "boolBoxA + boolBoxB");
    auto *compVol = new TGeoVolume("comp_vol", comp, med);
    top->AddNode(compVol, 1);
    mgr->SetTopVolume(top);
    mgr->CloseGeometry();

    nodehammer::ir::TGeoImporter imp;
    auto resultImport = imp.import(gGeoManager);
    nodehammer::ir::expanded::ImportResult result{
        nodehammer::ir::semantic::expand(resultImport.scene), std::move(resultImport.diags)};

    bool hasBool = false;
    for (const auto &[id, s] : result.scene.shapes) {
        if (std::holds_alternative<nodehammer::ir::semantic::BooleanUnion>(s.data)) {
            hasBool = true;
            const auto &bu = std::get<nodehammer::ir::semantic::BooleanUnion>(s.data);
            REQUIRE(result.scene.shapes.contains(bu.left));
            REQUIRE(result.scene.shapes.contains(bu.right));
        }
    }
    REQUIRE(hasBool);
}

TEST_CASE("TGeoImporter: TGeoRotation -> localTransform rotation columns", "[import][tgeo]") {
    resetManager();
    auto *mgr = new TGeoManager("rotTest", "rotTest");
    auto *mat = new TGeoMaterial("vacuum", 0, 0, 0);
    auto *med = new TGeoMedium("vacuum", 1, mat);
    auto *top = mgr->MakeBox("world", med, 500, 500, 500);
    auto *child = mgr->MakeBox("rotated", med, 10, 10, 10);
    // 90° around Z (ZXZ Euler: phi=90, theta=0, psi=0)
    // local x-axis → world (0, 1, 0); local y-axis → world (-1, 0, 0)
    top->AddNode(child, 1, new TGeoRotation("rot90z", 90, 0, 0));
    mgr->SetTopVolume(top);
    mgr->CloseGeometry();

    nodehammer::ir::TGeoImporter imp;
    auto resultImport = imp.import(gGeoManager);
    nodehammer::ir::expanded::ImportResult result{
        nodehammer::ir::semantic::expand(resultImport.scene), std::move(resultImport.diags)};
    REQUIRE_FALSE(result.diags.hasErrors());

    const auto &root = result.scene.nodes.at(result.scene.rootId);
    const auto &lt = result.scene.nodes.at(root.children.front()).localTransform;

    // col 0 = local x-axis expressed in world frame: (0, 1, 0)
    REQUIRE(lt[0][0] == Catch::Approx(0.0).margin(1e-10));
    REQUIRE(lt[0][1] == Catch::Approx(1.0).margin(1e-10));
    REQUIRE(lt[0][2] == Catch::Approx(0.0).margin(1e-10));
    // col 1 = local y-axis in world frame: (-1, 0, 0)
    REQUIRE(lt[1][0] == Catch::Approx(-1.0).margin(1e-10));
    REQUIRE(lt[1][1] == Catch::Approx(0.0).margin(1e-10));
    REQUIRE(lt[1][2] == Catch::Approx(0.0).margin(1e-10));
    // col 2 = local z-axis in world frame: (0, 0, 1) — unchanged
    REQUIRE(lt[2][0] == Catch::Approx(0.0).margin(1e-10));
    REQUIRE(lt[2][1] == Catch::Approx(0.0).margin(1e-10));
    REQUIRE(lt[2][2] == Catch::Approx(1.0).margin(1e-10));
    // col 3 = translation: (0, 0, 0)
    REQUIRE(lt[3][0] == Catch::Approx(0.0).margin(1e-10));
    REQUIRE(lt[3][1] == Catch::Approx(0.0).margin(1e-10));
    REQUIRE(lt[3][2] == Catch::Approx(0.0).margin(1e-10));
}

TEST_CASE("TGeoImporter: TGeoCombiTrans -> localTransform rotation and translation",
          "[import][tgeo]") {
    resetManager();
    auto *mgr = new TGeoManager("combiTest", "combiTest");
    auto *mat = new TGeoMaterial("vacuum", 0, 0, 0);
    auto *med = new TGeoMedium("vacuum", 1, mat);
    auto *top = mgr->MakeBox("world", med, 500, 500, 500);
    auto *child = mgr->MakeBox("combi", med, 10, 10, 10);
    // 90° Z rotation + translation (50, 25, 10)
    top->AddNode(child, 1, new TGeoCombiTrans(50, 25, 10, new TGeoRotation("r", 90, 0, 0)));
    mgr->SetTopVolume(top);
    mgr->CloseGeometry();

    nodehammer::ir::TGeoImporter imp;
    auto resultImport = imp.import(gGeoManager);
    nodehammer::ir::expanded::ImportResult result{
        nodehammer::ir::semantic::expand(resultImport.scene), std::move(resultImport.diags)};
    REQUIRE_FALSE(result.diags.hasErrors());

    const auto &root = result.scene.nodes.at(result.scene.rootId);
    const auto &lt = result.scene.nodes.at(root.children.front()).localTransform;

    // Rotation columns identical to pure-rotation test
    REQUIRE(lt[0][0] == Catch::Approx(0.0).margin(1e-10));
    REQUIRE(lt[0][1] == Catch::Approx(1.0).margin(1e-10));
    REQUIRE(lt[1][0] == Catch::Approx(-1.0).margin(1e-10));
    REQUIRE(lt[1][1] == Catch::Approx(0.0).margin(1e-10));
    REQUIRE(lt[2][2] == Catch::Approx(1.0).margin(1e-10));
    // Translation column
    REQUIRE(lt[3][0] == Catch::Approx(50.0));
    REQUIRE(lt[3][1] == Catch::Approx(25.0));
    REQUIRE(lt[3][2] == Catch::Approx(10.0));
}

TEST_CASE("TGeoImporter: worldTransform composes parent rotation with child translation",
          "[import][tgeo]") {
    resetManager();
    auto *mgr = new TGeoManager("composeTest", "composeTest");
    auto *mat = new TGeoMaterial("vacuum", 0, 0, 0);
    auto *med = new TGeoMedium("vacuum", 1, mat);
    auto *top = mgr->MakeBox("world", med, 500, 500, 500);
    // mid: 90° Z rotation at origin
    auto *mid = mgr->MakeBox("mid", med, 200, 200, 200);
    top->AddNode(mid, 1, new TGeoRotation("rot90z", 90, 0, 0));
    // child: (100, 0, 0) in mid's local frame → world position (0, 100, 0)
    auto *child = mgr->MakeBox("child", med, 10, 10, 10);
    mid->AddNode(child, 1, new TGeoTranslation(100, 0, 0));
    mgr->SetTopVolume(top);
    mgr->CloseGeometry();

    nodehammer::ir::TGeoImporter imp;
    auto resultImport = imp.import(gGeoManager);
    nodehammer::ir::expanded::ImportResult result{
        nodehammer::ir::semantic::expand(resultImport.scene), std::move(resultImport.diags)};
    REQUIRE_FALSE(result.diags.hasErrors());
    REQUIRE(result.scene.nodes.size() == 3);

    const auto &root = result.scene.nodes.at(result.scene.rootId);
    const auto midId = root.children.front();
    const auto childId = result.scene.nodes.at(midId).children.front();
    const auto &wt = result.scene.nodes.at(childId).worldTransform;

    REQUIRE(wt[3][0] == Catch::Approx(0.0).margin(1e-10)); // x: 0
    REQUIRE(wt[3][1] == Catch::Approx(100.0));             // y: 100
    REQUIRE(wt[3][2] == Catch::Approx(0.0).margin(1e-10)); // z: 0
}

TEST_CASE("TGeoImporter: root worldTransform is identity", "[import][tgeo]") {
    resetManager();
    auto *mgr = new TGeoManager("identityTest", "identityTest");
    auto *mat = new TGeoMaterial("vacuum", 0, 0, 0);
    auto *med = new TGeoMedium("vacuum", 1, mat);
    auto *top = mgr->MakeBox("world", med, 100, 100, 100);
    mgr->SetTopVolume(top);
    mgr->CloseGeometry();

    nodehammer::ir::TGeoImporter imp;
    auto resultImport = imp.import(gGeoManager);
    nodehammer::ir::expanded::ImportResult result{
        nodehammer::ir::semantic::expand(resultImport.scene), std::move(resultImport.diags)};
    const auto &root = result.scene.nodes.at(result.scene.rootId);
    REQUIRE(root.worldTransform == glm::dmat4{1.0});
}

TEST_CASE("TGeoImporter: sourceSystem is tgeo", "[import][tgeo]") {
    resetManager();
    auto *mgr = new TGeoManager("provTest", "provTest");
    auto *mat = new TGeoMaterial("vacuum", 0, 0, 0);
    auto *med = new TGeoMedium("vacuum", 1, mat);
    mgr->SetTopVolume(mgr->MakeBox("world", med, 100, 100, 100));
    mgr->CloseGeometry();

    nodehammer::ir::TGeoImporter imp;
    auto resultImport = imp.import(gGeoManager);
    nodehammer::ir::expanded::ImportResult result{
        nodehammer::ir::semantic::expand(resultImport.scene), std::move(resultImport.diags)};
    const auto &root = result.scene.nodes.at(result.scene.rootId);
    REQUIRE(root.sourceSystem == "tgeo");
}

TEST_CASE("TGeoImporter: specialized boxes and tubes preserve their defining data",
          "[import][tgeo]") {
    using namespace nodehammer;
    using namespace nodehammer::ir;
    resetManager();
    new TGeoManager("shapes", "shapes");
    semantic::GeometryCatalogs catalog;
    DiagnosticList diags;
    auto read = [&](const TGeoShape &shape) {
        const auto id = dispatchTGeoShape(&shape, catalog, diags);
        return catalog.shapes.at(id).data;
    };

    TGeoTrap trap(4, 10, 45, 1, 2, 3, 5, 2, 3, 4, 6);
    TGeoGtra twisted(4, 10, 45, 7, 1, 2, 3, 5, 2, 3, 4, 6);
    double xy[]{-2, -1, -2, 1, 2, 1, 2, -1, -1, -1, -1, 1, 3, 1, 3, -1};
    TGeoArb8 arb(4, xy);
    for (TGeoArb8 *source : std::array<TGeoArb8 *, 3>{&trap, &twisted, &arb}) {
        auto shape = std::get<semantic::GenericTrapShape>(read(*source));
        REQUIRE(shape.dz == 4);
        const auto *v = source->GetVertices();
        for (std::size_t i = 0; i < 8; ++i) {
            CHECK(shape.vertices[i] == glm::dvec2(v[2 * i], v[2 * i + 1]));
        }
    }

    TGeoXtru xtru(2);
    double x[]{0, 2, 1}, y[]{0, 0, 1};
    xtru.DefinePolygon(3, x, y);
    xtru.DefineSection(0, -1);
    xtru.DefineSection(1, 2, 3, 4, 0.5);
    const auto extruded = std::get<semantic::ExtrudedShape>(read(xtru));
    REQUIRE(extruded.polygon.size() == 3);
    CHECK(extruded.sections.at(1).offset == glm::dvec2(3, 4));
    CHECK(extruded.sections.at(1).scale == 0.5);
    TGeoPara para(1, 2, 3, 30, 45, 60);
    const auto skew = std::get<semantic::ParaShape>(read(para));
    CHECK(skew.dx == 1);
    CHECK(skew.theta == Catch::Approx(std::numbers::pi / 4));
    TGeoCtub cut(1, 2, 3, 10, 55, 0.06, 0, -0.08, 0, 0.08, 0.06);
    const auto tube = std::get<semantic::CutTubeShape>(read(cut));
    CHECK(tube.tube.phiDelta == Catch::Approx(std::numbers::pi / 4));
    CHECK(tube.low.x == Catch::Approx(0.6));
    CHECK(tube.high.y == Catch::Approx(0.8));
    CHECK(diags.empty());
    TGeoEltu ellipse(1, 2, 3);
    TGeoSphere sphere(0.0, 4.0);
    CHECK(std::holds_alternative<semantic::UnknownShape>(read(ellipse)));
    CHECK(std::holds_alternative<semantic::UnknownShape>(read(sphere)));
    REQUIRE(diags.size() == 2);
}

TEST_CASE("TGeoImporter: assembly bounds and hyperboloid profiles", "[import][tgeo]") {
    using namespace nodehammer;
    using namespace nodehammer::ir;
    resetManager();
    auto *mgr = new TGeoManager("profiles", "profiles");
    auto *assembly = new TGeoVolumeAssembly("group");
    assembly->AddNode(mgr->MakeBox("child", nullptr, 1, 2, 3), 1);
    assembly->GetShape()->ComputeBBox();
    semantic::GeometryCatalogs catalog;
    DiagnosticList diags;
    const auto group = dispatchTGeoShape(assembly->GetShape(), catalog, diags);
    const auto &box = std::get<semantic::BoxShape>(catalog.shapes.at(group).data);
    CHECK(box.dx == 1);
    CHECK(box.dy == 2);
    CHECK(box.dz == 3);

    TGeoHype straight(1, 0, 2, 0, 4);
    const auto tube = dispatchTGeoShape(&straight, catalog, diags);
    CHECK(std::holds_alternative<semantic::TubeShape>(catalog.shapes.at(tube).data));
    TGeoHype curved(1, 15, 2, 30, 4);
    const auto id = dispatchTGeoShape(&curved, catalog, diags);
    const auto &profile = std::get<semantic::PconShape>(catalog.shapes.at(id).data);
    REQUIRE(profile.sections.size() >= 3);
    CHECK(profile.sections.front().z == -4);
    CHECK(profile.sections.back().z == 4);
    CHECK(profile.sections.at(profile.sections.size() / 2).z == 0);
    for (const auto &section : profile.sections) {
        const double dz = section.z * std::tan(std::numbers::pi / 12);
        CHECK(section.rMin == Catch::Approx(std::hypot(1., dz)));
        CHECK(section.rMax == Catch::Approx(std::sqrt(4 + section.z * section.z / 3)));
    }
    CHECK(diags.empty());
}

TEST_CASE("TGeoImporter: invalid parametric solids degrade before scene validation",
          "[import][tgeo]") {
    using namespace nodehammer;
    using namespace nodehammer::ir;
    resetManager();
    new TGeoManager("invalid", "invalid");
    auto check = [](const TGeoShape &source) {
        semantic::Scene scene;
        DiagnosticList diags;
        const auto id = dispatchTGeoShape(&source, scene, diags);
        REQUIRE(diags.size() == 1);
        CHECK(diags.items().front().code == codes::kWarnTgeoUnknownShape);
        CHECK(std::get<semantic::UnknownShape>(scene.shapes.at(id).data).originalType ==
              source.ClassName());
        const auto lv = scene.nextLogVolId();
        const auto material = scene.nextMaterialId();
        scene.materials[material].id = material;
        scene.logVols[lv] = {lv, "test", id, material};
        scene.root = {"test", lv, glm::dmat4{1.}};
        CHECK_NOTHROW(semantic::sceneToBytes(scene));
    };
    TGeoCtub crossing(0, 3, 1, 0, 360, 0, 0, -1, -1, 0, 1);
    check(crossing);
    TGeoXtru repeated(2);
    double x[]{0, 2, 1}, y[]{0, 0, 1};
    repeated.DefinePolygon(3, x, y);
    repeated.DefineSection(0, 1);
    repeated.DefineSection(1, 1);
    check(repeated);
}
