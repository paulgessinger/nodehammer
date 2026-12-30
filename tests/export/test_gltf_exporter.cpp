#include <catch2/catch_approx.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <nlohmann/json.hpp>
#include <tiny_gltf_v3.h>

#include <config/config_ast.hpp>
#include <detail/file_io.hpp>
#include <ir/gltf/render/exporter.hpp>
#include <ir/obj/render/exporter.hpp>
#include <ir/synthetic/semantic/importer.hpp>
#include <tessellation/tessellation_pass.hpp>

#include <filesystem>
#include <fstream>
#include <span>
#include <string_view>
#include <utility>

namespace {

// Build a render::Scene from a synthetic single-box scene with a default config.
nodehammer::ir::render::Scene buildBoxRenderScene() {
    nodehammer::ir::expanded::Scene semScene =
        nodehammer::ir::SyntheticSceneBuilder::buildSingleBox();
    nodehammer::config::NHConfig cfg;
    nodehammer::tessellation::TessellationPass pass{cfg};
    return pass.lower(semScene).scene;
}

// Unique temp path to avoid test collisions.
std::filesystem::path tmpPath(const std::string &name) {
    return std::filesystem::temp_directory_path() / ("nh_test_" + name);
}

tinygltf3::Model readGlb(const std::filesystem::path &path) {
    // TinyGLTF's filesystem support is optional. Parse the emitted bytes directly.
    const auto bytes = nodehammer::detail::file_io::readFile(path);
    tinygltf3::Model model;
    tinygltf3::ErrorStack errors;
    tg3_parse_options options;
    tg3_parse_options_init(&options);
    options.strictness = TG3_STRICT;
    options.store_original_json = 1;
    const auto result =
        tg3_parse_glb(model.get(), errors.get(), reinterpret_cast<const uint8_t *>(bytes.data()),
                      bytes.size(), nullptr, 0, &options);
    for (uint32_t i = 0; i < errors.count(); ++i) {
        UNSCOPED_INFO(errors.entry(i)->message);
    }
    REQUIRE(result == TG3_OK);
    REQUIRE_FALSE(errors.has_error());
    return model;
}

nlohmann::json metadata(tg3_str json) {
    REQUIRE(json.data != nullptr);
    return nlohmann::json::parse(std::string_view{json.data, json.len});
}

} // namespace

TEST_CASE("GltfExporter: single box -> GLB magic bytes", "[export][gltf]") {
    const auto out = tmpPath("box.glb");

    nodehammer::ir::GltfExporter exp;
    nodehammer::ir::ExportConfig cfg;
    cfg.format = nodehammer::ir::ExportConfig::Format::GLB;

    exp.write(buildBoxRenderScene(), out, cfg);
    REQUIRE(std::filesystem::exists(out));

    // GLB magic = "glTF" = 0x46546C67 (little-endian)
    {
        std::ifstream f{out, std::ios::binary};
        uint32_t magic{};
        f.read(reinterpret_cast<char *>(&magic), 4);
        CHECK(magic == 0x46546C67u);
    }

    std::filesystem::remove(out);
}

TEST_CASE("GltfExporter: single box -> node/mesh/material counts", "[export][gltf]") {
    const auto out = tmpPath("box_counts.glb");
    const auto scene = buildBoxRenderScene();

    nodehammer::ir::GltfExporter exp;
    nodehammer::ir::ExportConfig cfg;
    cfg.format = nodehammer::ir::ExportConfig::Format::GLB;
    (void)exp.write(scene, out, cfg);

    const auto model = readGlb(out);
    CHECK(model->nodes_count == scene.nodes.size());
    CHECK(model->materials_count == scene.materials.size());
    REQUIRE(model->meshes_count == 1);
    REQUIRE(model->meshes[0].primitives_count == 1);
    const auto &primitive = model->meshes[0].primitives[0];
    CHECK(primitive.material == 0);
    CHECK(primitive.indices >= 0);
    CHECK(primitive.attributes_count == 2);
    REQUIRE(model->buffers_count == 1);
    CHECK(model->buffers[0].data.count > 0);
    CHECK(model->buffers[0].uri.len == 0);

    std::filesystem::remove(out);
}

