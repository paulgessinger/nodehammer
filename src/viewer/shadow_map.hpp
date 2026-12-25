#pragma once

#include <viewer/ao_render_target.hpp>
#include <viewer/lighting.hpp>

#include <sokol_gfx.h>

#include <optional>

namespace nodehammer::viewer {

/// Each light retains its own depth texture and the projection that produced it.
struct ShadowMap {
    static constexpr int kSize = 2048;
    std::optional<ShadowKey> key;
    ShadowProjection projection{glm::mat4{1.f}, 0.f, 1.f};
    sg_image depth{};
    sg_view attachment{};
    sg_view texture{};

    [[nodiscard]] bool create();
    void clear();
    [[nodiscard]] float depthPerTexel() const {
        return key ? projection.texel_world / projection.depth_span : 0.f;
    }
};

/// Both lights use the same pipeline and scratch attachment. The passes run
/// sequentially and only the depth attachments are sampled by the scene.
class ShadowPass {
  public:
    ShadowPass() = default;
    ShadowPass(const ShadowPass &) = delete;
    ShadowPass &operator=(const ShadowPass &) = delete;

    ShadowMap studio;
    ShadowMap wedge;

    /// Create the bindings used even when the lights are off.
    void initialize();

    /// On success the caller binds and draws the casters, then calls sg_end_pass().
    /// On failure no pass is open and the other light's depth stays valid.
    [[nodiscard]] bool begin(ShadowMap &map, glm::vec4 cut_start_end, bool clip, bool large_cut);

    /// Free both maps and their scratch target when shadows are disabled.
    void clear();
    /// Free all handles before sg_shutdown().
    void release();

    [[nodiscard]] sg_view view(const ShadowMap &map) const {
        return map.key ? map.texture : dummy_view_;
    }
    [[nodiscard]] sg_sampler sampler() const { return sampler_; }

  private:
    void createPipeline();

    sg_image dummy_{};
    sg_view dummy_view_{};
    sg_sampler sampler_{};
    sg_shader shader_{};
    sg_pipeline pipeline_{};
    ColorRenderTarget scratch_{};
};

} // namespace nodehammer::viewer
