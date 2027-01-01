#pragma once

#include <viewer/tube_occlusion.hpp>

#include <sokol_gfx.h>

#include <memory>

namespace nodehammer::viewer {

struct SceneRenderTarget;

/// GPU-only visibility history. The first dispatch predicts, the second
/// verifies against the depth of this frame. No CPU readback or frame delay.
class TubeOcclusionPass {
  public:
    static bool supported();
    [[nodiscard]] bool failed() const { return failed_; }

    // Keep pipelines and the scene's failure state across visibility edits.
    void releaseSource();
    void release();
    bool prepare(sg_buffer source, std::span<const TubeBlock> blocks, uint32_t capacity,
                 const SceneRenderTarget &target);
    void predict(const TubeOcclusionPlan &plan, const glm::mat4 &vp, double &wait_ms);
    void retest(const SceneRenderTarget &target);
    void draw(sg_bindings &bindings, size_t job, uint32_t destination) const;

  private:
    struct Storage {
        sg_buffer buffer{};
        sg_view view{};
        bool create(size_t size, const void *data = nullptr, sg_buffer_usage usage = {});
        void release();
    };
    struct Compute {
        sg_shader shader{};
        sg_pipeline pipeline{};
        bool create(const sg_shader_desc *desc);
        void release();
    };

    bool create(sg_buffer source, std::span<const TubeBlock> blocks, uint32_t capacity);
    void compact(bool retest);
    bool fail();

#if defined(SOKOL_WGPU)
    struct Validation;
    std::shared_ptr<Validation> validation_;
#endif
    sg_view source_{};
    Storage bounds_, instances_, arguments_, jobs_, tiles_, history_;
    Compute reduce_, compact_;
    glm::mat4 view_projection_{1.f};
    glm::uvec2 size_{};
    glm::uvec2 grid_{};
    uint32_t tile_capacity_{};
    int job_count_{};
    bool failed_{};
};

} // namespace nodehammer::viewer
