#include "composite_pass.hpp"

#include <viewer/backend_caps.hpp>

#include "ao_pass.hpp"
#include "ao_render_target.hpp"
#include "scene_render_target.hpp"

// sokol-shdc emits a reflection helper that calls strcmp; pull in <cstring>
// before the generated header so the TU compiles standalone.
#include <cmath>
#include <cstring>

#include <glm/gtc/type_ptr.hpp>

#include "composite.glsl.h"

namespace nodehammer::viewer {

namespace {
// Prefer half floats so small contributions survive successive blends.
sg_pixel_format pickAccumulationFormat() {
    const sg_pixel_format candidates[] = {
        SG_PIXELFORMAT_RGBA16F,
        sg_query_desc().environment.defaults.color_format,
        SG_PIXELFORMAT_RGBA8,
    };
    for (const auto format : candidates) {
        if (format <= SG_PIXELFORMAT_NONE) {
            continue;
        }
        const auto info = sg_query_pixelformat(format);
        if (info.render && info.blend && info.sample && info.filter) {
            return format;
        }
    }
    return SG_PIXELFORMAT_NONE;
}

// FXAA edge-search step budget per quality preset. The FS loops to the Ultra
// count (compile-time bound in composite.glsl) and bails early at this value.
int fxaaMaxSteps(FxaaQualityPreset preset) {
    switch (preset) {
    case FxaaQualityPreset::Low:
        return 4;
    case FxaaQualityPreset::Medium:
        return 8;
    case FxaaQualityPreset::High:
        return 10;
    case FxaaQualityPreset::Ultra:
        return 12;
    }
    return 10;
}
} // namespace

CompositePass::CompositePass() = default;

CompositePass::~CompositePass() = default;

void CompositePass::initialize() {
    if (initialized_) {
        return;
    }
    shader_ = sg_make_shader(composite_composite_shader_desc(sg_query_backend()));

    // Fullscreen triangle in NDC. Bound at vertex_buffers[0] so attribute 0
    // has an enabled array — WebGL2 otherwise warns about expensive emulation.
    static const float fullscreen_tri[6] = {
        -1.0f, -1.0f, 3.0f, -1.0f, -1.0f, 3.0f,
    };
    sg_buffer_desc bdesc{};
    bdesc.usage.vertex_buffer = true;
    bdesc.data = SG_RANGE(fullscreen_tri);
    bdesc.label = "composite_fullscreen_tri";
    vbuf_ = sg_make_buffer(&bdesc);

    sg_pipeline_desc pdesc{};
    pdesc.shader = shader_;
    pdesc.layout.buffers[0].stride = static_cast<int>(sizeof(float) * 2);
    pdesc.layout.attrs[ATTR_composite_composite_a_pos].buffer_index = 0;
    pdesc.layout.attrs[ATTR_composite_composite_a_pos].format = SG_VERTEXFORMAT_FLOAT2;
    pdesc.layout.attrs[ATTR_composite_composite_a_pos].offset = 0;
    pdesc.primitive_type = SG_PRIMITIVETYPE_TRIANGLES;
    pdesc.cull_mode = SG_CULLMODE_NONE;
    // Composite writes color only; the swapchain pass owns its own depth
    // attachment and we don't write into it.
    pdesc.depth.write_enabled = false;
    pdesc.depth.compare = SG_COMPAREFUNC_ALWAYS;
    pdesc.color_count = 1;
    pdesc.label = "composite_pipeline";
    pipeline_ = sg_make_pipeline(&pdesc);

    // Fixed-function blending computes (1 - 1/N) * history + sample / N.
    // Keep the opaque alpha from the first clear for the final blit.
    const auto format = pickAccumulationFormat();
    if (format != SG_PIXELFORMAT_NONE) {
        pdesc.depth.pixel_format = SG_PIXELFORMAT_NONE;
        pdesc.sample_count = 1;
        auto &color = pdesc.colors[0];
        color.pixel_format = format;
        color.write_mask = SG_COLORMASK_RGB;
        color.blend.enabled = true;
        color.blend.src_factor_rgb = SG_BLENDFACTOR_SRC_ALPHA;
        color.blend.dst_factor_rgb = SG_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
        pdesc.label = "composite_accumulation_pipeline";
        accumulation_pipeline_ = sg_make_pipeline(&pdesc);
        if (sg_query_pipeline_state(accumulation_pipeline_) == SG_RESOURCESTATE_VALID) {
            accumulation_format_ = format;
        }
    }

    initialized_ = true;
}

bool CompositePass::prepareDisplay(sg_pixel_format format) {
    if (format != display_format_) {
        sg_destroy_pipeline(display_pipeline_);
        sg_pipeline_desc desc{};
        desc.shader = shader_;
        desc.layout.attrs[ATTR_composite_composite_a_pos].format = SG_VERTEXFORMAT_FLOAT2;
        desc.depth.pixel_format = SG_PIXELFORMAT_NONE;
        desc.colors[0].pixel_format = format;
        desc.sample_count = 1;
        desc.label = "detector_display";
        display_pipeline_ = sg_make_pipeline(&desc);
        display_format_ = format;
    }
    return sg_query_pipeline_state(display_pipeline_) == SG_RESOURCESTATE_VALID;
}

void CompositePass::release() {
    if (!initialized_) {
        return;
    }
    sg_destroy_pipeline(display_pipeline_);
    display_pipeline_ = {};
    display_format_ = SG_PIXELFORMAT_NONE;
    if (pipeline_.id != SG_INVALID_ID) {
        sg_destroy_pipeline(pipeline_);
        pipeline_ = sg_pipeline{};
    }
    if (accumulation_pipeline_.id != SG_INVALID_ID) {
        sg_destroy_pipeline(accumulation_pipeline_);
        accumulation_pipeline_ = sg_pipeline{};
        accumulation_format_ = SG_PIXELFORMAT_NONE;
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

void CompositePass::draw(const SceneRenderTarget &scene_target, const AoRenderTarget &ao_target,
                         const AoPass &ao_pass, const RenderQualitySettings &quality,
                         float near_plane, float far_plane, sg_view background_env,
                         sg_sampler env_sampler, const glm::mat4 &inv_view_proj,
                         const glm::vec3 &camera_pos, int accumulation_sample, CollisionLight light,
                         Stage stage, sg_view display) {
    const bool accumulating = accumulation_sample > 0;
    if (!initialized_ || scene_target.color.id == SG_INVALID_ID ||
        (accumulating && accumulation_format_ == SG_PIXELFORMAT_NONE)) {
        return;
    }

    const bool resolve = stage == Stage::BeforeOverlays;
    const bool resolved = stage == Stage::AfterOverlays;
    sg_apply_pipeline(resolve        ? display_pipeline_
                      : accumulating ? accumulation_pipeline_
                                     : pipeline_);

    // AO binding: real AO target view+sampler when AO is on, AoPass's 1×1
    // white dummy otherwise. Keeping the binding always-valid avoids a
    // second composite pipeline variant.
    const bool ao_on = !resolved && quality.enable_ao && ao_target.color.id != SG_INVALID_ID;
    const sg_view ao_view = ao_on ? ao_target.color_texture_view : ao_pass.dummyView();
    const sg_sampler ao_sampler = ao_on ? ao_target.sampler : ao_pass.dummySampler();

    sg_bindings bind{};
    bind.vertex_buffers[0] = vbuf_;
    bind.views[VIEW_composite_scene_color] = resolved ? display : scene_target.color_texture_view;
    bind.views[VIEW_composite_scene_depth] = scene_target.depth_texture_view;
    bind.views[VIEW_composite_ao_map] = ao_view;
    bind.views[VIEW_composite_background_env] = background_env;
    bind.samplers[SMP_composite_smp_color] = scene_target.sampler;
    bind.samplers[SMP_composite_smp_depth] = scene_target.depth_sampler;
    bind.samplers[SMP_composite_smp_ao] = ao_sampler;
    bind.samplers[SMP_composite_smp_env] = env_sampler;
    sg_apply_bindings(&bind);

    composite_composite_params_t params{};
    params.mode_near_far[0] = static_cast<float>(static_cast<int>(quality.debug_view));
    params.mode_near_far[1] = near_plane;
    params.mode_near_far[2] = far_plane;
    // Flip V on top-left-origin backends (Metal/D3D/WGPU). GL backends
    // (GLCore/GLES3) share the texture's bottom-left origin with the
    // framebuffer NDC y, so the sampled image is already right-side up.
    params.mode_near_far[3] = sg_query_features().origin_top_left ? 1.0f : 0.0f;

    const float inv_w =
        (scene_target.width > 0) ? 1.0f / static_cast<float>(scene_target.width) : 0.0f;
    const float inv_h =
        (scene_target.height > 0) ? 1.0f / static_cast<float>(scene_target.height) : 0.0f;
    const auto fxaa = quality.compositeFxaa(accumulating);
    params.fxaa_params[0] = !resolve && fxaa.enabled ? 1.0f : 0.0f;
    params.fxaa_params[1] = inv_w;
    params.fxaa_params[2] = inv_h;
    params.fxaa_params[3] = accumulating ? 1.0f / static_cast<float>(accumulation_sample) : 1.0f;

    params.fxaa_quality[0] = fxaa.subpix;
    params.fxaa_quality[1] = quality.fxaa_edge_threshold;
    params.fxaa_quality[2] = quality.fxaa_edge_threshold_min;
    params.fxaa_quality[3] = static_cast<float>(fxaaMaxSteps(quality.fxaa_quality));

    // Selects the linearization branch in the FS for the linear-depth view.
    // 0 = normal-Z, 1 = reversed-Z, 2 = log-Z (mutually exclusive). Must
    // agree with the projection / pipeline / pass-action / scene-VS encoding.
    // .y carries far_plane for the log-Z pow inversion.
    const float depth_mode = useLogDepth() ? 2.0f : (useReversedZ() ? 1.0f : 0.0f);
    params.depth_params[0] = depth_mode;
    params.depth_params[1] = far_plane;
    params.depth_params[2] = 0.0f;
    params.depth_params[3] = 0.0f;

    // Exposure is applied unconditionally; tonemap is gated by the bool and
    // routed by the mode index in the shader (-1 = passthrough). Depth
    // debug views ignore both.
    const float exposure = std::exp2f(quality.exposure_stops);
    float tm_mode = -1.0f;
    if (quality.enable_tonemap) {
        switch (quality.tonemap_mode) {
        case TonemapMode::ACES:
            tm_mode = 0.0f;
            break;
        case TonemapMode::Reinhard:
            tm_mode = 1.0f;
            break;
        case TonemapMode::AgX:
            tm_mode = 2.0f;
            break;
        }
    }
    params.tonemap_params[0] = exposure;
    params.tonemap_params[1] = tm_mode;
    params.tonemap_params[2] = resolved ? 1.f : 0.f;
    params.tonemap_params[3] = 0.0f;

    // AO is applied here, current-frame: a single scalar multiply on the AO
    // map's R channel. The scene shader no longer consumes AO, so there's no
    // double-darkening to guard against.
    params.ao_params[0] = ao_on ? 1.0f : 0.0f;
    params.ao_params[1] = 0.0f;
    params.ao_params[2] = 0.0f;
    params.ao_params[3] = 0.0f;

    const auto background = quality.visibleBackground();
    params.background_params[0] = (background.mode == BackgroundMode::Sky) ? 1.0f : 0.0f;
    params.background_params[1] = background.color.at(0);
    params.background_params[2] = background.color.at(1);
    params.background_params[3] = background.color.at(2);
    std::memcpy(params.inv_view_proj, glm::value_ptr(inv_view_proj), sizeof(params.inv_view_proj));
    params.camera_pos[0] = camera_pos.x;
    params.camera_pos[1] = camera_pos.y;
    params.camera_pos[2] = camera_pos.z;
    params.camera_pos[3] = 0.0f;

    // "Look" knobs apply in linear HDR after exposure, before tonemap.
    // Defaults (1.0, 1.0) collapse to near-identity in the shader.
    params.look_params[0] = quality.contrast;
    params.look_params[1] = quality.saturation;
    params.look_params[2] = quality.sky_model == SkyModel::Studio ? 1.0f : 0.0f;
    params.look_params[3] = 0.0f;

    // Overdraw heatmap (DebugView::Overdraw). The count scale is the inverse
    // of the per-fragment increment the scene FS emitted; both derive from
    // the same scene-target color format so encode and decode agree.
    params.overdraw_params[0] = 1.0f / overdrawColorIncrement(scene_target.color_format);
    params.overdraw_params[1] = quality.overdraw_range;
    params.overdraw_params[2] = 0.0f;
    params.overdraw_params[3] = 0.0f;
    std::memcpy(params.beam, glm::value_ptr(light.beam), sizeof(params.beam));
    params.collision[0] = light.progress;
    params.collision[1] = inv_w > 0.f ? inv_h / inv_w : 1.f;

    sg_range u{&params, sizeof(params)};
    sg_apply_uniforms(UB_composite_composite_params, &u);

    sg_draw(0, 3, 1);
}

} // namespace nodehammer::viewer
