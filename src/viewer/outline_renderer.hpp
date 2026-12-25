#pragma once

#include <glm/mat4x4.hpp>
#include <sokol_gfx.h>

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
    /// pixel_scale is the render target scale relative to the final image.
    void render(const Camera &camera, const glm::mat4 &view_proj, std::uint32_t width,
                std::uint32_t height, sg_pixel_format color_format, const Config &cfg, bool xray,
                float pixel_scale = 1.f);
    void clear();
    void release();

  private:
    struct Mesh {
        int first_vertex{}, vertex_count{};
    };
    struct Draw {
        Mesh mesh;
        int instance_offset{}, instance_count{};
    };
    void ensurePipeline(sg_pixel_format color_format, bool xray);

    sg_buffer vertices_{}, instances_{};
    std::vector<Mesh> meshes_;
    std::vector<Draw> draws_;
    sg_shader shader_{};
    sg_pipeline pipeline_{};
    sg_pixel_format color_format_{SG_PIXELFORMAT_NONE};
    bool xray_{};
};

} // namespace nodehammer::viewer
