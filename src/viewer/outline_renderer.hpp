#pragma once

#include <glm/mat4x4.hpp>
#include <sokol_gfx.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace nodehammer::viewer {

struct Camera;
struct Config;
struct OutlineMesh;
struct OutlineInstance;

/// Draw detector-element silhouettes into the same color and depth target as
/// the event. Camera motion needs no CPU edge selection or buffer updates.
class OutlineRenderer {
  public:
    OutlineRenderer() = default;
    OutlineRenderer(const OutlineRenderer &) = delete;
    OutlineRenderer &operator=(const OutlineRenderer &) = delete;

    /// Before the pass, replace the local meshes and drop any old placements.
    void upload(std::span<const OutlineMesh> meshes);
    /// Update only the visible placements when filtering or selecting rows.
    void setInstances(std::span<const OutlineInstance> instances);
    /// Write eligible outlines into the X-ray target before scene compositing.
    void renderOccluded(const Camera &camera, const glm::mat4 &view_proj, std::uint32_t width,
                        std::uint32_t height, sg_pixel_format color_format, const Config &cfg,
                        float pixel_scale = 1.f);
    /// pixel_scale is the render target scale relative to the final image.
    void render(const Camera &camera, const glm::mat4 &view_proj, std::uint32_t width,
                std::uint32_t height, sg_pixel_format color_format, const Config &cfg, bool xray,
                float pixel_scale = 1.f);
    void clear();
    void release();

  private:
    enum class Pass { Visible, Overlay, Xray };

    struct Pipeline {
        sg_pipeline handle{};
        sg_pixel_format color_format{SG_PIXELFORMAT_NONE};
    };
    struct Mesh {
        int first_vertex{}, vertex_count{};
    };
    struct Draw {
        Mesh mesh;
        int instance_offset{}, instance_count{};
    };
    void renderPass(const Camera &camera, const glm::mat4 &view_proj, std::uint32_t width,
                    std::uint32_t height, sg_pixel_format color_format, const Config &cfg,
                    float pixel_scale, Pass pass, std::span<const Draw> draws);
    sg_pipeline ensurePipeline(sg_pixel_format color_format, Pass pass);

    sg_buffer vertices_{}, instances_{};
    std::vector<Mesh> meshes_;
    std::vector<Draw> draws_;
    std::size_t selected_draws_{};
    sg_shader shader_{};
    std::array<Pipeline, 3> pipelines_{};
};

} // namespace nodehammer::viewer
