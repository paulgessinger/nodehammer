#include <viewer/calo_profile.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <span>

namespace nodehammer::viewer {
namespace {

double cross(glm::dvec2 a, glm::dvec2 b) { return a.x * b.y - a.y * b.x; }

// Allow roundoff from composing rigid placements, including a half-turn
// about a transverse axis for the negative endcap.
bool coaxial(const glm::dmat4 &world) {
    const auto nearZero = [](double x) { return std::abs(x) <= 1.e-10; };
    const glm::dvec2 x{world[0]}, y{world[1]};
    return nearZero(world[3].x) && nearZero(world[3].y) && std::isfinite(world[3].z) &&
           nearZero(world[2].x) && nearZero(world[2].y) && nearZero(std::abs(world[2].z) - 1.) &&
           nearZero(world[0].z) && nearZero(world[1].z) && nearZero(glm::dot(x, y)) &&
           nearZero(glm::dot(x, x) - 1.) && nearZero(glm::dot(y, y) - 1.) && world[0].w == 0. &&
           world[1].w == 0. && world[2].w == 0. && world[3].w == 1.;
}

} // namespace

bool CaloProfile::add(const ir::semantic::ShapeVariant &shape, const glm::dmat4 &world) {
    using namespace ir::semantic;
    if (!coaxial(world)) {
        return false;
    }

    using Section = PconShape::Section;
    const auto append = [&](const auto &solid, std::span<const Section> sections) {
        // Bound the linear scan per deposit. Additional envelopes can use
        // the mesh hierarchy instead of extending a very long profile.
        constexpr std::size_t max_edges = 1024;
        if (sections.size() > (max_edges - edges_.size()) / 2) {
            return false;
        }
        if (!(std::abs(solid.phiDelta - 2. * std::numbers::pi) <= 1.e-10) ||
            !std::isfinite(solid.phiStart) || sections.size() < 2 ||
            sections.front().z == sections.back().z) {
            return false;
        }
        const auto z = [&](const Section &s) { return world[3].z + world[2].z * s.z; };
        const bool ascending = sections.front().z < sections.back().z;
        double previous = sections.front().z;
        for (const auto &s : sections) {
            if (!std::isfinite(z(s)) || !(s.rMin >= 0. && s.rMin <= s.rMax) ||
                !std::isfinite(s.rMax) || (ascending ? s.z < previous : s.z > previous)) {
                return false;
            }
            previous = s.z;
        }

        const auto edge = [&](glm::dvec2 a, glm::dvec2 b) { edges_.push_back({a, b - a}); };
        const auto cap = [&](const Section &s) { edge({s.rMin, z(s)}, {s.rMax, z(s)}); };
        cap(sections.front());
        for (std::size_t i = 1; i < sections.size(); ++i) {
            const auto &a = sections[i - 1], &b = sections[i];
            // Revolving the beam axis sweeps no surface. Including it can
            // give a tiny positive depth at the origin through roundoff.
            if (a.rMin > 0. || b.rMin > 0.) {
                edge({a.rMin, z(a)}, {b.rMin, z(b)});
            }
            edge({a.rMax, z(a)}, {b.rMax, z(b)});
        }
        cap(sections.back());
        return true;
    };
    if (const auto *tube = std::get_if<TubeShape>(&shape)) {
        return tube->dz > 0. &&
               append(*tube, std::array{Section{-tube->dz, tube->rMin, tube->rMax},
                                        Section{tube->dz, tube->rMin, tube->rMax}});
    }
    if (const auto *cone = std::get_if<ConeShape>(&shape)) {
        return cone->dz > 0. &&
               append(*cone, std::array{Section{-cone->dz, cone->rMin1, cone->rMax1},
                                        Section{cone->dz, cone->rMin2, cone->rMax2}});
    }
    if (const auto *pcon = std::get_if<PconShape>(&shape)) {
        return append(*pcon, pcon->sections);
    }
    return false;
}

std::optional<double> CaloProfile::distance(glm::dvec3 unit_ray) const {
    const glm::dvec2 ray{std::hypot(unit_ray.x, unit_ray.y), unit_ray.z};
    double nearest = std::numeric_limits<double>::infinity();
    for (const auto &edge : edges_) {
        // Solve t * ray = start + u * delta. Include both endpoints to
        // avoid cracks at a shared rim due to roundoff.
        const double determinant = cross(ray, edge.delta);
        if (determinant == 0.) {
            continue;
        }
        const double u = cross(edge.start, ray) / determinant;
        if (u >= -1.e-12 && u <= 1. + 1.e-12) {
            // A projective side can be almost parallel to the ray. Compute
            // depth on the edge itself to avoid a spurious hit in front of it.
            const double t = glm::dot(edge.start + std::clamp(u, 0., 1.) * edge.delta, ray);
            if (t > 0. && t < nearest) {
                nearest = t;
            }
        }
    }
    return std::isfinite(nearest) ? std::optional{nearest} : std::nullopt;
}

} // namespace nodehammer::viewer
