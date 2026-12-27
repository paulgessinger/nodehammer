#include <catch2/catch_test_macros.hpp>

#include <ir/expanded/adapt.hpp>
#include <ir/semantic/flatbuffer.hpp>
#include <ir/synthetic/semantic/importer.hpp>
#include <viewer/bag_project_fs.hpp>
#include <viewer/build_controller.hpp>
#include <viewer/calo_projection.hpp>

#include <chrono>
#include <span>
#include <string_view>
#include <thread>

using namespace nodehammer;
using namespace nodehammer::viewer;

namespace {

struct BuildHarness {
    BagProjectFs project;
    BuildController controller;
    BuildController::AngleCut cut{.enabled = true, .start_deg = 0.f, .end_deg = 90.f};
    int bases = 0;
    int cuts = 0;
    bool cut_uploaded = false;

    BuildHarness() {
        setConfig("deduplicate_shapes = true");
        setGeometry(ir::SyntheticSceneBuilder::buildSingleBox());
        controller.setRootKeys("scene.toml", "scene.nhb");
        controller.configure(nullptr,
                             {
                                 .on_base_scene_ready = [this](auto) { ++bases; },
                                 .on_cut_scene_ready =
                                     [this](auto) {
                                         ++cuts;
                                         cut_uploaded = true;
                                     },
                                 .on_project_build_starting = [this] { cut_uploaded = false; },
                             });
    }

    void setConfig(std::string_view text) {
        project.addBytes("scene.toml", std::as_bytes(std::span{text}));
    }

    void setGeometry(const ir::expanded::Scene &scene) {
        project.addBytes("scene.nhb",
                         ir::semantic::sceneToBytes(ir::semantic::fromExpanded(scene)));
    }

    void poll() { controller.poll(&project, cut, cut_uploaded); }

    // Only poll() can install a finished worker result. Stop polling as soon as
    // a job starts to edit or reset before publication, regardless of worker speed.
    void start() {
        poll();
        REQUIRE(controller.inProgress());
    }

    void settle() {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        do {
            poll();
            if (!controller.inProgress() && !controller.pendingCutRebuild()) {
                return;
            }
            std::this_thread::yield();
        } while (std::chrono::steady_clock::now() < deadline);
        FAIL("BuildController did not settle");
    }
};

} // namespace

TEST_CASE("BuildController retires archive load errors on project recovery",
          "[viewer][build_controller]") {
    BuildHarness h;
    h.controller.setRootKeys({}, {});
    h.controller.setProjectError("HTTP 404");
    h.poll();
    REQUIRE(h.controller.error() == "HTTP 404");

    SECTION("accept a loose file or rescan") { h.controller.clearError(); }
    SECTION("close the project") { h.controller.reset(); }
    SECTION("select a new config") { h.controller.setRootConfigKey("scene.toml"); }
    SECTION("select a new geometry") { h.controller.setRootGeometryKey("scene.nhb"); }
    SECTION("open a replacement project") {
        h.setConfig("[[rules]]\nmaterial = 'missing_material'");
        h.controller.setRootKeys("scene.toml", "scene.nhb");
        h.start();
        CHECK(h.controller.error().empty());
        h.settle();
        REQUIRE_FALSE(h.controller.error().empty());
        CHECK(h.controller.error() != "HTTP 404");
        h.setConfig("deduplicate_shapes = true");
        h.settle();
        CHECK(h.bases == 1);
    }
    CHECK(h.controller.error().empty());
}

TEST_CASE("BuildController restores the cut when a replacement is reverted or fails",
          "[viewer][build_controller]") {
    BuildHarness h;
    h.settle();
    REQUIRE(h.cut_uploaded);
    const auto source = h.controller.sourceScene();
    const auto hash = h.controller.geometryHash();
    REQUIRE(source);
    REQUIRE(hash != 0);

    SECTION("revert the edit before the replacement can be installed") {
        h.setConfig("deduplicate_shapes = false");
        h.start();
        REQUIRE_FALSE(h.cut_uploaded);
        h.setConfig("deduplicate_shapes = true");
        h.settle();
        CHECK(h.controller.error().empty());
    }

    SECTION("a new geometry parses but fails validation on the worker") {
        h.setGeometry(ir::SyntheticSceneBuilder::buildNestedBoxes());
        h.setConfig("[[rules]]\nmaterial = 'missing_material'");
        h.start();
        REQUIRE_FALSE(h.cut_uploaded);
        CHECK(h.controller.sourceScene() == source);
        CHECK(h.controller.geometryHash() == hash);
        h.settle();
        CHECK_FALSE(h.controller.error().empty());
    }

    CHECK(h.controller.sourceScene() == source);
    CHECK(h.controller.geometryHash() == hash);
    CHECK(h.bases == 1);
    CHECK(h.cuts == 2);
    CHECK(h.cut_uploaded);
}

TEST_CASE("Calorimeter surfaces follow successful base builds independently of the cut",
          "[viewer][build_controller]") {
    BuildHarness h;
    h.setConfig("calorimeter_volumes = ['boxLV']");
    h.settle();
    const auto projection = h.controller.caloProjection();
    REQUIRE(projection);
    CHECK(projection->distance({1., 0., 0.}) == 10.);
    h.setConfig("calorimeter_volumes = ['boxLV']\ndeduplicate_shapes = false");
    h.settle();
    CHECK(h.bases == 2);
    CHECK(h.controller.caloProjection() == projection);
    h.cut.end_deg = 130.f;
    h.controller.requestCutRebuild();
    h.settle();
    CHECK(h.controller.caloProjection() == projection);
    h.setConfig("[[rules]]\nmaterial = 'missing_material'");
    h.settle();
    CHECK_FALSE(h.controller.error().empty());
    CHECK(h.controller.caloProjection() == projection);
    h.setConfig("calorimeter_volumes = ['boxLV']");
    h.setGeometry(ir::SyntheticSceneBuilder::buildNestedBoxes());
    h.settle();
    REQUIRE(h.controller.caloProjection());
    CHECK(h.controller.caloProjection() != projection);
    CHECK_FALSE(h.controller.caloProjection()->distance({1., 0., 0.}));
    h.setConfig("deduplicate_shapes = false");
    h.settle();
    CHECK_FALSE(h.controller.caloProjection());
}

TEST_CASE("BuildController drains a job after reset without publishing it",
          "[viewer][build_controller]") {
    BuildHarness h;
    SECTION("base in flight") { h.start(); }
    SECTION("cut in flight") {
        h.cut.enabled = false;
        h.settle();
        REQUIRE(h.bases == 1);
        h.cut.enabled = true;
        h.controller.requestCutRebuild();
        h.start();
    }

    const int before = h.bases;
    h.controller.reset();
    h.settle();
    CHECK(h.bases == before);
    CHECK(h.cuts == 0);
    CHECK_FALSE(h.controller.sourceScene());
    CHECK(h.controller.geometryHash() == 0);
    CHECK(h.controller.error().empty());
}