TEST_CASE("GltfExporter: accessor byte offsets are 4-byte aligned", "[export][gltf]") {
    const auto out = tmpPath("box_align.glb");

    nodehammer::ir::GltfExporter exp;
    nodehammer::ir::ExportConfig cfg;
    cfg.format = nodehammer::ir::ExportConfig::Format::GLB;
    (void)exp.write(buildBoxRenderScene(), out, cfg);

    const auto model = readGlb(out);
    REQUIRE(model->accessors_count == 3);
    for (const auto &acc : std::span{model->accessors, model->accessors_count}) {
        REQUIRE(acc.buffer_view >= 0);
        REQUIRE(std::cmp_less(acc.buffer_view, model->buffer_views_count));
        const auto &view = model->buffer_views[acc.buffer_view];
        CHECK((view.byte_offset + acc.byte_offset) % 4 == 0);
    }

    std::filesystem::remove(out);
}

TEST_CASE("GltfExporter: PBR material round-trip", "[export][gltf]") {
    const auto out = tmpPath("box_mat.glb");

    // Build scene with a specific material colour
    nodehammer::ir::expanded::Scene semScene =
        nodehammer::ir::SyntheticSceneBuilder::buildSingleBox();
    nodehammer::config::NHConfig cfg;
    nodehammer::config::MaterialDef md;
    md.name = "red";
    md.baseColor = {1.0f, 0.0f, 0.0f, 1.0f};
    md.metallic = 0.2f;
    md.roughness = 0.8f;
    md.ior = 1.5f;
    md.specularColor = nodehammer::config::Color{0.25f, 0.5f, 0.75f, 1.0f};
    cfg.materials.push_back(md);
    nodehammer::config::Rule mr;
    mr.material = "red";
    cfg.rules.push_back(mr);

    nodehammer::tessellation::TessellationPass pass{cfg};
    const auto renderScene = pass.lower(semScene).scene;

    nodehammer::ir::GltfExporter exp;
    nodehammer::ir::ExportConfig ecfg;
    ecfg.format = nodehammer::ir::ExportConfig::Format::GLB;
    (void)exp.write(renderScene, out, ecfg);

    const auto model = readGlb(out);
    REQUIRE(model->materials_count > 0);
    const auto &material = model->materials[0];
    const auto &pbr = material.pbr_metallic_roughness;
    CHECK(pbr.base_color_factor[0] == Catch::Approx(1.0));
    CHECK(pbr.base_color_factor[1] == Catch::Approx(0.0));
    CHECK(pbr.metallic_factor == Catch::Approx(0.2));
    CHECK(pbr.roughness_factor == Catch::Approx(0.8));
    CHECK(model->extensions_used_count == 2);
    const auto extensions = metadata(material.ext.extensions_json);
    CHECK(extensions.at("KHR_materials_ior").at("ior") == 1.5);
    CHECK(extensions.at("KHR_materials_specular").at("specularColorFactor") ==
          nlohmann::json::array({0.25, 0.5, 0.75}));

    std::filesystem::remove(out);
}

TEST_CASE("GltfExporter: text glTF references a sibling buffer by relative URI", "[export][gltf]") {
    const auto out = tmpPath("box #2%.gltf");

    nodehammer::ir::GltfExporter exp;
    nodehammer::ir::ExportConfig cfg;
    cfg.format = nodehammer::ir::ExportConfig::Format::GLTF;

    exp.write(buildBoxRenderScene(), out, cfg);
    REQUIRE(std::filesystem::exists(out));

    const auto bin = tmpPath("box #2%.bin");
    const auto json = nlohmann::json::parse(std::ifstream{out});
    const auto &buffer = json.at("buffers").at(0);
    CHECK(buffer.at("uri") == "nh_test_box%20%232%25.bin");
    REQUIRE(std::filesystem::file_size(bin) > 0);
    CHECK(buffer.at("byteLength") == std::filesystem::file_size(bin));
    std::filesystem::remove(bin);
    std::filesystem::remove(out);
}

