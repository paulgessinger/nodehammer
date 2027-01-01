#pragma once

#include <sokol_gfx.h>

namespace nodehammer::viewer {

struct SceneRenderTarget;
struct AoRenderTarget;

/// Fullscreen 1:1 blit of a color texture into the currently-bound pass (the
/// swapchain). Backs the "pause when static" present-cache path: a full frame
/// renders the composite + ImGui into a persistent offscreen target, then this
/// blit copies it into the swapchain; paused frames re-run only the blit so the
/// last full frame is re-presented cheaply — and a valid frame is presented
/// every time, so sokol's unconditional D3D11 Present() never scans out a stale
/// flip-model back buffer (which read as the perf plot jumping backward).
///
/// Owns its shader, pipeline, a static fullscreen-triangle VBO, and a NEAREST
/// sampler so the copy is exact at a 1:1 pixel mapping. A separate lazy
/// pipeline blends the X-ray target into the scene before compositing.
class BlitPass {
  public:
    BlitPass();
    ~BlitPass();
    BlitPass(const BlitPass &) = delete;
    BlitPass &operator=(const BlitPass &) = delete;

    /// Build the shader + pipeline + resources. Must be called once after
    /// sg_setup. Idempotent.
    void initialize();

    /// Release everything. Must be called before sg_shutdown. Idempotent.
    void release();

    /// Blit `src_view` (a sampled color texture view) full-screen into the
    /// currently-bound swapchain pass.
    void draw(sg_view src_view);

    /// Multiply detector RGB in place before overlay draws. On failure the
    /// composite pass can still apply AO to the whole scene.
    [[nodiscard]] bool applyAo(const SceneRenderTarget &scene, const AoRenderTarget &ao,
                               bool studio);

    /// Blend the nearest eligible event fragment where detector depth hides it.
    /// Must precede ordinary event draws in the matching scene target.
    void drawXray(const SceneRenderTarget &src);

  private:
    void blit(sg_pipeline pipeline, sg_view view, sg_sampler sampler, bool ao, bool studio);
    sg_pipeline ao_pipeline_{};
    sg_pixel_format ao_format_{SG_PIXELFORMAT_NONE};
    sg_shader shader_{};
    sg_pipeline pipeline_{};
    sg_buffer vbuf_{};
    sg_sampler sampler_{};
    sg_shader xray_shader_{};
    sg_pipeline xray_pipeline_{};
    sg_pixel_format xray_format_{SG_PIXELFORMAT_NONE};
    bool initialized_{false};
};

} // namespace nodehammer::viewer
