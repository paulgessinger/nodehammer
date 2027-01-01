#include <ir/expanded/adapt.hpp>
#include <ir/expanded/conversion.hpp>
// Unit coverage for BuildPipeline — the core primitive that unifies the four
// hand-copied `prep → wedge → tessellate` build sequences (native worker,
// web-cooperative, web-worker, synchronous). Because BuildPipeline lives in
// nodehammer_lib with no viewer/GPU deps, the whole state machine is testable
// here on native and under wasm/node.
//
// The tests lock the invariants the four backends used to enforce only by
// discipline: drive-to-completion parity with the one-shot TessellationPass,
// wedge parity with the pre-refactor synchronous path, budget slicing yielding
// an identical scene, phase/counter progression, error propagation, and clean
// handling of a degenerate/absent wedge.

#include <catch2/catch_test_macros.hpp>

#include <diagnostic_codes.hpp>
#include <ir/fb/render/flatbuffer.hpp>
#include <ir/synthetic/semantic/importer.hpp>
#include <scene_build.hpp>
#include <tessellation/build_pipeline.hpp>
#include <tessellation/tessellation_pass.hpp>
#include <tessellation/wedge_cut.hpp>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <vector>

using namespace nodehammer;
using namespace nodehammer::ir;
using namespace nodehammer::pipeline;
using namespace nodehammer::tessellation;
using namespace nodehammer::config;

namespace {

constexpr std::uint64_t kSpin = std::numeric_limits<std::uint64_t>::max();

// A structural fingerprint of a render::Scene that is stable under different
// render::NodeId/MeshAssetId allocation order but captures node topology, mesh
// geometry, and the node→mesh mapping — enough to assert two scenes are "the
// same build".
struct SceneFingerprint {
    std::size_t nodeCount{};
    std::size_t meshCount{};
    std::size_t materialCount{};
    std::size_t totalVertices{};
    std::size_t totalIndices{};
    // Sorted (vertexCount, indexCount) per mesh asset — order-independent.
    std::vector<std::pair<std::size_t, std::size_t>> meshShapes;
    // semanticNodeId → number of mesh bindings on the render node it produced.
    std::map<std::uint64_t, std::size_t> bindingsBySemanticNode;

    bool operator==(const SceneFingerprint &) const = default;
};

SceneFingerprint fingerprint(const ir::render::Scene &sc) {
    SceneFingerprint fp;
    fp.nodeCount = sc.nodes.size();
    fp.meshCount = sc.meshAssets.size();
    fp.materialCount = sc.materials.size();
    for (const auto &[id, mesh] : sc.meshAssets) {
        fp.totalVertices += mesh.vertices.size();
        fp.totalIndices += mesh.indices.size();
        fp.meshShapes.emplace_back(mesh.vertices.size(), mesh.indices.size());
    }
    std::sort(fp.meshShapes.begin(), fp.meshShapes.end());
    for (const auto &[id, node] : sc.nodes) {
        fp.bindingsBySemanticNode[node.semanticNodeId.value] = node.meshBindings.size();
    }
    return fp;
}

std::shared_ptr<const NHConfig> emptyConfig() { return std::make_shared<const NHConfig>(); }

// The pre-refactor synchronous reference: prep (with an inline wedge, matching
// the old buildSceneFromPaths / convert ordering) then a one-shot lower().
ir::render::Scene referenceBuild(const ir::expanded::Scene &scene,
                                 std::optional<WedgeCutParams> wedge) {
    ScenePrepResult prep =
        prepareSceneForTessellationFromInputs(NHConfig{}, ir::semantic::fromExpanded(scene));
    auto physical = ir::semantic::expand(prep.scene);
    if (wedge) {
        (void)applyWedgeCut(physical, *wedge);
    }
    TessellationPass pass{prep.config};
    TessellationPassResult tess = pass.lower(physical);
    REQUIRE_FALSE(tess.diags.hasErrors());
    return std::move(tess.scene);
}

// Drive a fresh pipeline to completion with the given per-slice budget.
SceneBuildResult drivePipeline(const ir::expanded::Scene &scene,
                               std::optional<WedgeCutParams> wedge, std::uint64_t budget) {
    BuildPipeline pipe;
    pipe.start(emptyConfig(),
               std::make_shared<const ir::semantic::Scene>(ir::semantic::fromExpanded(scene)),
               wedge);
    while (!pipe.advance(budget)) {
    }
    return pipe.take();
}

} // namespace

