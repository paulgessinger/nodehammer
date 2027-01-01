#include "blit_pass.hpp"

#include "ao_render_target.hpp"
#include "backend_caps.hpp"
#include "scene_render_target.hpp"

// sokol-shdc emits a reflection helper that calls strcmp; pull in <cstring>
// before the generated header so the TU compiles standalone.
#include <cstring>
#include <stdexcept>

#include "blit.glsl.h"

namespace nodehammer::viewer {

BlitPass::BlitPass() = default;
BlitPass::~BlitPass() = default;

void BlitPass::initialize() {
    if (initialized_) {
        return;
    }
    shader_ = sg_make_shader(blit_blit_shader_desc(sg_query_backend()));

    // Fullscreen triangle in NDC. Bound at vertex_buffers[0] so attribute 0 has
    // an enabled array — WebGL2 otherwise warns about expensive emulation (see
    // composite_pass.cpp for the long form).
    static const float fullscreen_tri[6] = {
        -1.0f, -1.0f, 3.0f, -1.0f, -1.0f, 3.0f,
    };
    sg_buffer_desc bdesc{};
    bdesc.usage.vertex_buffer = true;
    bdesc.data = SG_RANGE(fullscreen_tri);
    bdesc.label = "blit_fullscreen_tri";
    vbuf_ = sg_make_buffer(&bdesc);

    // NEAREST so the 1:1 copy is exact (no half-texel interpolation).
    sg_sampler_desc sdesc{};
    sdesc.min_filter = SG_FILTER_NEAREST;
    sdesc.mag_filter = SG_FILTER_NEAREST;
    sdesc.mipmap_filter = SG_FILTER_NEAREST;
    sdesc.wrap_u = SG_WRAP_CLAMP_TO_EDGE;
    sdesc.wrap_v = SG_WRAP_CLAMP_TO_EDGE;
    sdesc.wrap_w = SG_WRAP_CLAMP_TO_EDGE;
    sdesc.label = "blit_sampler";
    sampler_ = sg_make_sampler(&sdesc);

    // Targets the swapchain defaults (color/depth format + sample count), like
    // CompositePass — no explicit pixel_format so the env defaults apply.
    sg_pipeline_desc pdesc{};
    pdesc.shader = shader_;
    pdesc.layout.buffers[0].stride = static_cast<int>(sizeof(float) * 2);
    pdesc.layout.attrs[ATTR_blit_blit_a_pos].buffer_index = 0;
    pdesc.layout.attrs[ATTR_blit_blit_a_pos].format = SG_VERTEXFORMAT_FLOAT2;
    pdesc.layout.attrs[ATTR_blit_blit_a_pos].offset = 0;
    pdesc.primitive_type = SG_PRIMITIVETYPE_TRIANGLES;
    pdesc.cull_mode = SG_CULLMODE_NONE;
    pdesc.depth.write_enabled = false;
    pdesc.depth.compare = SG_COMPAREFUNC_ALWAYS;
    pdesc.color_count = 1;
    pdesc.label = "blit_pipeline";
    pipeline_ = sg_make_pipeline(&pdesc);

    initialized_ = true;
}

void BlitPass::release() {
    if (!initialized_) {
        return;
    }
    sg_destroy_pipeline(ao_pipeline_);
    ao_pipeline_ = {};
    if (xray_pipeline_.id != SG_INVALID_ID) {
        sg_destroy_pipeline(xray_pipeline_);
        xray_pipeline_ = {};
    }
    if (xray_shader_.id != SG_INVALID_ID) {
        sg_destroy_shader(xray_shader_);
        xray_shader_ = {};
    }
    if (pipeline_.id != SG_INVALID_ID) {
        sg_destroy_pipeline(pipeline_);
        pipeline_ = sg_pipeline{};
    }
    if (sampler_.id != SG_INVALID_ID) {
        sg_destroy_sampler(sampler_);
        sampler_ = sg_sampler{};
    }
    if (vbuf_.id != SG_INVALID_ID) {
        sg_destroy_buffer(vbuf_);
        vbuf_ = sg_buffer{};
    }
    if (shader_.id != SG_INVALID_ID) {
        sg_destroy_shader(shader_);
        shader_ = sg_shader{};
    }
    initialized_ = false;
}

void BlitPass::draw(sg_view src_view) {
    if (!initialized_ || pipeline_.id == SG_INVALID_ID || src_view.id == SG_INVALID_ID) {
        return;
    }

    blit(pipeline_, src_view, sampler_, false, false);
}

bool BlitPass::applyAo(const SceneRenderTarget &scene, const AoRenderTarget &ao, bool studio) {
    if (!ao_pipeline_.id || ao_format_ != scene.color_format) {
        sg_pipeline_desc desc{};
        desc.shader = shader_;
        desc.layout.attrs[ATTR_blit_blit_a_pos].format = SG_VERTEXFORMAT_FLOAT2;
        desc.depth.pixel_format = scene.depth_format;
        desc.depth.compare = SG_COMPAREFUNC_ALWAYS;
        desc.depth.write_enabled = false;
        desc.sample_count = 1;
        auto &color = desc.colors[0];
        color.pixel_format = scene.color_format;
        color.write_mask = SG_COLORMASK_RGB;
        color.blend.enabled = true;
        color.blend.src_factor_rgb = SG_BLENDFACTOR_ZERO;
        color.blend.dst_factor_rgb = SG_BLENDFACTOR_SRC_COLOR;
        desc.label = "detector_ao_blit";
        sg_destroy_pipeline(ao_pipeline_);
        ao_pipeline_ = sg_make_pipeline(&desc);
        ao_format_ = scene.color_format;
    }
    if (sg_query_pipeline_state(ao_pipeline_) != SG_RESOURCESTATE_VALID) {
        return false;
    }
    blit(ao_pipeline_, ao.color_texture_view, ao.sampler, true, studio);
    return true;
}

void BlitPass::blit(sg_pipeline pipeline, sg_view src_view, sg_sampler sampler, bool ao,
                    bool studio) {
    sg_apply_pipeline(pipeline);

    sg_bindings bind{};
    bind.vertex_buffers[0] = vbuf_;
    bind.views[VIEW_blit_src] = src_view;
    bind.samplers[SMP_blit_smp] = sampler;
    sg_apply_bindings(&bind);

    blit_blit_params_t params{};
    // Flip V on top-left-origin backends (Metal/D3D/WGPU) — the present-cache is
    // an offscreen texture, sampled into the swapchain exactly like the composite
    // samples the offscreen scene target.
    params.params[0] = sg_query_features().origin_top_left ? 1.0f : 0.0f;
    params.params[1] = ao ? 1.f : 0.f;
    params.params[2] = studio ? 0.14f : 0.f;
    sg_range u{&params, sizeof(params)};
    sg_apply_uniforms(UB_blit_blit_params, &u);

    sg_draw(0, 3, 1);
}

void BlitPass::drawXray(const SceneRenderTarget &src) {
    if (xray_shader_.id == SG_INVALID_ID) {
        xray_shader_ = sg_make_shader(blit_xray_shader_desc(sg_query_backend()));
        if (sg_query_shader_state(xray_shader_) != SG_RESOURCESTATE_VALID) {
            sg_destroy_shader(xray_shader_);
            xray_shader_ = {};
            throw std::runtime_error("X-ray shader creation failed");
        }
    }
    if (xray_pipeline_.id == SG_INVALID_ID || xray_format_ != src.color_format) {
        sg_pipeline_desc desc{};
        desc.shader = xray_shader_;
        desc.layout.buffers[0].stride = sizeof(float) * 2;
        desc.layout.attrs[ATTR_blit_xray_a_pos].format = SG_VERTEXFORMAT_FLOAT2;
        // Strict complement of the ordinary depth test. Preserve the detector
        // depth for subsequent visible geometry and sky classification.
        desc.depth.write_enabled = false;
        desc.depth.compare = useReversedZ() ? SG_COMPAREFUNC_LESS : SG_COMPAREFUNC_GREATER;
        desc.colors[0].pixel_format = src.color_format;
        auto &blend = desc.colors[0].blend;
        blend.enabled = true;
        blend.src_factor_rgb = SG_BLENDFACTOR_SRC_ALPHA;
        blend.dst_factor_rgb = SG_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
        blend.src_factor_alpha = SG_BLENDFACTOR_ONE;
        blend.dst_factor_alpha = SG_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
        desc.label = "event_xray_blit";
        const auto pipeline = sg_make_pipeline(&desc);
        if (sg_query_pipeline_state(pipeline) != SG_RESOURCESTATE_VALID) {
            sg_destroy_pipeline(pipeline);
            throw std::runtime_error("X-ray pipeline creation failed");
        }
        sg_destroy_pipeline(xray_pipeline_);
        xray_pipeline_ = pipeline;
        xray_format_ = src.color_format;
    }
    sg_apply_pipeline(xray_pipeline_);
    sg_bindings bind{};
    bind.vertex_buffers[0] = vbuf_;
    bind.views[VIEW_blit_xray_color] = src.color_texture_view;
    bind.views[VIEW_blit_xray_depth] = src.depth_texture_view;
    bind.samplers[SMP_blit_xray_smp] = sampler_;
    sg_apply_bindings(&bind);
    sg_draw(0, 3, 1);
}

} // namespace nodehammer::viewer
