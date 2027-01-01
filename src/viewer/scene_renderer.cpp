#include "scene_renderer.hpp"

#include <viewer/backend_caps.hpp>
#include <viewer/camera.hpp>
#include <viewer/lighting.hpp>
#include <viewer/mesh_buffer_batch.hpp>
#include <viewer/scene_instances.hpp>
#include <viewer/scene_visibility.hpp>
#include <viewer/shadow_map.hpp>
#include <viewer/tube_lod.hpp>
#include <viewer/tube_occlusion_pass.hpp>
#include <viewer/wire_lod.hpp>

#include <tessellation/primitive_tessellator.hpp>

#include <ankerl/unordered_dense.h>
#include <glm/gtc/type_ptr.hpp>
#include <ir/render.hpp>
#include <sokol_gfx.h>

#include "ibl.hpp"
#include "scene.glsl.h"
#include "scene_render_target.hpp"

#include <sokol_time.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <format>
#include <limits>
#include <optional>
#include <print>
#include <tuple>
#include <utility>
#include <vector>

namespace nodehammer::viewer {

namespace {

struct GpuMesh {
    sg_buffer vbuf{};
    sg_buffer ibuf{};
    int vertex_offset{0};
    int index_offset{0};
    uint32_t index_count{0};
    uint64_t triangle_count{0};
    glm::vec3 local_min{0.f};
    glm::vec3 local_max{0.f};
    // Material-stack prefilter hint (from MeshAsset::stackAverage). feature_size
    // == 0 means the mesh isn't a tagged sampling stack, so the scene shader
    // skips the blend. See scene.glsl's stack_prefilter.
    glm::vec3 stack_avg_color{0.f};
    float stack_feature_size{0.f};
};

using InstanceGroupKey = std::tuple<ir::render::MeshAssetId, ir::render::MaterialId, bool>;

constexpr int kInstanceVbufSlot = 1;
constexpr size_t kMaxStorageBytes = 128u * 1024u * 1024u;

std::array<glm::vec4, 6> frustumPlanes(const glm::mat4 &m) {
    const glm::vec4 row0{m[0][0], m[1][0], m[2][0], m[3][0]};
    const glm::vec4 row1{m[0][1], m[1][1], m[2][1], m[3][1]};
    const glm::vec4 row2{m[0][2], m[1][2], m[2][2], m[3][2]};
    const glm::vec4 row3{m[0][3], m[1][3], m[2][3], m[3][3]};

    std::array<glm::vec4, 6> planes{
        row3 + row0, // left
        row3 - row0, // right
        row3 + row1, // bottom
        row3 - row1, // top
        row3 + row2, // near
        row3 - row2, // far
    };
    for (auto &plane : planes) {
        const float len = glm::length(glm::vec3{plane});
        if (len > 0.f) {
            plane /= len;
        }
    }
    return planes;
}

} // namespace

struct SceneRenderer::Impl {
    bool initialised{false};
    struct ScenePipelines {
        sg_shader shader{};
        sg_pipeline no_cull{};
        sg_pipeline back_cull{};
    };
    ScenePipelines general, opaque;
    // Overdraw debug pipeline: same shader + vertex layout, but additive
    // blending, depth test/write off, and no cull, so every covered fragment
    // accumulates a count regardless of occlusion. Rebuilt with the others
    // when the target color format changes.
    sg_pipeline pipeline_overdraw{};
    sg_pixel_format current_color_format{SG_PIXELFORMAT_NONE};
    // Per-group dynamic buffer of mat4 instance transforms. Allocated once
    // at upload() to fit the largest group; reused across frames since the
    // scene is static. Holds GROUPS-worth of data at start of each render().
    std::vector<sg_buffer> mesh_buffers; // owns shared batch buffers
    std::string upload_error;
    sg_buffer instance_buf{};
    size_t instance_buf_capacity{0}; // bytes

    ankerl::unordered_dense::map<ir::render::MeshAssetId, GpuMesh> meshes;
    struct GpuMaterial {
        glm::vec4 base_color{0.8f, 0.8f, 0.8f, 1.f};
        glm::vec4 mr{0.f, 0.5f, 0.f, 0.f};           // x=metallic, y=roughness
        glm::vec4 emissive{0.f};                     // xyz = emissive factor
        glm::vec4 alpha_params{0.f, 0.5f, 0.f, 0.f}; // x = alpha mode (0=OPAQUE,1=MASK), y = cutoff
        bool double_sided{true};
    };
    ankerl::unordered_dense::map<ir::render::MaterialId, GpuMaterial> materials;

    IblResources ibl;
    SceneLighting lights;
    ShadowPass shadows;
    std::optional<ShadowCut> caster_cut;
    sg_buffer shadow_instances{};
    std::optional<bool> tube_override;
    std::vector<TubeBlock> tube_blocks;
    uint32_t tube_capacity{};
    TubeOcclusionPlan tube_plan;
    TubeOcclusionPass occlusion;

    // LOD role of a draw group. Normal groups always draw; a stack with an LOD
    // hull produces a Detail group (its slabs) and a Proxy group (the hull),
    // and exactly one of the two draws depending on the hull-LOD toggle.
    enum class LodRole { Normal, Detail, Proxy };
    enum class Display : uint8_t { Normal, Hidden, Selected };

    struct TubeDraw {
        TubeLod lod;
        TubeLodRanges resident;
        GpuMesh proxy;
        uint32_t block_base{};
        size_t first_job{};
        size_t end_job{};
    };

    struct DrawGroup {
        ir::render::MeshAssetId mesh;
        ir::render::MaterialId material;
        bool double_sided{true};
        size_t visible_byte_offset{0}; // where in instance_buf this frame's matrices live
        uint32_t visible_count{0};
        int caster_offset{0};
        int caster_count{0};
        std::vector<glm::mat4> instances;
        // Keep placement IDs and masks parallel to the immutable instance order.
        // Filtering must not change wire sampling ranks or split instanced draws.
        std::vector<ir::render::NodeId> nodes;
        std::vector<Display> display;
        bool all_hidden{false};
        bool any_selected{false};
        InstanceRanges resident;
        std::unique_ptr<TubeDraw> tube;
        bool occlusion_requested{};
        std::vector<glm::vec3> bounds_min;
        std::vector<glm::vec3> bounds_max;
        std::vector<WireLodBounds> wire_lod;
        WireLodIndex wire_index;
        // Mesh-space bounding sphere (constant per group). Drives the LOD size
        // metric: transforming this center by the instance matrix and scaling
        // this radius by the transform's scale gives a *rotation-invariant*
        // projected size. The world AABB above can't be used for that -- it
        // inflates with orientation, so azimuthally placed calo staves would
        // straddle the hull-switch band unevenly (some hull, some detail at the
        // same distance). The AABB stays for frustum culling only.
        glm::vec3 local_center{0.f};
        float local_radius{0.f};
        LodRole lod_role{LodRole::Normal};
    };
    std::vector<DrawGroup> groups;
    std::vector<size_t> tube_groups;
    float selection_strength{1.f};
    std::vector<InstanceGpu> visible_instances;

    uint32_t node_count{0};
    uint64_t triangle_count{0};
    glm::vec3 bounds_min{0.f};
    glm::vec3 bounds_max{0.f};
    bool has_bounds{false};

    FrameStats last_stats;

    // Chunked-upload state. `pending_scene` keeps the source data alive
    // while we walk `pending_mesh_ids` across multiple frames. Once
    // `next_pending_mesh == pending_mesh_ids.size()`, the finalize step
    // (materials, groups, bounds, instance buffer) runs in one shot and
    // the upload is marked complete.
    std::shared_ptr<const ir::render::Scene> pending_scene;
    std::vector<ir::render::MeshAssetId> pending_mesh_ids;
    size_t next_pending_mesh{0};
    bool upload_busy{false};
    bool build_tube_lod{false};