TEST_CASE("BuildPipeline: drive-to-completion parity with one-shot lower", "[build_pipeline]") {
    const ir::expanded::Scene scene = SyntheticSceneBuilder::buildNestedBoxes();

    SceneBuildResult built = drivePipeline(scene, std::nullopt, kSpin);
    REQUIRE_FALSE(built.diags.hasErrors());
    REQUIRE(built.scene != nullptr);

    const ir::render::Scene reference = referenceBuild(scene, std::nullopt);
    REQUIRE(fingerprint(*built.scene) == fingerprint(reference));
}

TEST_CASE("BuildPipeline: wedge parity with the pre-refactor synchronous path",
          "[build_pipeline]") {
    const ir::expanded::Scene scene = SyntheticSceneBuilder::buildNestedBoxes();
    const WedgeCutParams wedge{.startDeg = 0.0, .endDeg = 90.0, .margin = 2.0};

    SceneBuildResult built = drivePipeline(scene, wedge, kSpin);
    REQUIRE_FALSE(built.diags.hasErrors());
    REQUIRE(built.scene != nullptr);

    // Reference applies the wedge inline in prep; the pipeline defers it to a
    // WedgeCutJob. wedge_cut.hpp documents applyWedgeCut as a thin shim over
    // WedgeCutJob, so the geometry must match.
    const ir::render::Scene reference = referenceBuild(scene, wedge);
    REQUIRE(fingerprint(*built.scene) == fingerprint(reference));
    for (const auto &[id, node] : built.scene->nodes) {
        CHECK(node.sourceOrdinal == node.semanticNodeId.value - 1);
    }
}

TEST_CASE("BuildPipeline: budget slicing yields an identical scene", "[build_pipeline]") {
    const ir::expanded::Scene scene = SyntheticSceneBuilder::buildNestedBoxes();

    // A tiny budget forces many advance() iterations.
    BuildPipeline pipe;
    pipe.start(emptyConfig(),
               std::make_shared<const ir::semantic::Scene>(ir::semantic::fromExpanded(scene)),
               std::nullopt);
    int falses = 0;
    while (!pipe.advance(1 /* ns */)) {
        ++falses;
        REQUIRE(falses < 100000); // guard against a stuck machine
    }
    SceneBuildResult sliced = pipe.take();
    REQUIRE_FALSE(sliced.diags.hasErrors());
    REQUIRE(sliced.scene != nullptr);

    // At minimum: the Queued→Preparing burn plus the Preparing slice → ≥ 2
    // false returns before completion.
    REQUIRE(falses >= 2);

    const ir::render::Scene reference = referenceBuild(scene, std::nullopt);
    REQUIRE(fingerprint(*sliced.scene) == fingerprint(reference));
}

TEST_CASE("BuildPipeline: phase and counter progression", "[build_pipeline]") {
    const ir::expanded::Scene scene = SyntheticSceneBuilder::buildNestedBoxes();
    const WedgeCutParams wedge{.startDeg = 0.0, .endDeg = 90.0, .margin = 2.0};

    BuildPipeline pipe;
    REQUIRE(pipe.phase() == BuildPipeline::Phase::Idle);
    pipe.start(emptyConfig(),
               std::make_shared<const ir::semantic::Scene>(ir::semantic::fromExpanded(scene)),
               wedge);
    REQUIRE(pipe.phase() == BuildPipeline::Phase::Queued);

    // Counters are 0 before their phases run.
    REQUIRE(pipe.wedgeCutProcessed() == 0);
    REQUIRE(pipe.tessellationProcessed() == 0);

    std::vector<BuildPipeline::Phase> seen;
    seen.push_back(pipe.phase());
    // Tiny budget so we observe each intermediate phase.
    while (!pipe.advance(1)) {
        if (seen.empty() || seen.back() != pipe.phase()) {
            seen.push_back(pipe.phase());
        }
    }
    seen.push_back(pipe.phase());

    // Every phase in canonical order appears, monotonically.
    const std::vector<BuildPipeline::Phase> expected{
        BuildPipeline::Phase::Queued,
        BuildPipeline::Phase::Preparing,
        BuildPipeline::Phase::PreparingCut,
        BuildPipeline::Phase::Bounds,
        BuildPipeline::Phase::Cutting,
        BuildPipeline::Phase::Pruning,
        BuildPipeline::Phase::PreparingTessellation,
        BuildPipeline::Phase::Tessellating,
        BuildPipeline::Phase::Finalizing,
        BuildPipeline::Phase::Done,
    };
    // Filter `seen` down to first-occurrence order and compare.
    std::vector<BuildPipeline::Phase> firsts;
    for (auto p : seen) {
        if (firsts.empty() || firsts.back() != p) {
            firsts.push_back(p);
        }
    }
    // `firsts` must be a subsequence of the canonical order, not necessarily
    // equal to it: WedgeCutJob/TessellationJob only sample the clock every
    // kClockCheckStride items (coarse-worker-clock guard), so a phase whose
    // total work is smaller than that stride can run to completion inside a
    // single advance() call and never surface as its own observed state.
    auto expected_it = expected.begin();
    for (auto p : firsts) {
        expected_it = std::find(expected_it, expected.end(), p);
        REQUIRE(expected_it != expected.end());
        ++expected_it;
    }

    // Each processed reached its total.
    REQUIRE(pipe.wedgeCutTotal() > 0);
    REQUIRE(pipe.wedgeCutProcessed() == pipe.wedgeCutTotal());
    REQUIRE(pipe.tessellationTotal() > 0);
    REQUIRE(pipe.tessellationProcessed() == pipe.tessellationTotal());

    SceneBuildResult r = pipe.take();
    REQUIRE(r.scene != nullptr);
    REQUIRE(pipe.phase() == BuildPipeline::Phase::Idle); // take() resets
}

