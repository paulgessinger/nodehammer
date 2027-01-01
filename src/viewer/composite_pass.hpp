#pragma once

#include <viewer/event_animation.hpp>
#include <viewer/render_quality.hpp>

#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>
#include <sokol_gfx.h>

namespace nodehammer::viewer {

class AoPass;
struct AoRenderTarget;
struct SceneRenderTarget;

/// Fullscreen composite of the offscreen scene target into the swapchain
/// or a running average. Optionally renders a depth debug view selected by
/// `DebugView`. No depth, no cull. Owns a tiny static VBO with three NDC
/// positions for the fullscreen triangle (a real vertex attribute, vs
/// synthesising from gl_VertexIndex, avoids a WebGL2 attrib-0 emulation
/// warning).
class CompositePass {
  public:
    CompositePass();
    ~CompositePass();
    CompositePass(const CompositePass &) = delete;
    CompositePass &operator=(const CompositePass &) = delete;

    /// Build the shader and pipelines. Must be called once after sg_setup.
    /// Idempotent.
    void initialize();

    /// Release the shader and pipelines. Must be called before sg_shutdown.
    /// Idempotent.
    void release();

    /// Color attachment format for progressive AA, or SG_PIXELFORMAT_NONE
    /// when the accumulation pipeline is unavailable.
    [[nodiscard]] sg_pixel_format accumulationFormat() const { return accumulation_format_; }

    /// Prepare a color-only pass at scene resolution for display-space overlays.
    [[nodiscard]] bool prepareDisplay(sg_pixel_format format);

    /// Issue the composite draw inside the currently-bound pass. The caller
    /// supplies camera near/far so the linearized-depth view can map to a
    /// uniform [0,1] gradient. `quality` carries the debug-view selector and
    /// FXAA / AO toggles; future composite-FS features (bloom, dither) plug
    /// in here without further signature churn.
    ///
    /// `ao_target` and `ao_pass` provide the AO map binding. When
    /// `quality.enable_ao` is false, the composite samples `ao_pass`'s 1×1
    /// white dummy so the pipeline's binding contract stays valid without a
    /// second pipeline variant. AO is applied here, current-frame, as a
    /// single scalar multiply on the AO map's R channel (the scene shader no
    /// longer consumes AO — see scene.glsl).
    ///
    /// `background_env` and `env_sampler` bind the IBL prefilter cubemap so
    /// background pixels (depth = clear) can sample the same baked sky the
    /// scene specular uses. `inv_view_proj` and `camera_pos` reconstruct
    /// world-space view directions for that sample.
    ///
    /// `accumulation_sample` is zero for the swapchain or the 1-based sample
    /// number for a single-sample, color-only accumulation pass. Clear the
    /// target to opaque black on sample 1 and load it on subsequent samples.
    /// BeforeOverlays resolves detector lighting and background without FXAA.
    /// Pass the resulting display view after overlays for final AA and effects.
    enum class Stage { Scene, BeforeOverlays, AfterOverlays };
    void draw(const SceneRenderTarget &scene_target, const AoRenderTarget &ao_target,
              const AoPass &ao_pass, const RenderQualitySettings &quality, float near_plane,
              float far_plane, sg_view background_env, sg_sampler env_sampler,
              const glm::mat4 &inv_view_proj, const glm::vec3 &camera_pos,
              int accumulation_sample = 0, CollisionLight light = {}, Stage stage = Stage::Scene,
              sg_view display = {});

  private:
    sg_shader shader_{};
    sg_pipeline pipeline_{};
    sg_pipeline display_pipeline_{};
    sg_pixel_format display_format_{SG_PIXELFORMAT_NONE};
    sg_pipeline accumulation_pipeline_{};
    sg_pixel_format accumulation_format_{SG_PIXELFORMAT_NONE};
    sg_buffer vbuf_{};
    bool initialized_{false};
};

} // namespace nodehammer::viewer
