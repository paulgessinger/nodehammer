#include <viewer/outline_data.hpp>

#include <tessellation/boolean_tessellator.hpp>
#include <tessellation/primitive_tessellator.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <utility>

namespace nodehammer::viewer {

OutlineMesh makeOutlineMesh(const ir::semantic::GeometryCatalogs &source,
                            ir::semantic::ShapeId shape) {
    const auto &solid = source.shapes.at(shape).data;
    const tessellation::PrimitiveTessellator primitives;
    const auto mesh = ir::semantic::isBooleanShape(solid)
                          ? tessellation::tessellateBooleanShape(solid, source, primitives, {})
                          : primitives.tessellate(solid, {});
    if (!mesh.succeeded) {
        return {};
    }

    // Flat shading splits vertices even at shared corners. Pair by the
    // actual endpoints, without a tolerance that could collapse thin silicon.
    using Point = std::array<float, 3>;
    const auto key = [](glm::vec3 p) { return Point{p.x, p.y, p.z}; };
    std::map<std::pair<Point, Point>, OutlineEdge> pending;
    OutlineMesh result;
    for (std::size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const auto vertex = [&](std::size_t j) {
            return mesh.vertices.at(mesh.indices.at(i + j)).position;
        };
        const std::array corners{vertex(0), vertex(1), vertex(2)};
        const auto normal = glm::cross(glm::dvec3{corners[1]} - glm::dvec3{corners[0]},
                                       glm::dvec3{corners[2]} - glm::dvec3{corners[0]});
        const double length = glm::length(normal);
        if (!(length > 0.) || !std::isfinite(length)) {
            continue;
        }
        const glm::vec3 face{normal / length};
        for (std::size_t j = 0; j < corners.size(); ++j) {
            const auto a = corners[j];
            const auto b = corners[(j + 1) % corners.size()];
            const auto [first, last] = std::minmax({key(a), key(b)});
            const auto [it, added] =
                pending.try_emplace(std::pair{first, last}, OutlineEdge{a, b, face, -face});
            if (!added) {
                auto &edge = it->second;
                // Suppress triangulation diagonals even at grazing angles.
                if (glm::dot(edge.normal_a, face) < 0.999999f) {
                    edge.normal_b = face;
                    result.edges.push_back(edge);
                }
                pending.erase(it);
            }
        }
    }
    for (const auto &[_, edge] : pending) {
        result.edges.push_back(edge);
    }
    return result;
}

} // namespace nodehammer::viewer
