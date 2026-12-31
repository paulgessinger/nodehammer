#include <catch2/catch_test_macros.hpp>
#include <ir/dd4hep/semantic/importer.hpp>
#include <ir/expanded/conversion.hpp>
#include <ir/expanded/scene.hpp>
#include <ir/fb/semantic/flatbuffer.hpp>
#include <ir/fb/semantic/importer.hpp>

#include <DD4hep/Detector.h>

#include <string>
#include <unordered_set>

// Fixture paths injected at compile time from CMake
#ifndef NODEHAMMER_FIXTURES_DIR
#define NODEHAMMER_FIXTURES_DIR "fixtures"
#endif

static const std::string kSimpleBox =
    std::string{NODEHAMMER_FIXTURES_DIR} + "/dd4hep/simple_box.xml";
static const std::string kSensitiveDet =
    std::string{NODEHAMMER_FIXTURES_DIR} + "/dd4hep/sensitive_detector.xml";

// ── Tests ─────────────────────────────────────────────────────────────────────

TEST_CASE("DD4hepImporter: formatName and supportedExtensions", "[import][dd4hep]") {
    nodehammer::ir::DD4hepImporter imp;
    REQUIRE(imp.formatName() == "dd4hep");
    REQUIRE(imp.supportedExtensions().empty());
}

TEST_CASE("DD4hepImporter: simple_box.xml -> no errors, sourceSystem dd4hep", "[import][dd4hep]") {
    nodehammer::ir::DD4hepImporter imp;
    auto resultImport = imp.import(kSimpleBox);
    nodehammer::ir::expanded::ImportResult result{
        nodehammer::ir::semantic::expand(resultImport.scene), std::move(resultImport.diags)};

    REQUIRE_FALSE(result.diags.hasErrors());
    REQUIRE_FALSE(result.scene.nodes.empty());

    const auto &root = result.scene.nodes.at(result.scene.rootId);
    REQUIRE(root.sourceSystem == "dd4hep");
}

TEST_CASE("DD4hepImporter: simple_box.xml -> scene contains a BoxShape", "[import][dd4hep]") {
    nodehammer::ir::DD4hepImporter imp;
    auto resultImport = imp.import(kSimpleBox);
    nodehammer::ir::expanded::ImportResult result{
        nodehammer::ir::semantic::expand(resultImport.scene), std::move(resultImport.diags)};

    bool hasBox = false;
    for (const auto &[id, s] : result.scene.shapes) {
        if (std::holds_alternative<nodehammer::ir::semantic::BoxShape>(s.data)) {
            hasBox = true;
            break;
        }
    }
    REQUIRE(hasBox);
}

TEST_CASE("DD4hepImporter: simple_box.xml -> subdetector tag propagated", "[import][dd4hep]") {
    nodehammer::ir::DD4hepImporter imp;
    auto resultImport = imp.import(kSimpleBox);
    nodehammer::ir::expanded::ImportResult result{
        nodehammer::ir::semantic::expand(resultImport.scene), std::move(resultImport.diags)};

    // At least one node should carry the "subdetector" tag
    bool hasTag = false;
    for (const auto &[id, node] : result.scene.nodes) {
        if (node.tags.count("subdetector")) {
            hasTag = true;
            break;
        }
    }
    REQUIRE(hasTag);
}

TEST_CASE("DD4hepImporter: sensitive_detector.xml -> sensitive tag set", "[import][dd4hep]") {
    nodehammer::ir::DD4hepImporter imp;
    auto resultImport = imp.import(kSensitiveDet);
    REQUIRE(resultImport.scene.detector);
    CHECK(resultImport.scene.detector->readouts.at("TrackerHits").size() == 1);
    nodehammer::ir::expanded::ImportResult result{
        nodehammer::ir::semantic::expand(resultImport.scene), std::move(resultImport.diags)};

    REQUIRE_FALSE(result.diags.hasErrors());

    bool hasSensitive = false;
    for (const auto &[id, node] : result.scene.nodes) {
        auto it = node.tags.find("sensitive");
        if (it != node.tags.end() && it->second == "true") {
            hasSensitive = true;
            break;
        }
    }
    REQUIRE(hasSensitive);
}

TEST_CASE("DD4hepImporter: all nodes reachable from root via BFS", "[import][dd4hep]") {
    nodehammer::ir::DD4hepImporter imp;
    auto resultImport = imp.import(kSimpleBox);
    nodehammer::ir::expanded::ImportResult result{
        nodehammer::ir::semantic::expand(resultImport.scene), std::move(resultImport.diags)};

    std::unordered_set<nodehammer::ir::expanded::NodeId> visited;
    result.scene.visitBFS([&](const auto &node) { visited.insert(node.id); });
    REQUIRE(visited.size() == result.scene.nodes.size());
}

TEST_CASE("DD4hepImporter: import(Detector&) matches import(path) for simple_box.xml",
          "[import][dd4hep]") {
    nodehammer::ir::DD4hepImporter imp;
    auto byPathImport = imp.import(kSimpleBox);
    nodehammer::ir::expanded::ImportResult byPath{
        nodehammer::ir::semantic::expand(byPathImport.scene), std::move(byPathImport.diags)};

    // The in-memory entry point: a Detector the caller already built, handed by
    // reference. fromCompact is still how it got built — DD4hep offers no
    // cheaper way to construct one — but the importer never touches the path
    // after this point, only the live Detector.
    auto detector = dd4hep::Detector::make_unique("");
    detector->fromCompact(kSimpleBox);
    auto byDetectorImport = imp.import(*detector);
    nodehammer::ir::expanded::ImportResult byDetector{
        nodehammer::ir::semantic::expand(byDetectorImport.scene),
        std::move(byDetectorImport.diags)};

    REQUIRE_FALSE(byDetector.diags.hasErrors());
    REQUIRE(byDetector.scene.nodes.size() == byPath.scene.nodes.size());
    REQUIRE(byDetector.scene.logVols.size() == byPath.scene.logVols.size());
    REQUIRE(byDetector.scene.shapes.size() == byPath.scene.shapes.size());
    REQUIRE(byDetector.scene.materials.size() == byPath.scene.materials.size());

    const auto &root = byDetector.scene.nodes.at(byDetector.scene.rootId);
    REQUIRE(root.sourceSystem == "dd4hep");
}

TEST_CASE("DD4hep selection paths agree with NHB readback", "[import][dd4hep]") {
    auto direct = nodehammer::ir::DD4hepImporter{}.import(kSimpleBox);
    const auto bytes = nodehammer::ir::semanticSceneToBytes(direct.scene);
    const auto readback = nodehammer::ir::FlatBufferImporter::importFromBytes("box.nhb", bytes);
    std::unordered_set<std::string> directPaths, readbackPaths;
    for (const auto &[id, node] : nodehammer::ir::semantic::expand(direct.scene).nodes) {
        directPaths.insert(node.originalPath);
    }
    for (const auto &[id, node] : nodehammer::ir::semantic::expand(readback.scene).nodes) {
        readbackPaths.insert(node.originalPath);
    }
    REQUIRE(directPaths.contains("/world"));
    REQUIRE(directPaths == readbackPaths);
}
