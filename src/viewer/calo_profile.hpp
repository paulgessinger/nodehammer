#pragma once

#include <ir/semantic.hpp>

#include <glm/glm.hpp>

#include <optional>
#include <vector>

namespace nodehammer::viewer {

/// Exact meridian profiles of full, coaxial calorimeter envelopes. All rays
/// start at the world origin, so their azimuth drops out of the intersection.
class CaloProfile {
  public:
    /// False leaves the profile unchanged. Other placements need a mesh test.
    bool add(const ir::semantic::ShapeVariant &shape, const glm::dmat4 &world);
    [[nodiscard]] std::optional<double> distance(glm::dvec3 unit_ray) const;

  private:
    struct Edge {
        glm::dvec2 start, delta; // (r, z) in detector world units
    };
    std::vector<Edge> edges_;
};

} // namespace nodehammer::viewer