TEST_CASE("BuildPipeline: a fatal prep failure arrives as a value", "[build_pipeline]") {
    // A rule referencing an undefined material fails ConfigValidator, so prep
    // throws — and the pipeline is driven from a frame loop with no call to
    // unwind, so the exception lands in `failure` instead (docs/error-model.md).
    ir::expanded::Scene scene = SyntheticSceneBuilder::buildSingleBox();
    NHConfig cfg;
    Rule rule;
    rule.material = "does_not_exist";
    cfg.rules.push_back(std::move(rule));

    BuildPipeline pipe;
    pipe.start(std::make_shared<const NHConfig>(std::move(cfg)),
               std::make_shared<const ir::semantic::Scene>(ir::semantic::fromExpanded(scene)),
               std::nullopt);
    while (!pipe.advance(kSpin)) {
    }
    SceneBuildResult r = pipe.take();
    REQUIRE(r.failure.has_value());
    REQUIRE(r.scene == nullptr);
    REQUIRE(r.failure->code() == nodehammer::codes::kErrUndefinedMaterialRef);
    // The two channels stay apart: what could not be done is in `failure`, and
    // the diagnostics are what was observed on the way there.
    REQUIRE(nodehammer::hasErrors(r.failure->observed()));
}

TEST_CASE("BuildPipeline: rendering simplifications leave detector ordinals on the source",
          "[build_pipeline]") {
    auto source = std::make_shared<semantic::Scene>(
        semantic::fromExpanded(SyntheticSceneBuilder::buildNestedBoxes()));
    source->detector.emplace().readouts["inner"] = {{42, 1}};
    NHConfig cfg;
    SECTION("selection") {
        cfg.selection.push_back(
            {SelectionAction::DropIf, {}, PredicateExpr{NameGlobPredicate{"inner"}}});
    }
    SECTION("convex hull") {
        Rule rule;
        rule.geometry = Rule::Geometry{"convex_hull", std::nullopt};
        cfg.rules.push_back(rule);
    }
    const auto prep = prepareSceneForTessellationFromInputs(cfg, *source);
    CHECK(prep.scene.validate() == 1);
    CHECK_FALSE(prep.scene.detector);
    CHECK(std::ranges::none_of(
        prep.diags, [](const auto &d) { return d.code == codes::kWarnDetectorCatalogDropped; }));
    BuildPipeline pipe;
    pipe.start(std::make_shared<const NHConfig>(cfg), source);
    while (!pipe.advance(kSpin)) {
    }
    const auto result = pipe.take();
    CHECK_FALSE(result.failure);
    REQUIRE(result.scene);
    CHECK(source->validate() == 2);
    REQUIRE(source->detector);
    CHECK(source->detector->readouts.at("inner").front().ordinal == 1);
}

