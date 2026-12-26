#pragma once

#include <viewer/calo_mesh.hpp>
#include <viewer/calo_profile.hpp>

#include <memory>
#include <span>
#include <string>

namespace nodehammer::viewer {

/// Immutable uncut surfaces shared by the viewer and live event preparation.
/// Distances are in the detector's world units, independent of event units.
class CaloProjection {
  public:
    /// No configuration returns nullptr. An empty or partial match still
    /// provides a projection so the UI can report missed rays.
    [[nodiscard]] static std::shared_ptr<const CaloProjection>
    build(const ir::semantic::Scene &source, std::span<const std::string> volumes);

    [[nodiscard]] std::optional<double> distance(glm::dvec3 unit_ray) const;
    [[nodiscard]] bool truncated() const { return truncated_ || mesh_.truncated(); }
    [[nodiscard]] bool matches(const std::optional<std::string> &revision) const {
        return !revision || *revision == revision_;
    }

  private:
    CaloProfile profile_;
    CaloMesh mesh_;
    std::string revision_;
    bool truncated_{};
};

} // namespace nodehammer::viewer
