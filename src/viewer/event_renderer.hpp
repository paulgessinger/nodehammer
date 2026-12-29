#pragma once

#include <viewer/event_animation.hpp>
#include <viewer/event_inspector.hpp>

#include <glm/mat4x4.hpp>
#include <sokol_gfx.h>
#include <viewer/event_render_data.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace nodehammer::viewer {

struct Camera;
struct Config;

/// Draw the current event into the detector's scene pass. Owns a shared set
/// of unit meshes and a separate immutable instance buffer per loaded event.
class EventRenderer {
  public:
    EventRenderer() = default;
    EventRenderer(const EventRenderer &) = delete;
    EventRenderer &operator=(const EventRenderer &) = delete;

    /// Call before beginning a pass. A failed upload leaves the previous
    /// event resident. Re-upload after changing the geometry or batch layout.
    void upload(const EventRenderData &data);
    /// Drop the event, keeping the meshes and pipeline for the next one.
    void clear();
    /// Reset counters once for both the optional X-ray pass and the ordinary scene.
    void beginFrame() { stats_ = {}; }
    enum class Target { Scene, Xray };
    /// Visibility, color, energy thresholds and selection are live.
    void render(const EventRenderData &data, const Camera &camera, const glm::mat4 &view_proj,
                sg_pixel_format color_format, const Config &cfg, float viewport_height,
                Target target, CollisionFrame collision = {});
    /// Release all resources before sg_shutdown.
    void release();

    /// Counts submitted geometry, before energy and wedge clipping on the GPU.
    struct FrameStats {
        std::uint32_t draw_calls{};
        std::uint32_t instances{};
        std::uint64_t triangles{};
    };
    [[nodiscard]] FrameStats lastFrameStats() const { return stats_; }

  private:
    struct Mesh {
        int first_index{}, index_count{};
    };
    struct Draw {
        std::size_t layer{}, batch{};
        Mesh mesh;
        int instance_offset{};
    };
    void ensureMeshes();
    sg_pipeline ensurePipeline(sg_pixel_format color_format, bool blend);

    sg_shader shader_{};
    std::array<sg_pipeline, 2> pipelines_{};
    sg_pixel_format color_format_{SG_PIXELFORMAT_NONE};
    sg_buffer vertices_{}, indices_{}, instances_{};
    std::array<Mesh, static_cast<std::size_t>(EventShape::Count)> meshes_{};
    std::vector<Draw> draws_;
    std::optional<EventSelection> selection_;
    EventRows selected_rows_;
    FrameStats stats_;
};

} // namespace nodehammer::viewer