TEST_CASE("BuildPipeline: picking uses original placements across selection and merges",
          "[build_pipeline]") {
    using namespace ir::semantic;
    auto source = std::make_shared<semantic::Scene>();
    source->shapes.emplace(ShapeId{1}, Shape{ShapeId{1}, BoxShape{1, 2, 3}});
    source->materials.emplace(MaterialId{1}, SourceMaterial{MaterialId{1}, "Silicon", {}, 2.3});
    for (std::uint64_t id = 1; id <= 3; ++id) {
        source->logVols.emplace(LogVolId{id},
                                LogicalVolume{LogVolId{id}, "same", ShapeId{1}, MaterialId{1}});
    }
    source->root = {"world", LogVolId{1}};
    auto &children = source->logVols.at(LogVolId{1}).daughters;
    // Drop more than a full mask word, then reuse the same prototype,
    // names and transforms twice. Only occurrence order distinguishes them.
    children.resize(130, DaughterPlacement{"drop", LogVolId{3}});
    children.push_back({"module", LogVolId{2}});
    children.push_back({"module", LogVolId{2}});
    children.push_back({"last", LogVolId{3}});
    source->logVols.at(LogVolId{2}).daughters = {
        {"sensor", LogVolId{3}}, {"skip", LogVolId{3}}, {"sensor", LogVolId{3}}};
    source->reseedIdCounters();
    REQUIRE(source->validate() == 140);

    NHConfig cfg;
    cfg.selection.push_back(
        {SelectionAction::DropIf, {}, PredicateExpr{NameGlobPredicate{"drop"}}});
    auto &skip = cfg.rules.emplace_back();
    skip.match = PredicateExpr{NameGlobPredicate{"skip"}};
    skip.tessellation.emplace().skipGeometry = true;
    auto &module = cfg.rules.emplace_back();
    module.match = PredicateExpr{NameGlobPredicate{"module"}};
    std::set<std::uint64_t> expected{0, 131, 135, 139};
    bool merged = false;
    SECTION("merged prototypes carry their own contributing sensors") {
        module.tessellation.emplace().mergeDescendants = true;
        merged = true;
    }
    SECTION("a hull retains its owner and shifts only later siblings") {
        module.geometry = Rule::Geometry{"convex_hull", std::nullopt};
    }
    SECTION("hoisted children still map to their original source paths") {
        cfg.hoistOrphans = true;
        cfg.selection.push_back({SelectionAction::DropIf, {}, *module.match});
        cfg.rules.pop_back();
        expected = {0, 132, 133, 134, 136, 137, 138, 139};
    }
    BuildPipeline pipe;
    pipe.start(std::make_shared<const NHConfig>(cfg), source);
    while (!pipe.advance(kSpin)) {
    }
    CHECK(pipe.tessellationTotal() == pipe.tessellationProcessed());
    const auto result = pipe.take();
    REQUIRE_FALSE(result.failure);
    REQUIRE(result.scene);
    for (const auto &[id, node] : result.scene->nodes) {
        REQUIRE(node.sourceOrdinal);
        const auto ordinal = *node.sourceOrdinal;
        CHECK(expected.erase(ordinal) == 1);
        CHECK(node.mergedDescendants == (node.name == "module"));
        if (merged && node.name == "module") {
            const std::vector<std::uint64_t> contributors{ordinal + 1, ordinal + 3};
            CHECK(node.mergedOrdinals == contributors);
        } else {
            CHECK(node.mergedOrdinals.empty());
        }
    }
    CHECK(expected.empty());
}