TEST_CASE("GltfExporter: a transform-only scene has no empty buffer", "[export][gltf]") {
    auto scene = buildBoxRenderScene();
    scene.nodes.at(scene.rootId).meshBindings.clear();
    scene.meshAssets.clear();
    const auto out = tmpPath("no_geometry.glb");
    nodehammer::ir::GltfExporter{}.write(scene, out, {});
    const auto model = readGlb(out);
    REQUIRE(model->nodes_count == 1);
    CHECK(model->nodes[0].mesh == -1);
    CHECK(model->meshes_count == 0);
    CHECK(model->buffers_count == 0);
    std::filesystem::remove(out);
}

TEST_CASE("GltfExporter: invalid UTF-8 fails before writing either file", "[export][gltf]") {
    auto scene = buildBoxRenderScene();
    auto &root = scene.nodes.at(scene.rootId);
    SECTION("node name") { root.name = "caf\xe9"; }
    SECTION("material name") { scene.materials.begin()->second.name = "\xed\xa0\x80"; }
    SECTION("extras value") { root.extras.set("note", "\xb5m"); }
    SECTION("extras key") { root.extras.set("\xc0\x80", "value"); }

    const auto out = tmpPath("invalid_utf8.gltf");
    nodehammer::ir::ExportConfig cfg;
    cfg.format = nodehammer::ir::ExportConfig::Format::GLTF;
    try {
        nodehammer::ir::GltfExporter{}.write(scene, out, cfg);
        FAIL("Accepted malformed UTF-8");
    } catch (const nodehammer::Error &error) {
        CHECK(error.code() == "NH0600");
        CHECK(std::string_view{error.what()}.contains("UTF-8"));
    }
    CHECK_FALSE(std::filesystem::exists(out));
    CHECK_FALSE(std::filesystem::exists(tmpPath("invalid_utf8.bin")));
}

TEST_CASE("GltfExporter: UTF-8 and embedded NUL survive JSON serialization", "[export][gltf]") {
    auto scene = buildBoxRenderScene();
    auto &root = scene.nodes.at(scene.rootId);
    root.name = "caf\xc3\xa9";
    const std::string note{"\xc2\xb5m\0x", 5};
    root.extras.set("note", note);
    const auto out = tmpPath("valid_utf8.gltf");
    nodehammer::ir::ExportConfig cfg;
    cfg.format = nodehammer::ir::ExportConfig::Format::GLTF;
    nodehammer::ir::GltfExporter{}.write(scene, out, cfg);
    const auto json = nlohmann::json::parse(std::ifstream{out});
    const auto &node = json.at("nodes").at(0);
    CHECK(node.at("name") == root.name);
    CHECK(node.at("extras").at("note") == note);
    std::filesystem::remove(tmpPath("valid_utf8.bin"));
    std::filesystem::remove(out);
}

TEST_CASE("GltfExporter: separate scenes share a mesh and retain world transforms and extras",
          "[export][gltf]") {
    auto scene = buildBoxRenderScene();
    auto &root = scene.nodes.at(scene.rootId);
    root.localTransform[3].x = 8.f;
    root.worldTransform = root.localTransform;
    auto child = root;
    child.id = scene.nextNodeId();
    child.parentId = root.id;
    child.name = "sensor";
    child.localTransform[3].x = 4.f;
    child.worldTransform = root.worldTransform * child.localTransform;
    constexpr auto channel = (int64_t{1} << 40) + 17;
    child.extras.set("channel", channel);
    root.children.push_back(child.id);
    scene.nodes.emplace(child.id, std::move(child));

    const auto out = tmpPath("box_scenes.glb");
    nodehammer::ir::ExportConfig cfg;
    cfg.gltf.multiScene = true;
    cfg.bakeUnitScale = true;
    cfg.unitScale = 0.25;
    nodehammer::ir::GltfExporter{}.write(scene, out, cfg);

    const auto model = readGlb(out);
    REQUIRE(model->scenes_count == 2);
    CHECK(model->default_scene == 0);
    CHECK(model->meshes_count == 1);
    const auto &sensor = model->scenes[1];
    CHECK(tg3_str_equals_cstr(sensor.name, "sensor"));
    CHECK(metadata(sensor.ext.extras_json).at("channel") == channel);
    REQUIRE(sensor.nodes_count == 1);
    REQUIRE(sensor.nodes[0] >= 0);
    REQUIRE(std::cmp_less(sensor.nodes[0], model->nodes_count));
    const auto &instance = model->nodes[sensor.nodes[0]];
    CHECK(instance.mesh == 0);
    CHECK(instance.children_count == 0);
    REQUIRE(instance.has_matrix);
    CHECK(instance.matrix[12] == Catch::Approx(3.0));
    std::filesystem::remove(out);
}

