#include "shadow_map.hpp"
#include <viewer/scene_instances.hpp>

#include <glm/gtc/type_ptr.hpp>
#include <ir/render.hpp>

#include <array>
#include <cstddef>
#include <cstring>
#include <utility>

#include "shadow.glsl.h"

namespace nodehammer::viewer {

void ShadowPass::initialize() {
    if (dummy_.id != SG_INVALID_ID) {
        return;
    }

    // Zero is the far plane for reversed depth. R32F also satisfies the
    // unfilterable-float binding used for the real depth map on WebGPU.
    constexpr float far_depth = 0.f;
    sg_image_desc image{};
    image.width = image.height = 1;
    image.pixel_format = SG_PIXELFORMAT_R32F;
    image.data = SG_RANGE(far_depth);
    image.label = "shadow_map_dummy";
    dummy_ = sg_make_image(&image);
    if (sg_query_image_state(dummy_) != SG_RESOURCESTATE_VALID) {
        release();
        return;
    }
    sg_view_desc view{};
    view.texture.image = dummy_;
    view.label = "shadow_map_dummy_view";
    dummy_view_ = sg_make_view(&view);

    sg_sampler_desc sampler{};
    sampler.min_filter = sampler.mag_filter = sampler.mipmap_filter = SG_FILTER_NEAREST;
    sampler.wrap_u = sampler.wrap_v = sampler.wrap_w = SG_WRAP_CLAMP_TO_EDGE;
    sampler.label = "shadow_map_sampler";
    sampler_ = sg_make_sampler(&sampler);
    if (sg_query_view_state(dummy_view_) != SG_RESOURCESTATE_VALID ||
        sg_query_sampler_state(sampler_) != SG_RESOURCESTATE_VALID) {
        release();
    }
}

void ShadowPass::createPipeline() {
    shader_ = sg_make_shader(shadow_shadow_shader_desc(sg_query_backend()));
    if (sg_query_shader_state(shader_) != SG_RESOURCESTATE_VALID) {
        return;
    }
    sg_pipeline_desc desc{};
    desc.shader = shader_;
    desc.layout.buffers[0].stride = static_cast<int>(sizeof(ir::render::Vertex));
    desc.layout.buffers[1].stride = static_cast<int>(sizeof(InstanceGpu));
    desc.layout.buffers[1].step_func = SG_VERTEXSTEP_PER_INSTANCE;
    auto &attrs = desc.layout.attrs;
    attrs[ATTR_shadow_shadow_a_position].format = SG_VERTEXFORMAT_FLOAT3;
    attrs[ATTR_shadow_shadow_a_position].offset = offsetof(ir::render::Vertex, position);
    constexpr std::array columns{ATTR_shadow_shadow_inst0, ATTR_shadow_shadow_inst1,
                                 ATTR_shadow_shadow_inst2, ATTR_shadow_shadow_inst3};
    for (std::size_t i = 0; i < columns.size(); ++i) {
        auto &attr = attrs[columns[i]];
        attr.buffer_index = 1;
        attr.format = SG_VERTEXFORMAT_FLOAT4;
        attr.offset = static_cast<int>(i * sizeof(glm::vec4));
    }
    desc.index_type = SG_INDEXTYPE_UINT32;
    desc.cull_mode = SG_CULLMODE_NONE;
    desc.sample_count = 1;
    // Sokol's WebGPU backend omits the fragment stage on a depth-only
    // pipeline. Keep it active for the live wedge discard without storing color.
    desc.colors[0].pixel_format = SG_PIXELFORMAT_R8;
    desc.colors[0].write_mask = SG_COLORMASK_NONE;
    desc.depth.pixel_format = SG_PIXELFORMAT_DEPTH;
    desc.depth.compare = SG_COMPAREFUNC_GREATER_EQUAL;
    desc.depth.write_enabled = true;
    desc.label = "shadow_map_pipeline";
    pipeline_ = sg_make_pipeline(&desc);
}

bool ShadowMap::create() {
    sg_image_desc image{};
    image.usage.depth_stencil_attachment = true;
    image.width = image.height = kSize;
    image.pixel_format = SG_PIXELFORMAT_DEPTH;
    image.sample_count = 1;
    image.label = "shadow_map_depth";
    depth = sg_make_image(&image);
    if (sg_query_image_state(depth) != SG_RESOURCESTATE_VALID) {
        clear();
        return false;
    }
    sg_view_desc att{};
    att.depth_stencil_attachment.image = depth;
    att.label = "shadow_map_attachment";
    attachment = sg_make_view(&att);
    sg_view_desc tex{};
    tex.texture.image = depth;
    tex.label = "shadow_map_texture";
    texture = sg_make_view(&tex);
    if (sg_query_view_state(attachment) != SG_RESOURCESTATE_VALID ||
        sg_query_view_state(texture) != SG_RESOURCESTATE_VALID) {
        clear();
        return false;
    }
    return true;
}

bool ShadowPass::begin(ShadowMap &map, glm::vec4 cut_start_end, bool clip, bool large_cut) {
    constexpr int size = ShadowMap::kSize;
    if (dummy_.id == SG_INVALID_ID || size > sg_query_limits().max_image_size_2d) {
        return false;
    }
    // Avoid compiling a second geometry pipeline for users without shadows.
    if (shader_.id == SG_INVALID_ID) {
        createPipeline();
    }
    if (sg_query_pipeline_state(pipeline_) != SG_RESOURCESTATE_VALID) {
        return false;
    }
    if (scratch_.color.id == SG_INVALID_ID &&
        !scratch_.create(size, size, SG_PIXELFORMAT_R8, "shadow_map_scratch")) {
        return false;
    }
    if (map.depth.id == SG_INVALID_ID && !map.create()) {
        return false;
    }

    sg_pass pass{};
    pass.attachments.colors[0] = scratch_.color_attachment_view;
    pass.action.colors[0].load_action = SG_LOADACTION_DONTCARE;
    pass.action.colors[0].store_action = SG_STOREACTION_DONTCARE;
    pass.attachments.depth_stencil = map.attachment;
    pass.action.depth.load_action = SG_LOADACTION_CLEAR;
    pass.action.depth.clear_value = 0.f;
    pass.action.depth.store_action = SG_STOREACTION_STORE;
    pass.label = &map == &studio ? "studio_shadow_pass" : "wedge_shadow_pass";
    sg_begin_pass(&pass);
    sg_apply_pipeline(pipeline_);

    const auto backend = sg_query_backend();
    const bool gl = backend == SG_BACKEND_GLCORE || backend == SG_BACKEND_GLES3;
    shadow_shadow_vs_params_t vs{};
    std::memcpy(vs.world_to_light, glm::value_ptr(map.projection.world_to_light),
                sizeof(vs.world_to_light));
    vs.depth_params[0] = gl ? 1.f : 0.f;
    sg_apply_uniforms(UB_shadow_shadow_vs_params, SG_RANGE(vs));
    shadow_shadow_fs_params_t fs{};
    std::memcpy(fs.cut_start_end, glm::value_ptr(cut_start_end), sizeof(fs.cut_start_end));
    fs.cut_params[0] = clip ? 1.f : 0.f;
    fs.cut_params[1] = large_cut ? 1.f : 0.f;
    sg_apply_uniforms(UB_shadow_shadow_fs_params, SG_RANGE(fs));
    return true;
}

void ShadowMap::clear() {
    key.reset();
    if (depth.id == SG_INVALID_ID) {
        return;
    }
    sg_destroy_view(std::exchange(texture, {}));
    sg_destroy_view(std::exchange(attachment, {}));
    sg_destroy_image(std::exchange(depth, {}));
}

void ShadowPass::clear() {
    studio.clear();
    wedge.clear();
    scratch_.destroy();
}

void ShadowPass::release() {
    clear();
    if (dummy_.id == SG_INVALID_ID) {
        return;
    }
    sg_destroy_pipeline(std::exchange(pipeline_, {}));
    sg_destroy_shader(std::exchange(shader_, {}));
    sg_destroy_sampler(std::exchange(sampler_, {}));
    sg_destroy_view(std::exchange(dummy_view_, {}));
    sg_destroy_image(std::exchange(dummy_, {}));
}

} // namespace nodehammer::viewer