TEST_CASE("BuildPipeline: repeated wedges use the uncut selection and original ordinals",
          "[build_pipeline]") {
    using namespace ir::semantic;
    auto source = std::make_shared<semantic::Scene>();
    source->materials.emplace(MaterialId{1}, SourceMaterial{MaterialId{1}, "tube", {}, 1.});
    source->shapes.emplace(ShapeId{1}, Shape{ShapeId{1}, BoxShape{20, 20, 20}});
    source->shapes.emplace(ShapeId{2}, Shape{ShapeId{2}, TubeShape{0, 1, 5}});
    source->logVols.emplace(LogVolId{1},
                            LogicalVolume{LogVolId{1}, "world", ShapeId{1}, MaterialId{1}});
    source->logVols.emplace(LogVolId{2},
                            LogicalVolume{LogVolId{2}, "tube", ShapeId{2}, MaterialId{1}});
    source->root = {"world", LogVolId{1}};
    auto &children = source->logVols.at(LogVolId{1}).daughters;
    children.push_back({"drop", LogVolId{2}});
    for (double y : {-5., 0., 5.}) {
        glm::dmat4 placement{1.};
        placement[3] = {5., y, 0., 1.};
        children.push_back({"tube", LogVolId{2}, placement});
    }
    source->reseedIdCounters();
    auto cfg = std::make_shared<NHConfig>();
    cfg->selection.push_back(
        {SelectionAction::DropIf, {}, PredicateExpr{NameGlobPredicate{"drop"}}});
    const auto inputs = std::make_shared<BuildInputs>(cfg, source);
    auto build = [](const std::shared_ptr<BuildInputs> &in, std::optional<WedgeCutParams> cut) {
        BuildPipeline pipe;
        pipe.start(in, cut);
        while (!pipe.advance(1)) {
        }
        CHECK(pipe.tessellationTotal() == pipe.tessellationProcessed());
        auto result = pipe.take();
        REQUIRE_FALSE(result.failure);
        REQUIRE(result.scene);
        return result;
    };
    REQUIRE(build(inputs, std::nullopt).scene->nodes.size() == 4);
    for (const WedgeCutParams cut :
         {WedgeCutParams{0, 90}, WedgeCutParams{270, 0}, WedgeCutParams{0, 90}}) {
        const auto cached = build(inputs, cut);
        const auto fresh = build(std::make_shared<BuildInputs>(cfg, source), cut);
        CHECK(renderSceneToBytes(*cached.scene) == renderSceneToBytes(*fresh.scene));
        CHECK(cached.diags.size() == fresh.diags.size());
        std::set<std::uint64_t> ordinals;
        for (const auto &[id, node] : cached.scene->nodes) {
            REQUIRE(node.sourceOrdinal);
            ordinals.insert(*node.sourceOrdinal);
        }
        const std::set<std::uint64_t> expected{0, 3, cut.startDeg == 0 ? 2u : 4u};
        CHECK(ordinals == expected);
    }
    CHECK(source->shapes.size() == 2);
    CHECK(source->validate() == 5);
}

TEST_CASE("BuildPipeline: standard validation exceptions become worker failures",
          "[build_pipeline]") {
    auto source = semantic::fromExpanded(SyntheticSceneBuilder::buildSingleBox());
    source.root.logVolId = semantic::LogVolId{999};
    NHConfig cfg;
    cfg.deduplicateShapes = false;
    SECTION("during selection") { cfg.selection.emplace_back(); }
    SECTION("during tessellation initialization") {}
    BuildPipeline pipe;
    pipe.start(std::make_shared<const NHConfig>(cfg),
               std::make_shared<const semantic::Scene>(std::move(source)));
    while (!pipe.advance(kSpin)) {
    }
    CHECK(pipe.phase() == BuildPipeline::Phase::Done);
    const auto result = pipe.take();
    CHECK_FALSE(result.scene);
    REQUIRE(result.failure);
    CHECK(result.failure->code() == codes::kFatalComputeWorker);
    CHECK(std::string_view{result.failure->what()}.find("root volume missing") !=
          std::string_view::npos);
}

TEST_CASE("BuildPipeline: degenerate and absent wedge skip Cutting", "[build_pipeline]") {
    const ir::expanded::Scene scene = SyntheticSceneBuilder::buildNestedBoxes();
    const ir::render::Scene reference = referenceBuild(scene, std::nullopt);

    SECTION("absent wedge") {
        SceneBuildResult r = drivePipeline(scene, std::nullopt, kSpin);
        REQUIRE(r.scene != nullptr);
        REQUIRE(fingerprint(*r.scene) == fingerprint(reference));
    }

    SECTION("degenerate ~0deg sector") {
        // A ≈0° removed sector is a no-op cut: the scene tessellates unchanged.
        const WedgeCutParams wedge{.startDeg = 0.0, .endDeg = 0.0, .margin = 2.0};
        SceneBuildResult r = drivePipeline(scene, wedge, kSpin);
        REQUIRE(r.scene != nullptr);
        REQUIRE(fingerprint(*r.scene) == fingerprint(reference));
    }
}