TEST_CASE("GltfExporter: mixed bindings share geometry across primitives", "[export][gltf]") {
    auto scene = buildBoxRenderScene();
    auto &bindings = scene.nodes.at(scene.rootId).meshBindings;
    REQUIRE(bindings.size() == 1);
    auto second = scene.materials.at(bindings.front().materialId);
    second.id = scene.nextMaterialId();
    second.name = "second";
    bindings.push_back({bindings.front().meshId, second.id});
    scene.materials.emplace(second.id, std::move(second));

    const auto out = tmpPath("box_mixed.glb");
    nodehammer::ir::GltfExporter{}.write(scene, out, {});
    const auto model = readGlb(out);
    REQUIRE(model->meshes_count == 1);
    const auto &mesh = model->meshes[0];
    REQUIRE(mesh.primitives_count == 2);
    CHECK(mesh.primitives[0].material != mesh.primitives[1].material);
    CHECK(mesh.primitives[0].indices == mesh.primitives[1].indices);
    CHECK(model->accessors_count == 3);
    std::filesystem::remove(out);
}

TEST_CASE("ObjExporter: single box -> OBJ + MTL files exist", "[export][obj]") {
    const auto out = tmpPath("box.obj");
    const auto mtl = tmpPath("box.mtl");

    nodehammer::ir::ObjExporter exp;
    nodehammer::ir::ExportConfig cfg;
    cfg.bakeUnitScale = true;

    exp.write(buildBoxRenderScene(), out, cfg);
    CHECK(std::filesystem::exists(out));
    CHECK(std::filesystem::exists(mtl));

    // OBJ should have at least v, vn, and f lines
    {
        std::ifstream f{out};
        std::string line;
        bool hasV{}, hasVn{}, hasF{};
        while (std::getline(f, line)) {
            if (line.starts_with("v "))
                hasV = true;
            if (line.starts_with("vn "))
                hasVn = true;
            if (line.starts_with("f "))
                hasF = true;
        }
        CHECK(hasV);
        CHECK(hasVn);
        CHECK(hasF);
    }

    std::filesystem::remove(out);
    std::filesystem::remove(mtl);
}

TEST_CASE("GltfExporter: typed wire LOD becomes extras only at export", "[export][gltf][wire]") {
    auto scene = buildBoxRenderScene();
    for (auto &[id, node] : scene.nodes) {
        node.wireLod = nodehammer::ir::render::WireLod{1, 2, 1.5, 40};
        node.extras.set("custom", "retained");
    }
    const auto out = tmpPath("wire_lod.glb");
    nodehammer::ir::ExportConfig cfg;
    cfg.format = nodehammer::ir::ExportConfig::Format::GLB;
    nodehammer::ir::GltfExporter{}.write(scene, out, cfg);
    const auto model = readGlb(out);
    REQUIRE(model->nodes_count == scene.nodes.size());
    for (const auto &node : std::span{model->nodes, model->nodes_count}) {
        const auto extras = metadata(node.ext.extras_json);
        CHECK(extras.at("custom") == "retained");
        const auto &wire = extras.at("nodehammer_wire_lod");
        CHECK(wire.at("radius") == 1);
        CHECK(wire.at("half_length") == 2);
        CHECK(wire.at("min_pixels") == 1.5);
        CHECK(wire.at("max_distance") == 40);
        CHECK(wire.at("hint_pixels") == 0.5);
        CHECK(wire.at("fractions").at(3) == 0.005);
        CHECK(wire.at("distance_factors").at(1) == 0.5);
    }
    for (const auto &[id, node] : scene.nodes) {
        CHECK(node.extras.find("nodehammer_wire_lod") == nullptr);
    }
    std::filesystem::remove(out);
}