    void ensureInit();
    void ensurePipelines(sg_pixel_format color_fmt);
    void destroyPipelines();
    void destroyGpu();
    void clearShadows();
    bool uploadShadowInstances(const ShadowCut &cut);
    void drawShadow(ShadowMap &map, const std::optional<ShadowKey> &key);
    void uploadInstanceBuffer();
    void uploadBatch();
    void prepareTubes();
    bool prepareOcclusion(const Camera &camera, const glm::mat4 &view, float focal_pixels,
                          const SceneRenderTarget &target, const RenderFlags &flags);
    std::pair<sg_buffer, sg_buffer> uploadBuffers(const MeshBufferBatch &batch);
    sg_buffer makeBuffer(const sg_buffer_desc &desc);
    void finalizeUpload();
};

void SceneRenderer::Impl::ensureInit() {
    if (initialised) {
        return;
    }
    general.shader = sg_make_shader(scene_scene_shader_desc(sg_query_backend()));
    opaque.shader = sg_make_shader(scene_opaque_shader_desc(sg_query_backend()));

    // IBL bindings start as 1×1 placeholder textures so the shader always
    // has something to sample from. The App owns the real bake and calls
    // `installIbl` to swap them in once it finishes.
    ibl.createDummy();
    shadows.initialize();

    initialised = true;
    // Pipelines are deferred to the first `ensurePipelines` call from
    // App::ensureSceneTarget, which knows the offscreen target's color
    // format (LDR swapchain default vs. HDR RGBA16F).
}

void SceneRenderer::Impl::destroyPipelines() {
    for (auto *pipeline : {&general.no_cull, &general.back_cull, &opaque.no_cull, &opaque.back_cull,
                           &pipeline_overdraw}) {
        if (pipeline->id != SG_INVALID_ID) {
            sg_destroy_pipeline(*pipeline);
            *pipeline = {};
        }
    }
    current_color_format = SG_PIXELFORMAT_NONE;
}

void SceneRenderer::Impl::ensurePipelines(sg_pixel_format color_fmt) {
    if (general.no_cull.id != SG_INVALID_ID && current_color_format == color_fmt) {
        return;
    }
    destroyPipelines();

    sg_pipeline_desc pdesc{};
    pdesc.layout.buffers[0].stride = static_cast<int>(sizeof(ir::render::Vertex));
    pdesc.layout.buffers[1].stride = static_cast<int>(sizeof(InstanceGpu));
    pdesc.layout.buffers[1].step_func = SG_VERTEXSTEP_PER_INSTANCE;

    // Vertex attributes (slot indices come from sokol-shdc's reflection so
    // we don't hard-code the GLSL `layout(location=…)` numbers — sokol-shdc
    // assigns them in declaration order but tying via name keeps the C++
    // and shader sources independently editable).
    pdesc.layout.attrs[ATTR_scene_scene_a_position].buffer_index = 0;
    pdesc.layout.attrs[ATTR_scene_scene_a_position].format = SG_VERTEXFORMAT_FLOAT3;
    pdesc.layout.attrs[ATTR_scene_scene_a_position].offset = offsetof(ir::render::Vertex, position);

    pdesc.layout.attrs[ATTR_scene_scene_a_normal].buffer_index = 0;
    pdesc.layout.attrs[ATTR_scene_scene_a_normal].format = SG_VERTEXFORMAT_FLOAT3;
    pdesc.layout.attrs[ATTR_scene_scene_a_normal].offset = offsetof(ir::render::Vertex, normal);

    // Per-instance world matrix as 4 vec4 attributes packed into the second
    // vertex buffer.
    const int inst_attrs[4] = {
        ATTR_scene_scene_inst0,
        ATTR_scene_scene_inst1,
        ATTR_scene_scene_inst2,
        ATTR_scene_scene_inst3,
    };
    for (int i = 0; i < 4; ++i) {
        pdesc.layout.attrs[inst_attrs[i]].buffer_index = kInstanceVbufSlot;
        pdesc.layout.attrs[inst_attrs[i]].format = SG_VERTEXFORMAT_FLOAT4;
        pdesc.layout.attrs[inst_attrs[i]].offset = static_cast<int>(
            offsetof(InstanceGpu, transform) + static_cast<size_t>(i) * sizeof(glm::vec4));
    }
    // Per-instance LOD cross-fade factor (see InstanceGpu / scene.glsl).
    pdesc.layout.attrs[ATTR_scene_scene_inst_lod].buffer_index = kInstanceVbufSlot;
    pdesc.layout.attrs[ATTR_scene_scene_inst_lod].format = SG_VERTEXFORMAT_FLOAT4;
    pdesc.layout.attrs[ATTR_scene_scene_inst_lod].offset =
        static_cast<int>(offsetof(InstanceGpu, lod));

    pdesc.index_type = SG_INDEXTYPE_UINT32;
    pdesc.depth.write_enabled = true;
    // Depth convention is backend-conditional (see useReversedZ): reversed-Z
    // (GREATER_EQUAL, near→1, depth-clear=0) on `[0,1]` clip-depth backends;
    // normal-Z (LESS_EQUAL, near→0, depth-clear=1) on GLES3 where reversed-Z
    // would degrade to normal-Z precision anyway and break Hi-Z. The
    // projection matrix in render() and the pass-action clear in app.cpp
    // must use the same flag.
    pdesc.depth.compare = useReversedZ() ? SG_COMPAREFUNC_GREATER_EQUAL : SG_COMPAREFUNC_LESS_EQUAL;
    pdesc.face_winding = SG_FACEWINDING_CCW;

    // Pin the offscreen scene-target color format. WebGPU rejects render
    // passes whose attachment format differs from the pipeline's declared
    // format, so toggling HDR (RGBA16F) on/off requires rebuilding both
    // pipelines.
    pdesc.color_count = 1;
    pdesc.colors[0].pixel_format = color_fmt;

    for (auto *variant : {&general, &opaque}) {
        pdesc.shader = variant->shader;
        pdesc.cull_mode = SG_CULLMODE_NONE;
        variant->no_cull = sg_make_pipeline(&pdesc);
        pdesc.cull_mode = SG_CULLMODE_BACK;
        variant->back_cull = sg_make_pipeline(&pdesc);
    }

    // Overdraw variant: count every covering fragment regardless of
    // occlusion or facing. Depth test/write off (ALWAYS), no cull, and
    // additive ONE/ONE blend so the FS's constant increment accumulates
    // into the color target. Reuses the shared layout/format above.
    pdesc.cull_mode = SG_CULLMODE_NONE;
    pdesc.shader = general.shader;
    pdesc.depth.write_enabled = false;
    pdesc.depth.compare = SG_COMPAREFUNC_ALWAYS;
    pdesc.colors[0].blend.enabled = true;
    pdesc.colors[0].blend.src_factor_rgb = SG_BLENDFACTOR_ONE;
    pdesc.colors[0].blend.dst_factor_rgb = SG_BLENDFACTOR_ONE;
    pdesc.colors[0].blend.op_rgb = SG_BLENDOP_ADD;
    pdesc.colors[0].blend.src_factor_alpha = SG_BLENDFACTOR_ONE;
    pdesc.colors[0].blend.dst_factor_alpha = SG_BLENDFACTOR_ONE;
    pdesc.colors[0].blend.op_alpha = SG_BLENDOP_ADD;
    pdesc.label = "scene_overdraw_pipeline";
    pipeline_overdraw = sg_make_pipeline(&pdesc);

    current_color_format = color_fmt;
}

void SceneRenderer::Impl::destroyGpu() {
    clearShadows();
    occlusion.release();
    for (auto buffer : mesh_buffers)
        sg_destroy_buffer(buffer);
    mesh_buffers.clear();
    meshes.clear();
    materials.clear();
    groups.clear();
    tube_groups.clear();
    tube_blocks.clear();
    tube_capacity = 0;
    tube_plan.reset();
    visible_instances.clear();
    if (instance_buf.id != SG_INVALID_ID) {
        sg_destroy_buffer(instance_buf);
        instance_buf = sg_buffer{};
    }
    instance_buf_capacity = 0;
    node_count = 0;
    triangle_count = 0;
    has_bounds = false;
    // Drop any in-flight upload state — a fresh beginUpload is the only
    // way back to a populated scene.
    pending_scene.reset();
    pending_mesh_ids.clear();
    next_pending_mesh = 0;
    upload_busy = false;
}

void SceneRenderer::Impl::uploadInstanceBuffer() {
    size_t total = 0;
    for (const auto &g : groups) {
        total += g.instances.size();
    }
    if (total == 0) {
        return;
    }
    // Sized for every static instance across all groups. A stack in the LOD
    // cross-fade band draws to both its Detail and Proxy group in the same
    // frame, but those are separate static instances (addBindings pushed one to
    // each), so this sum already covers the worst case of the whole scene mid-
    // fade.
    if (total > static_cast<size_t>(std::numeric_limits<int>::max()) / sizeof(InstanceGpu))
        throw std::runtime_error("scene instance data exceeds GPU buffer offset limits");
    visible_instances.reserve(total);
    const size_t bytes = total * sizeof(InstanceGpu);

    sg_buffer_desc bdesc{};
    bdesc.size = bytes;
    bdesc.usage.vertex_buffer = true;
    bdesc.usage.write_transient = true;
    instance_buf = makeBuffer(bdesc);
    instance_buf_capacity = bytes;
}

SceneRenderer::SceneRenderer() : impl_(std::make_unique<Impl>()) {}

SceneRenderer::~SceneRenderer() {
    // Intentionally empty. sokol_gfx asserts at sg_shutdown if any handle
    // outlives it; the App lifecycle calls release() in the right order.
}

void SceneRenderer::initialize() { impl_->ensureInit(); }

void SceneRenderer::setTargetColorFormat(sg_pixel_format fmt) {
    impl_->ensureInit();
    impl_->ensurePipelines(fmt);
}

void SceneRenderer::installIbl(const IblBakeData &data) {
    impl_->ensureInit();
    impl_->ibl.release();
    impl_->ibl.upload(data);
}

void SceneRenderer::release() {
    if (!impl_ || !impl_->initialised) {
        return;
    }
    impl_->destroyGpu();
    impl_->shadows.release();
    impl_->destroyPipelines();
    impl_->ibl.release();
    for (auto *variant : {&impl_->general, &impl_->opaque}) {
        if (variant->shader.id != SG_INVALID_ID) {
            sg_destroy_shader(variant->shader);
            variant->shader = {};
        }
    }
    impl_->initialised = false;
}

sg_buffer SceneRenderer::Impl::makeBuffer(const sg_buffer_desc &desc) {
    const auto buffer = sg_make_buffer(&desc);
    if (sg_query_buffer_state(buffer) != SG_RESOURCESTATE_VALID) {
        if (buffer.id != SG_INVALID_ID)
            sg_destroy_buffer(buffer);
        throw std::runtime_error(
            std::format("GPU upload failed allocating {} bytes for {} (buffer pool capacity: {}). "
                        "Reduce scene detail or available GPU memory pressure.",
                        desc.size, desc.label ? desc.label : "instance data",
                        sg_query_desc().buffer_pool_size));
    }
    return buffer;
}

void SceneRenderer::Impl::uploadBatch() {
    MeshBufferBatch batch;
    while (next_pending_mesh < pending_mesh_ids.size()) {
        const auto &asset = pending_scene->meshAssets.at(pending_mesh_ids[next_pending_mesh]);
        if (!batch.append(asset))
            break;
        ++next_pending_mesh;
    }
    if (batch.slices.empty())
        return;
    const auto [vbuf, ibuf] = uploadBuffers(batch);
    for (const auto &slice : batch.slices) {
        const auto &asset = pending_scene->meshAssets.at(slice.mesh);
        GpuMesh gm;
        gm.vbuf = vbuf;
        gm.ibuf = ibuf;
        gm.vertex_offset = slice.vertex_offset;
        gm.index_offset = slice.index_offset;
        gm.index_count = static_cast<uint32_t>(asset.indices.size());
        gm.triangle_count = asset.indices.size() / 3;

        auto bounds = meshBounds(asset);
        if (build_tube_lod && asset.solidTubeRadius > 0.f) {
            includeTubeProxy(bounds, asset.solidTubeRadius);
        }
        gm.local_min = bounds.min;
        gm.local_max = bounds.max;
        if (asset.stackAverage.has_value()) {
            gm.stack_avg_color = asset.stackAverage->avgColorLinear;
            gm.stack_feature_size = asset.stackAverage->featureSize;
        }
        meshes.emplace(slice.mesh, gm);
    }
}

std::pair<sg_buffer, sg_buffer> SceneRenderer::Impl::uploadBuffers(const MeshBufferBatch &batch) {
    sg_buffer_desc vdesc{};
    vdesc.size = batch.vertices.size() * sizeof(ir::render::Vertex);
    vdesc.usage.vertex_buffer = true;
    vdesc.data = {batch.vertices.data(), vdesc.size};
    vdesc.label = "scene mesh vertex batch";
    const auto vbuf = makeBuffer(vdesc);
    mesh_buffers.push_back(vbuf);
    sg_buffer_desc idesc{};
    idesc.size = batch.indices.size() * sizeof(uint32_t);
    idesc.usage.index_buffer = true;
    idesc.data = {batch.indices.data(), idesc.size};
    idesc.label = "scene mesh index batch";
    const auto ibuf = makeBuffer(idesc);
    mesh_buffers.push_back(ibuf);
    return {vbuf, ibuf};
}

void SceneRenderer::Impl::prepareTubes() {
    MeshBufferBatch batch;
    std::vector<TubeDraw *> draws;
    for (size_t i = 0; i < groups.size(); ++i) {
        auto &g = groups[i];
        if ((!build_tube_lod && !g.occlusion_requested) ||
            g.instances.size() < InstanceRanges::minInstances || g.lod_role != LodRole::Normal ||
            !g.wire_lod.empty()) {
            continue;
        }
        const auto &source = pending_scene->meshAssets.at(g.mesh);
        const auto mat = pending_scene->materials.find(g.material);
        const float radius = source.solidTubeRadius;
        const float half_length = meshes.at(g.mesh).local_max.z;
        // Only simplification requires enough sides to justify the proxy.
        const bool build_proxy = build_tube_lod && source.indices.size() >= 96;
        if ((!build_proxy && !g.occlusion_requested) ||
            !(radius > 0.f && half_length >= 16.f * radius) ||
            mat == pending_scene->materials.end() || mat->second.alphaMode != "OPAQUE") {
            continue;
        }

        tube_groups.push_back(i);
        g.tube = std::make_unique<TubeDraw>();
        g.tube->lod.build(radius, g.instances, g.bounds_min, g.bounds_max);
        if (g.occlusion_requested) {
            tube_capacity += static_cast<uint32_t>(g.instances.size());
        }
        if (!build_proxy) {
            continue;
        }
        // Only motion LOD builds a proxy. Occlusion alone uses the source mesh.
        auto out = tessellation::PrimitiveTessellator{}.tessellate(
            ir::semantic::TubeShape{0., radius, half_length}, {.maxSegmentsCircle = 4});
        ir::render::MeshAsset proxy;
        proxy.id = g.mesh;
        proxy.vertices = std::move(out.vertices);
        proxy.indices = std::move(out.indices);
        if (proxy.indices.empty() || !batch.append(proxy)) {
            // Occlusion can still use the full-detail mesh.
            continue;
        }

        if (sg_query_features().draw_base_instance) {
            g.tube->resident.build(radius, g.instances, g.bounds_min, g.bounds_max);
        }
        auto &mesh = g.tube->proxy;
        mesh.vertex_offset = batch.slices.back().vertex_offset;
        mesh.index_offset = batch.slices.back().index_offset;
        mesh.index_count = static_cast<uint32_t>(proxy.indices.size());
        mesh.triangle_count = mesh.index_count / 3;
        draws.push_back(g.tube.get());
    }
    if (tube_capacity >= TubeOcclusionPlan::minInstances) {
        // The output limit applies to the visible runs in this frame. All
        // source blocks need bounds, including those beyond the scratch size.
        tube_capacity = std::min(tube_capacity, TubeOcclusionPlan::maxInstances);
        for (auto i : tube_groups) {
            auto &g = groups[i];
            if (g.occlusion_requested) {
                g.tube->block_base =
                    TubeOcclusionPlan::appendBounds(tube_blocks, g.bounds_min, g.bounds_max);
            }
        }
    }
    if (!draws.empty()) {
        const auto [vbuf, ibuf] = uploadBuffers(batch);
        for (auto *draw : draws) {
            draw->proxy.vbuf = vbuf;
            draw->proxy.ibuf = ibuf;
        }
    }
}

void SceneRenderer::Impl::finalizeUpload() {
    const ir::render::Scene &scene = *pending_scene;

    for (const auto &[id, mat] : scene.materials) {
        GpuMaterial gm;
        gm.base_color = mat.baseColorFactor;
        gm.mr = glm::vec4{mat.metallicFactor, mat.roughnessFactor, 0.f, 0.f};
        gm.emissive = glm::vec4{mat.emissiveFactor, 0.f};
        const float alpha_mode = (mat.alphaMode == "MASK") ? 1.f : 0.f;
        gm.alpha_params = glm::vec4{alpha_mode, mat.alphaCutoff, 0.f, 0.f};
        gm.double_sided = mat.doubleSided;
        materials.emplace(id, gm);
    }

    ankerl::unordered_dense::map<InstanceGroupKey, size_t> group_idx;
    const bool can_occlude = TubeOcclusionPass::supported();
    glm::vec3 bmin{std::numeric_limits<float>::max()};
    glm::vec3 bmax{std::numeric_limits<float>::lowest()};
    bool any_bounds = false;

    auto addBindings = [&](const ir::render::Node &node,
                           const std::vector<ir::render::MeshBinding> &bindings, LodRole role) {
        for (const auto &binding : bindings) {
            auto mesh_it = meshes.find(binding.meshId);
            if (mesh_it == meshes.end()) {
                continue;
            }
            // A shared mesh can be used by both opted-in and ordinary placements.
            const bool requested = can_occlude && tube_override.value_or(node.tubeOcclusion) &&
                                   scene.meshAssets.at(binding.meshId).solidTubeRadius > 0.f;
            const InstanceGroupKey key{binding.meshId, binding.materialId, requested};
            auto [it, inserted] = group_idx.try_emplace(key, groups.size());
            if (inserted) {
                auto mat_it = scene.materials.find(binding.materialId);
                // Missing material → single-sided (cull), matching the
                // render::Material default for closed solids.
                const bool double_sided =
                    mat_it != scene.materials.end() ? mat_it->second.doubleSided : false;
                DrawGroup g;
                g.mesh = binding.meshId;
                g.material = binding.materialId;
                g.double_sided = double_sided;
                g.lod_role = role;
                g.occlusion_requested = requested;
                // Mesh-space bounding sphere, computed once from the local AABB.
                // Rotation-invariant (it lives in the mesh's own frame), so the
                // per-instance LOD size only picks up the transform's scale.
                g.local_center = 0.5f * (mesh_it->second.local_min + mesh_it->second.local_max);
                g.local_radius =
                    0.5f * glm::length(mesh_it->second.local_max - mesh_it->second.local_min);
                groups.push_back(std::move(g));
            }
            ++node_count;
            triangle_count += mesh_it->second.triangle_count;

            glm::vec3 wmin, wmax;
            transformAabb(node.worldTransform, mesh_it->second.local_min, mesh_it->second.local_max,
                          wmin, wmax);
            auto &group = groups[it->second];
            appendWireLod(group.wire_lod, group.instances.size(), node.wireLod,
                          node.worldTransform);
            group.instances.push_back(node.worldTransform);
            group.nodes.push_back(node.id);
            group.bounds_min.push_back(wmin);
            group.bounds_max.push_back(wmax);
            bmin = glm::min(bmin, wmin);
            bmax = glm::max(bmax, wmax);
            any_bounds = true;
        }
    };
    for (const auto &[id, node] : scene.nodes) {
        // A node with an LOD proxy tags its detailed groups as Detail (drawn
        // only when hull LOD is off); the proxy groups are Proxy (drawn only
        // when it's on). Nodes without a proxy are Normal (always drawn).
        const LodRole detailRole =
            node.lodProxyBindings.empty() ? LodRole::Normal : LodRole::Detail;
        addBindings(node, node.meshBindings, detailRole);
        addBindings(node, node.lodProxyBindings, LodRole::Proxy);
    }
    prepareTubes();
    const bool base_instance = sg_query_features().draw_base_instance;
    for (auto &group : groups) {
        group.display.resize(group.instances.size(), Display::Normal);
        group.wire_index = buildWireLodIndex(group.wire_lod);
        if (group.lod_role == LodRole::Normal && group.wire_lod.empty() && base_instance) {
            group.resident.build(group.bounds_min, group.bounds_max);
        }
    }
    bounds_min = bmin;
    bounds_max = bmax;
    has_bounds = any_bounds;

    // Reserve room for two scene submissions plus post-processing per frame.
    // Each group can require a VS and FS update, each aligned to 256 bytes.
    // Sokol's Metal overflow check is an assertion, absent in release builds.
    constexpr size_t reserved_uniform_bytes = 1024 * 1024;
    constexpr size_t uniform_bytes_per_group = 2 * 2 * 256;
    const auto uniform_capacity = static_cast<size_t>(sg_query_desc().uniform_buffer_size);
    if (uniform_capacity <= reserved_uniform_bytes ||
        groups.size() > (uniform_capacity - reserved_uniform_bytes) / uniform_bytes_per_group)
        throw std::runtime_error(
            "scene exceeds per-frame GPU uniform capacity; reduce scene detail");
    uploadInstanceBuffer();

    std::println(
        stderr,
        "viewer: scene uploaded -- meshes={} buffers={} materials={} nodes={} groups={} tris={} "
        "bbox=[{:.1f} {:.1f} {:.1f} .. {:.1f} {:.1f} {:.1f}]\n",
        meshes.size(), mesh_buffers.size(), materials.size(), node_count, groups.size(),
        static_cast<unsigned long long>(triangle_count), bmin.x, bmin.y, bmin.z, bmax.x, bmax.y,
        bmax.z);

    pending_scene.reset();
    pending_mesh_ids.clear();
    pending_mesh_ids.shrink_to_fit();
    next_pending_mesh = 0;
    upload_busy = false;
}

bool SceneRenderer::hasTubeOcclusion() const {
    return !impl_->tube_blocks.empty() && !impl_->occlusion.failed();
}

void SceneRenderer::beginUpload(std::shared_ptr<const ir::render::Scene> scene,
                                const Config &config) {
    static_assert(sizeof(ir::render::Vertex) == 24,
                  "Vertex layout must match shader: 3f position + 3f normal");
    impl_->ensureInit();
    impl_->destroyGpu();

    impl_->upload_error.clear();
    impl_->build_tube_lod = config.motion_tube_lod;
    impl_->tube_override = config.tube_occlusion;
    impl_->pending_scene = std::move(scene);
    impl_->pending_mesh_ids.clear();
    if (impl_->pending_scene) {
        impl_->pending_mesh_ids.reserve(impl_->pending_scene->meshAssets.size());
        for (const auto &[id, _asset] : impl_->pending_scene->meshAssets) {
            impl_->pending_mesh_ids.push_back(id);
        }
    }
    impl_->next_pending_mesh = 0;
    impl_->upload_busy = impl_->pending_scene != nullptr;
}

bool SceneRenderer::advanceUpload(uint64_t budget_ns) {
    if (!impl_->upload_busy) {
        return true;
    }
    try {
        const uint64_t start_ticks = stm_now();
        while (impl_->next_pending_mesh < impl_->pending_mesh_ids.size()) {
            impl_->uploadBatch();
            if (stm_ns(stm_diff(stm_now(), start_ticks)) >= static_cast<double>(budget_ns)) {
                // Yield to the next frame; meshes left in the queue resume on
                // the next advance.
                return false;
            }
        }
        impl_->finalizeUpload();
        return true;
    } catch (const std::exception &e) {
        impl_->destroyGpu();
        impl_->upload_error = e.what();
        return true; // terminal failure; caller must inspect uploadError()
    }
}

std::string_view SceneRenderer::uploadError() const { return impl_->upload_error; }

bool SceneRenderer::uploadInProgress() const { return impl_->upload_busy; }

void SceneRenderer::setNodeDisplay(const std::function<bool(ir::render::NodeId)> &hidden,
                                   const std::function<bool(ir::render::NodeId)> &selected,
                                   bool branch) {
    using Display = Impl::Display;
    // Keep material colours legible when highlighting a whole subdetector.
    impl_->selection_strength = branch ? 0.18f : 1.f;
    bool visibility_changed = false;
    for (auto &g : impl_->groups) {
        g.all_hidden = true;
        g.any_selected = false;
        for (size_t i = 0; i < g.nodes.size(); ++i) {
            const auto id = g.nodes[i];
            const bool hide = hidden && hidden(id);
            if ((g.display[i] == Display::Hidden) != hide) {
                visibility_changed = true;
            }
            if (hide) {
                g.display[i] = Display::Hidden;
                continue;
            }
            g.all_hidden = false;
            g.display[i] = selected && selected(id) ? Display::Selected : Display::Normal;
            g.any_selected |= g.display[i] == Display::Selected;
        }
    }
    if (visibility_changed) {
        // Rebuild caster transforms and both maps on the next lighting pass.
        // Keep allocated targets, and leave the cache intact for color-only edits.
        impl_->caster_cut.reset();
        impl_->shadows.studio.key.reset();
        impl_->shadows.wedge.key.reset();
    }
}

void SceneRenderer::clearScene() {
    if (!impl_)
        return;
    impl_->upload_error.clear();
    if (!impl_->initialised) {
        return;
    }
    impl_->destroyGpu();
}

void SceneRenderer::Impl::clearShadows() {
    occlusion.releaseSource();
    caster_cut.reset();
    shadows.clear();
    if (shadow_instances.id != SG_INVALID_ID) {
        sg_destroy_buffer(shadow_instances);
        shadow_instances = {};
    }
}

void SceneRenderer::clearShadows() { impl_->clearShadows(); }

bool SceneRenderer::Impl::uploadShadowInstances(const ShadowCut &cut) {
    // Both lights share this buffer. A light can move without changing the
    // cut, so its shadow pass may reuse these transforms in a later frame.
    if (caster_cut == cut) {
        return true;
    }
    const float start = glm::radians(cut.start);
    const float end = glm::radians(cut.end);
    // Casters outside the camera frustum can still shadow visible surfaces.
    // Always use the detailed geometry, never camera-dependent hulls or dither.
    // An unchanged group can draw directly from this buffer in the
    // colour pass. The shadow vertex shader reads only the matrix.
    std::vector<InstanceGpu> transforms;
    transforms.reserve(instance_buf_capacity / sizeof(InstanceGpu));
    for (auto &g : groups) {
        g.caster_count = 0;
        if (g.all_hidden || g.lod_role == LodRole::Proxy) {
            continue;
        }
        if (auto it = materials.find(g.material); it != materials.end()) {
            const auto &m = it->second;
            if (m.alpha_params.x > 0.5f && m.base_color.a < m.alpha_params.y) {
                continue;
            }
        }
        g.caster_offset = static_cast<int>(transforms.size() * sizeof(InstanceGpu));
        for (size_t i = 0; i < g.instances.size(); ++i) {
            if (g.display[i] == Display::Hidden) {
                continue;
            }
            if (cut.instance_cut &&
                aabbFullyInsideAngleCut(g.bounds_min[i], g.bounds_max[i], start, end)) {
                continue;
            }
            transforms.push_back({g.instances[i]});
            ++g.caster_count;
        }
    }
    if (transforms.empty()) {
        return false;
    }
    occlusion.releaseSource();
    if (shadow_instances.id != SG_INVALID_ID) {
        sg_destroy_buffer(shadow_instances);
    }
    sg_buffer_desc desc{};
    desc.data = {transforms.data(), transforms.size() * sizeof(InstanceGpu)};
    desc.usage.vertex_buffer = true;
    // Keep the binding within WebGPU's baseline storage-buffer size limit.
    if (desc.data.size > kMaxStorageBytes) {
        tube_blocks.clear();
    }
    desc.usage.storage_buffer = !tube_blocks.empty();
    desc.label = "shadow_map_instances";
    shadow_instances = sg_make_buffer(desc);
    if (desc.usage.storage_buffer &&
        sg_query_buffer_state(shadow_instances) != SG_RESOURCESTATE_VALID) {
        sg_destroy_buffer(shadow_instances);
        tube_blocks.clear();
        desc.usage.storage_buffer = false;
        shadow_instances = sg_make_buffer(desc);
    }
    if (sg_query_buffer_state(shadow_instances) != SG_RESOURCESTATE_VALID) {
        return false;
    }
    caster_cut = cut;
    return true;
}

void SceneRenderer::Impl::drawShadow(ShadowMap &map, const std::optional<ShadowKey> &key) {
    if (!key) {
        map.clear();
        return;
    }
    if (map.key == key) {
        return;
    }
    const float start = glm::radians(key->cut.start);
    const float end = glm::radians(key->cut.end);
    map.projection = shadowProjection(bounds_min, bounds_max, key->direction, ShadowMap::kSize);
    const glm::vec4 cut{std::cos(start), std::sin(start), std::cos(end), std::sin(end)};
    if (!shadows.begin(map, cut, key->cut.clip, angleSpan(start, end) > 0.5f * kTau)) {
        map.clear();
        return;
    }
    for (const auto &g : groups) {
        if (g.caster_count == 0) {
            continue;
        }
        const auto &mesh = meshes.at(g.mesh);
        sg_bindings bind{};
        bind.vertex_buffers[0] = mesh.vbuf;
        bind.vertex_buffer_offsets[0] = mesh.vertex_offset;
        bind.vertex_buffers[1] = shadow_instances;
        bind.vertex_buffer_offsets[1] = g.caster_offset;
        bind.index_buffer = mesh.ibuf;
        bind.index_buffer_offset = mesh.index_offset;
        sg_apply_bindings(&bind);
        sg_draw(0, static_cast<int>(mesh.index_count), g.caster_count);
    }
    sg_end_pass();
    map.key = key;
}

void SceneRenderer::prepareLighting(const Config &cfg, const RenderQualitySettings &quality,
                                    bool cut_ready) {
    impl_->lights = sceneLighting(cfg, quality, cut_ready);
    const auto &studio = impl_->lights.studio_shadow;
    const auto &wedge = impl_->lights.wedge_shadow;
    const auto &active = studio ? studio : wedge;
    // The colour pass also uses the immutable transforms. Keep them for
    // opted-in dense tubes when no light casts a shadow. A live cut cannot
    // reuse those ranges, and an untagged scene needs no extra allocation.
    const bool keep_instances = hasTubeOcclusion() &&
                                (cut_ready || (!cfg.boolean_cut && !cfg.angle_cut)) &&
                                impl_->instance_buf_capacity <= kMaxStorageBytes;
    if ((!active && !keep_instances) || !impl_->has_bounds ||
        !impl_->uploadShadowInstances(active ? active->cut : ShadowCut{})) {
        clearShadows();
        return;
    }
    impl_->drawShadow(impl_->shadows.studio, studio);
    impl_->drawShadow(impl_->shadows.wedge, wedge);
}

bool SceneRenderer::Impl::prepareOcclusion(const Camera &camera, const glm::mat4 &view,
                                           float focal_pixels, const SceneRenderTarget &target,
                                           const RenderFlags &flags) {
    tube_plan.reset();
    const bool perspective = camera.projection == ProjectionMode::Perspective;
    const bool allow = !flags.angle_cut && !flags.overdraw && !flags.wireframe;
    const bool cull = allow && flags.tube_occlusion && !tube_blocks.empty();
    for (auto i : tube_groups) {
        auto &g = groups[i];
        auto &tube = *g.tube;
        const bool resident = !g.resident.runs.empty();
        const bool simplify =
            allow && flags.motion_tube_lod && !g.any_selected && tube.proxy.index_count != 0;
        tube.lod.update(simplify && !resident, view, focal_pixels, perspective, camera.near_plane);
        tube.resident.update(simplify && resident, view, focal_pixels, perspective,
                             camera.near_plane);
        tube.first_job = tube.end_job = tube_plan.jobs.size();
        if (!cull || !g.occlusion_requested || !resident || g.any_selected ||
            tube.lod.diameterPixels(view, focal_pixels, perspective, camera.near_plane) <
                TubeOcclusionPlan::minDiameterPixels) {
            continue;
        }
        const auto source = static_cast<uint32_t>(g.caster_offset) / sizeof(InstanceGpu);
        const auto indices = meshes.at(g.mesh).index_count;
        for (const auto &run : g.resident.runs) {
            tube.resident.visit(run.first, run.count, [&](int first, int count, bool coarse) {
                tube_plan.add(static_cast<uint32_t>(first), static_cast<uint32_t>(count),
                              static_cast<uint32_t>(source), tube.block_base,
                              coarse ? tube.proxy.index_count : indices);
            });
        }
        tube.end_job = tube_plan.jobs.size();
    }
    return tube_plan.eligible() &&
           occlusion.prepare(shadow_instances, tube_blocks, tube_capacity, target);
}

void SceneRenderer::beginScenePass(const Camera &camera, const glm::mat4 &proj,
                                   const SceneRenderTarget &target, const sg_pass &pass,
                                   RenderFlags flags) {
    impl_->last_stats = {};
    const auto fb_width = target.width;
    const auto fb_height = target.height;
    if (impl_->groups.empty() || impl_->general.no_cull.id == SG_INVALID_ID ||
        impl_->general.back_cull.id == SG_INVALID_ID || fb_width == 0 || fb_height == 0) {
        sg_begin_pass(pass);
        return;
    }

    const glm::mat4 view = camera.view();
    const glm::mat4 view_proj = proj * view;
    const auto planes = frustumPlanes(view_proj);

    impl_->visible_instances.clear();
    const float cut_start = glm::radians(flags.angle_cut_start_deg);
    const float cut_end = glm::radians(flags.angle_cut_end_deg);

    const float fb_width_f = static_cast<float>(fb_width);
    const HullFade lodFade{view, view_proj, fb_width_f, flags.lod_hull_screen_px,
                           flags.lod_hull_band_px};

    const auto visibilityStart = stm_now();
    const auto wireEye = camera.eye();
    const bool wirePerspective = camera.projection == ProjectionMode::Perspective;
    const float focal_pixels = focalLengthPixels(proj, fb_width_f, static_cast<float>(fb_height));
    // Wire helpers take a radius and compute a diameter in pixels.
    const float wireFocal = 2.f * focal_pixels;
    const bool resident_available = impl_->caster_cut.has_value() && !flags.angle_cut;
    bool any_resident = false;
    for (auto &g : impl_->groups) {
        g.resident.runs.clear();
        g.visible_byte_offset = impl_->visible_instances.size() * sizeof(InstanceGpu);
        if (g.all_hidden) {
            g.visible_count = 0;
            continue;
        }

        const bool is_detail = g.lod_role == Impl::LodRole::Detail;
        const bool is_proxy = g.lod_role == Impl::LodRole::Proxy;
        // Whole-group skips: with per-distance LOD off, the Proxy side never
        // draws (detail everywhere); the force debug pins the opposite (hull
        // everywhere) and drops the Detail side. In between, both sides draw and
        // each instance decides per representation below.
        if (is_proxy && !flags.lod_hull_enable && !flags.lod_hull_force) {
            g.visible_count = 0;
            continue;
        }
        if (is_detail && flags.lod_hull_force) {
            g.visible_count = 0;
            continue;
        }

        // The shadow pass preserves placement order. Equal counts guarantee
        // that no hidden or cut placements were removed from its buffer.
        // Selected placements need per-frame flags in the transient buffer.
        if (resident_available && !g.any_selected &&
            static_cast<size_t>(g.caster_count) == g.instances.size() &&
            g.resident.collect(g.bounds_min, g.bounds_max, planes)) {
            g.visible_count = g.resident.count;
            any_resident |= g.visible_count != 0;
            continue;
        }
        const size_t start_count = impl_->visible_instances.size();
        auto appendInstance = [&](size_t i, const WireLodBounds &wire, float distanceFade = 0.f) {
            if (g.display[i] == Impl::Display::Hidden ||
                aabbOutsideFrustum(g.bounds_min[i], g.bounds_max[i], planes)) {
                return;
            }
            if (flags.angle_cut &&
                aabbFullyInsideAngleCut(g.bounds_min[i], g.bounds_max[i], cut_start, cut_end)) {
                return;
            }
            const float wireFade =
                std::max(distanceFade,
                         wireLodFade(wire, view, proj, fb_width_f, static_cast<float>(fb_height),
                                     wirePerspective, camera.near_plane));
            if (wireFade >= 1.f) {
                return;
            }
            float fade = 0.f;
            if (is_detail || is_proxy) {
                if (flags.lod_hull_force) {
                    fade = 1.f;
                } else if (flags.lod_hull_enable) {
                    fade = lodFade(g.instances[i], g.local_center, g.local_radius);
                }
                // Skip instances the other representation fully owns: a fully
                // faded-in stack contributes nothing to Detail, a fully
                // faded-out one nothing to Proxy. In the band both keep it.
                if (is_detail && fade >= 1.f) {
                    return;
                }
                if (is_proxy && fade <= 0.f) {
                    return;
                }
            }
            auto transform = g.instances[i];
            // The stable hint subset remains legible as a schematic half-pixel
            // wire. Change only radial columns, preserving endpoints/length.
            const float hintScale =
                wireHintScale(wire, view, wireFocal, wirePerspective, camera.near_plane);
            transform[0] *= hintScale;
            transform[1] *= hintScale;
            const float selected =
                g.display[i] == Impl::Display::Selected ? impl_->selection_strength : 0.f;
            impl_->visible_instances.push_back(
                InstanceGpu{transform, glm::vec4{fade, wireFade, selected, 0.f}});
        };
        if (g.wire_lod.empty()) {
            const WireLodBounds noWire{};
            for (size_t i = 0; i < g.instances.size(); ++i) {
                appendInstance(i, noWire);
            }
        } else if (g.wire_index.blocks.empty()) {
            for (size_t i = 0; i < g.instances.size(); ++i) {
                const auto &wire = g.wire_lod[i];
                const float fade =
                    wire.maxDistance > 0
                        ? wireDistanceFade(wireSampleRank(wire), wirePointDistance(wire, wireEye),
                                           wire.maxDistance, wire.policy)
                        : 0;
                if (fade >= 1)
                    continue;
                appendInstance(i, wire, fade);
            }
        } else {
            for (const auto &block : g.wire_index.blocks) {
                if (aabbOutsideFrustum(block.min, block.max, planes) ||
                    (flags.angle_cut &&
                     aabbFullyInsideAngleCut(block.min, block.max, cut_start, cut_end)) ||
                    wireBlockBelowPixels(block, view, wireFocal, wirePerspective,
                                         camera.near_plane))
                    continue;
                const float fraction = wireDistanceFraction(wireBlockDistance(block, wireEye),
                                                            block.maxDistance, block.policy);
                const float upper = fraction;
                for (size_t n = block.begin; n < block.end; ++n) {
                    const size_t i = g.wire_index.order[n];
                    const float rank = g.wire_index.ranks[i];
                    if (rank >= upper)
                        break;
                    const auto &wire = g.wire_lod[i];
                    const float fade =
                        rank < wire.policy.fractions.back()
                            ? 0
                            : wireDistanceFade(rank, wirePointDistance(wire, wireEye),
                                               wire.maxDistance, wire.policy);
                    if (fade >= 1)
                        continue;
                    appendInstance(i, wire, fade);
                }
            }
        }
        g.visible_count = static_cast<uint32_t>(impl_->visible_instances.size() - start_count);
    }
    const bool indirect = impl_->prepareOcclusion(camera, view, focal_pixels, target, flags);
    impl_->last_stats.visibility_ms = stm_ms(stm_since(visibilityStart));
    if (indirect) {
        impl_->occlusion.predict(impl_->tube_plan, view_proj, impl_->last_stats.wait_ms);
    }
    const auto pass_start = stm_now();
    sg_begin_pass(pass);
    if (!indirect) {
        impl_->last_stats.wait_ms = stm_ms(stm_since(pass_start));
    }
    if (!impl_->visible_instances.empty()) {
        const size_t visible_bytes = impl_->visible_instances.size() * sizeof(InstanceGpu);
        sg_write_buffer_desc write{};
        write.src.data = {impl_->visible_instances.data(), visible_bytes};
        write.dst.buffer = impl_->instance_buf;
        sg_write_buffer_transient(write);
    } else if (!any_resident) {
        return;
    }

    scene_vs_params_t vs_params{};
    const auto &shadows = impl_->shadows;
    std::memcpy(vs_params.world_to_studio, glm::value_ptr(shadows.studio.projection.world_to_light),
                sizeof(vs_params.world_to_studio));
    std::memcpy(vs_params.world_to_wedge, glm::value_ptr(shadows.wedge.projection.world_to_light),
                sizeof(vs_params.world_to_wedge));
    std::memcpy(vs_params.view_proj, glm::value_ptr(view_proj), sizeof(vs_params.view_proj));
    // Log depth (see useLogDepth) overrides gl_Position.z in the VS to give
    // near-uniform precision on backends where reversed-Z doesn't work
    // (GLES3 today). It depends on perspective clip W as a view-distance
    // proxy, so keep orthographic on the backend's normal depth path.
    const bool log_depth = useLogDepth() && camera.projection == ProjectionMode::Perspective;
    vs_params.depth_params[0] = log_depth ? 1.0f : 0.0f;
    vs_params.depth_params[1] = camera.far_plane;
    vs_params.depth_params[2] = shadows.studio.key ? 1.f : 0.f;
    vs_params.depth_params[3] = shadows.wedge.key ? 1.f : 0.f;

    // Shader convention is "from-light direction" (light vector pointing toward
    // the surface); RenderFlags carries the toward-sun direction (matching the
    // IBL bake), so negate. w = directional light intensity (used by PBR branch
    // only; Lambert ignores).
    if (impl_->lights.studio_key) {
        flags.sun_dir = *impl_->lights.studio_key;
        flags.sun_intensity = 1.8f * impl_->lights.gain;
    }
    const glm::vec3 to_sun = glm::normalize(flags.sun_dir);
    const glm::vec4 light_dir{-to_sun, flags.sun_intensity};

    // Overdraw debug emits a constant per-fragment increment (through
    // mode_flags.z) that additive-blends into the color target. The value is
    // format-dependent so an 8-bit target doesn't clamp to 1.0 after the
    // first fragment (see overdrawColorIncrement). 0 outside overdraw mode
    // leaves the FS on its normal shading path.
    const float overdraw_increment =
        flags.overdraw ? overdrawColorIncrement(impl_->current_color_format) : 0.f;

    // Keep each stage within the 256-byte per-group budget in finalizeUpload.
    static_assert(sizeof(scene_vs_params_t) <= 256 && sizeof(scene_fs_params_t) <= 256);
    scene_fs_params_t lighting{};
    std::memcpy(lighting.studio_x, glm::value_ptr(impl_->lights.lookup[0]), 3 * sizeof(float));
    std::memcpy(lighting.studio_y, glm::value_ptr(impl_->lights.lookup[1]), 3 * sizeof(float));
    std::memcpy(lighting.studio_z, glm::value_ptr(impl_->lights.lookup[2]), 3 * sizeof(float));
    lighting.studio_x[3] = impl_->lights.gain;
    std::memcpy(lighting.wedge_light, glm::value_ptr(impl_->lights.wedge),
                sizeof(lighting.wedge_light));
    lighting.shadow_params[0] = static_cast<float>(ShadowMap::kSize);
    lighting.shadow_params[1] = sg_query_features().origin_top_left ? -1.f : 1.f;
    lighting.shadow_params[2] = shadows.studio.depthPerTexel();
    lighting.shadow_params[3] = shadows.wedge.depthPerTexel();
    sg_pipeline current_pipeline{};
    const auto drawGroup = [&](const Impl::DrawGroup &g, bool retest) {
        const bool gpu = indirect && g.tube && g.tube->first_job != g.tube->end_job;
        if ((retest && !gpu) || g.visible_count == 0) {
            return;
        }
        const auto &mesh = impl_->meshes.at(g.mesh);
        const auto inst_count = static_cast<int>(g.visible_count);
        const bool resident = !g.resident.runs.empty();
        auto mat_it = impl_->materials.find(g.material);
        const Impl::GpuMaterial gmat =
            (mat_it != impl_->materials.end()) ? mat_it->second : Impl::GpuMaterial{};

        // Overdraw debug overrides pipeline selection entirely: every group
        // draws through the additive / no-depth / no-cull overdraw pipeline
        // so the count reflects all covering fragments regardless of the
        // material's cull mode.
        sg_pipeline pipeline;
        if (flags.overdraw) {
            pipeline = impl_->pipeline_overdraw;
        } else {
            // Per-material doubleSided picks the cull pipeline by default. The
            // `cull` override is a debug knob that can force one mode globally.
            // Switch only when the pipeline actually changes; VS uniforms must
            // be reapplied after each pipeline change.
            bool use_back_cull = !g.double_sided;
            // Shader cuts do not add caps, but must still honor material culling.
            // Forcing double-sided rendering exposes both opposing faces at
            // mother/daughter interfaces and causes depth fighting. Use the
            // explicit override below when inspecting back faces is desired.
            if (flags.cull == CullOverride::ForceCull) {
                use_back_cull = true;
            } else if (flags.cull == CullOverride::ForceNoCull) {
                use_back_cull = false;
            }
            // A runtime branch around discard can still prevent hardware hidden
            // surface removal. Baked cuts have real faces and need no clipping.
            const bool discard = (flags.angle_cut && flags.shader_angle_cut) ||
                                 gmat.alpha_params.x > 0.5f || !g.wire_lod.empty() ||
                                 g.lod_role != Impl::LodRole::Normal;
            const auto &variant = discard ? impl_->general : impl_->opaque;
            pipeline = use_back_cull ? variant.back_cull : variant.no_cull;
        }
        if (pipeline.id != current_pipeline.id) {
            sg_apply_pipeline(pipeline);
            sg_apply_uniforms(UB_scene_vs_params, SG_RANGE(vs_params));
            current_pipeline = pipeline;
        }

        scene_fs_params_t fs_params = lighting;
        std::memcpy(fs_params.base_color, glm::value_ptr(gmat.base_color),
                    sizeof(fs_params.base_color));
        std::memcpy(fs_params.light_dir, glm::value_ptr(light_dir), sizeof(fs_params.light_dir));
        const float shader_cut_start = glm::radians(flags.angle_cut_start_deg);
        const float shader_cut_end = glm::radians(flags.angle_cut_end_deg);
        const bool large_cut = angleSpan(shader_cut_start, shader_cut_end) > 0.5f * kTau;
        // cut_params.z selects the LOD cross-fade dither half for this draw:
        // 1 = detail slabs, 2 = hull proxy, 0 = neither (Normal groups). The FS
        // dithers the two halves complementarily against a shared threshold; at
        // fade 0/1 the discard is a no-op, so this is safe even when LOD is off.
        const float lod_dither_role = g.lod_role == Impl::LodRole::Detail  ? 1.f
                                      : g.lod_role == Impl::LodRole::Proxy ? 2.f
                                                                           : 0.f;
        // cut_params.w carries the material-stack prefilter's band-width dial
        // (material_prefilter_band) -- global, like the angle-cut fields
        // above it, so this vec4 is the natural spare slot rather than adding
        // a whole new uniform for one float.
        const glm::vec4 cut_params{(flags.angle_cut && flags.shader_angle_cut) ? 1.f : 0.f,
                                   large_cut ? 1.f : 0.f, lod_dither_role,
                                   flags.material_prefilter_band};
        const glm::vec4 cut_start_vec{std::cos(shader_cut_start), std::sin(shader_cut_start), 0.f,
                                      0.f};
        const glm::vec4 cut_end_vec{std::cos(shader_cut_end), std::sin(shader_cut_end), 0.f, 0.f};
        std::memcpy(fs_params.cut_params, glm::value_ptr(cut_params), sizeof(fs_params.cut_params));
        std::memcpy(fs_params.cut_start, glm::value_ptr(cut_start_vec),
                    sizeof(fs_params.cut_start));
        std::memcpy(fs_params.cut_end, glm::value_ptr(cut_end_vec), sizeof(fs_params.cut_end));
        std::memcpy(fs_params.material_mr, glm::value_ptr(gmat.mr), sizeof(fs_params.material_mr));
        fs_params.material_mr[2] = flags.material_prefilter_metallic;
        const float prefilter_max_lod =
            std::max(0.f, static_cast<float>(impl_->ibl.prefilter_mip_count - 1));
        const glm::vec4 mode_flags{flags.enable_pbr ? 1.f : 0.f, prefilter_max_lod,
                                   overdraw_increment, flags.material_prefilter ? 1.f : 0.f};
        std::memcpy(fs_params.mode_flags, glm::value_ptr(mode_flags), sizeof(fs_params.mode_flags));
        // Per-mesh material-stack prefilter: average color + band width. w == 0
        // (untagged mesh) makes the scene FS skip the blend regardless of the
        // enable flag above.
        const glm::vec4 stack_prefilter{mesh.stack_avg_color,
                                        mesh.stack_feature_size * flags.material_prefilter_scale};
        std::memcpy(fs_params.stack_prefilter, glm::value_ptr(stack_prefilter),
                    sizeof(fs_params.stack_prefilter));
        const glm::vec3 eye = camera.eye();
        const glm::vec4 cam_pos{eye.x, eye.y, eye.z, 0.f};
        std::memcpy(fs_params.camera_pos, glm::value_ptr(cam_pos), sizeof(fs_params.camera_pos));
        std::memcpy(fs_params.emissive, glm::value_ptr(gmat.emissive), sizeof(fs_params.emissive));
        std::memcpy(fs_params.alpha_params, glm::value_ptr(gmat.alpha_params),
                    sizeof(fs_params.alpha_params));
        sg_apply_uniforms(UB_scene_fs_params, SG_RANGE(fs_params));

        sg_bindings bind{};
        bind.vertex_buffers[1] = resident ? impl_->shadow_instances : impl_->instance_buf;
        bind.vertex_buffer_offsets[1] =
            resident ? g.caster_offset : static_cast<int>(g.visible_byte_offset);
        bind.views[VIEW_scene_tex_irradiance] = impl_->ibl.irradiance_view;
        bind.views[VIEW_scene_tex_prefilter] = impl_->ibl.prefilter_view;
        bind.views[VIEW_scene_tex_brdf_lut] = impl_->ibl.brdf_lut_view;
        bind.samplers[SMP_scene_smp_cube] = impl_->ibl.cube_sampler;
        bind.samplers[SMP_scene_smp_lut] = impl_->ibl.lut_sampler;
        bind.views[VIEW_scene_tex_studio_shadow] = shadows.view(shadows.studio);
        bind.views[VIEW_scene_tex_wedge_shadow] = shadows.view(shadows.wedge);
        bind.samplers[SMP_scene_smp_shadow] = shadows.sampler();
        const auto bindMesh = [&](const GpuMesh &geometry) {
            bind.vertex_buffers[0] = geometry.vbuf;
            bind.vertex_buffer_offsets[0] = geometry.vertex_offset;
            bind.index_buffer = geometry.ibuf;
            bind.index_buffer_offset = geometry.index_offset;
        };
        auto &stats = impl_->last_stats;
        if (!retest) {
            stats.instances += g.visible_count;
        }
        if (gpu) {
            for (size_t i = g.tube->first_job; i < g.tube->end_job; ++i) {
                const auto &job = impl_->tube_plan.jobs[i];
                const auto &geometry = job.index_count == mesh.index_count ? mesh : g.tube->proxy;
                bindMesh(geometry);
                impl_->occlusion.draw(bind, i, job.destination);
                ++stats.draw_calls;
                ++stats.indirect_draw_calls;
                if (!retest) {
                    stats.triangles += geometry.triangle_count * (job.end - job.first);
                }
            }
            return;
        }
        const GpuMesh *bound = nullptr;
        const auto draw = [&](int first, int count, bool coarse) {
            const auto &geometry = coarse ? g.tube->proxy : mesh;
            if (bound != &geometry) {
                bindMesh(geometry);
                sg_apply_bindings(&bind);
                bound = &geometry;
            }
            sg_draw_ex(0, static_cast<int>(geometry.index_count), count, 0, first);
            ++stats.draw_calls;
            stats.triangles += geometry.triangle_count * static_cast<uint64_t>(count);
        };
        if (resident) {
            for (const auto &run : g.resident.runs) {
                if (flags.motion_tube_lod && g.tube) {
                    g.tube->resident.visit(run.first, run.count, draw);
                } else {
                    draw(run.first, run.count, false);
                }
            }
        } else {
            draw(0, inst_count, g.tube && g.tube->lod.coarse);
        }
    };
    for (const auto &g : impl_->groups) {
        drawGroup(g, false);
    }
    if (indirect) {
        // Store the first pass before sampling depth. Resume both attachments
        // without a clear so recovered tubes depth-test against this same view.
        sg_end_pass();
        impl_->occlusion.retest(target);
        auto resume = pass;
        resume.label = "tube_recovery";
        resume.action.colors[0].load_action = SG_LOADACTION_LOAD;
        resume.action.depth.load_action = SG_LOADACTION_LOAD;
        sg_begin_pass(resume);
        current_pipeline = {};
        for (auto i : impl_->tube_groups) {
            drawGroup(impl_->groups[i], true);
        }
    }
}

SceneRenderer::FrameStats SceneRenderer::lastFrameStats() const { return impl_->last_stats; }

bool SceneRenderer::worldBounds(glm::vec3 &min, glm::vec3 &max) const {
    if (!impl_->has_bounds) {
        return false;
    }
    min = impl_->bounds_min;
    max = impl_->bounds_max;
    return true;
}

uint32_t SceneRenderer::meshAssetCount() const {
    return static_cast<uint32_t>(impl_->meshes.size());
}
uint32_t SceneRenderer::nodeCount() const { return impl_->node_count; }
uint64_t SceneRenderer::triangleCount() const { return impl_->triangle_count; }

sg_view SceneRenderer::iblPrefilterView() const { return impl_->ibl.prefilter_view; }

sg_sampler SceneRenderer::iblCubeSampler() const { return impl_->ibl.cube_sampler; }

} // namespace nodehammer::viewer