TEST_CASE("BuildPipeline: preparation stages yield before expensive job initialization",
          "[build_pipeline]") {
    const auto scene = std::make_shared<const ir::semantic::Scene>(
        ir::semantic::fromExpanded(SyntheticSceneBuilder::buildNestedBoxes()));
    BuildPipeline pipe;
    SECTION("tessellation") {
        pipe.start(emptyConfig(), scene);
        REQUIRE_FALSE(pipe.advance(kSpin));
        REQUIRE(pipe.phase() == BuildPipeline::Phase::Preparing);
        REQUIRE_FALSE(pipe.advance(kSpin));
        REQUIRE(pipe.phase() == BuildPipeline::Phase::PreparingTessellation);
        REQUIRE(pipe.tessellationTotal() == 0);
        REQUIRE_FALSE(pipe.advance(kSpin));
        REQUIRE(pipe.phase() == BuildPipeline::Phase::Tessellating);
        REQUIRE(pipe.tessellationTotal() > 0);
        REQUIRE(pipe.tessellationProcessed() == 0);
    }
    SECTION("cut bounds") {
        pipe.start(emptyConfig(), scene, WedgeCutParams{.startDeg = 0, .endDeg = 90});
        REQUIRE_FALSE(pipe.advance(kSpin));
        REQUIRE_FALSE(pipe.advance(kSpin));
        REQUIRE(pipe.phase() == BuildPipeline::Phase::PreparingCut);
        REQUIRE(pipe.wedgeCutTotal() == 0);
        REQUIRE_FALSE(pipe.advance(kSpin));
        REQUIRE(pipe.phase() == BuildPipeline::Phase::Bounds);
        REQUIRE(pipe.wedgeCutTotal() > 0);
        REQUIRE(pipe.wedgeCutProcessed() == 0);
        REQUIRE_FALSE(pipe.advance(kSpin));
        REQUIRE(pipe.phase() == BuildPipeline::Phase::Cutting);
        REQUIRE(pipe.wedgeCutProcessed() == 0);
        REQUIRE_FALSE(pipe.advance(kSpin));
        REQUIRE(pipe.phase() == BuildPipeline::Phase::Pruning);
        REQUIRE(pipe.wedgeCutProcessed() == pipe.wedgeCutTotal());
    }
    while (!pipe.advance(kSpin)) {
    }
    REQUIRE(pipe.take().scene != nullptr);
}

TEST_CASE("BuildPipeline: reflected frames preserve positions and outward winding",
          "[build_pipeline][reflection]") {
    auto input = SyntheticSceneBuilder::buildNestedBoxes();
    auto &root = input.nodes.at(input.rootId);
    auto &child = input.nodes.at(root.children.front());
    root.localTransform[2].z = -1;
    child.localTransform[2].z = -1;
    SECTION("only the mirrored instance uses the parent mesh") {}
    SECTION("the unreflected child also uses the original mesh") {
        input.logVols.at(child.logVolId).shapeId = input.logVols.at(root.logVolId).shapeId;
    }
    input.computeWorldTransforms();
    const auto built = drivePipeline(input, std::nullopt, kSpin);
    REQUIRE(built.scene);
    const auto &scene = *built.scene;
    const auto &parent = scene.nodes.at(scene.rootId);
    const auto &inner = scene.nodes.at(parent.children.front());
    std::set<render::MeshAssetId> used;
    for (const auto &[id, node] : scene.nodes) {
        for (const auto &binding : node.meshBindings) {
            used.insert(binding.meshId);
        }
        for (const auto &binding : node.lodProxyBindings) {
            used.insert(binding.meshId);
        }
    }
    CHECK(used.size() == 2);
    CHECK(used.size() == scene.meshAssets.size());
    CHECK(inner.worldTransform[3].z == -100.f);
    CHECK(parent.worldTransform * inner.localTransform == inner.worldTransform);
    for (const auto &[id, node] : scene.nodes) {
        CHECK(glm::determinant(glm::mat3(node.worldTransform)) > 0);
        REQUIRE_FALSE(node.meshBindings.empty());
        const auto &mesh = scene.meshAssets.at(node.meshBindings.front().meshId);
        for (std::size_t i = 0; i < mesh.indices.size(); i += 3) {
            const auto &a = mesh.vertices.at(mesh.indices.at(i));
            const auto &b = mesh.vertices.at(mesh.indices.at(i + 1));
            const auto &c = mesh.vertices.at(mesh.indices.at(i + 2));
            CHECK(glm::dot(glm::cross(b.position - a.position, c.position - a.position), a.normal) >
                  0);
        }
    }
}
