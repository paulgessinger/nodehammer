#pragma once

#include <glm/glm.hpp>

#include <cstddef>
#include <optional>
#include <vector>

namespace nodehammer::tessellation {
struct TessellationOutput;
}

namespace nodehammer::viewer {

// Uncut detector envelopes that cannot be represented by a radial profile.
// Add placements, then finish once before projecting any events.
class CaloMesh {
  public:
    bool add(const tessellation::TessellationOutput &mesh, const glm::dmat4 &world);
    void finish();
    [[nodiscard]] std::optional<double> distance(glm::dvec3 unit_ray) const;
    [[nodiscard]] bool truncated() const { return truncated_; }
    [[nodiscard]] bool fits(const tessellation::TessellationOutput &mesh) const;

  private:
    struct Triangle {
        glm::dvec3 a, b, c;
        double min_det{};
    };
    struct Node {
        glm::dvec3 lo, hi;
        std::size_t first{}, count{}, after{};
        [[nodiscard]] bool intersects(glm::dvec3 ray, double limit) const;
    };
    void build(std::size_t first, std::size_t count);
    std::vector<Triangle> triangles_;
    std::vector<Node> nodes_;
    bool truncated_{};
};

} // namespace nodehammer::viewer
