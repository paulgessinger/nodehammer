#pragma once

#include <ir/semantic.hpp>

#include <cstddef>
#include <vector>

namespace nodehammer::viewer {

// The two incident face normals let the shader identify silhouettes for the
// current camera, including the inside rim of a hole. Boundary edges carry
// opposite normals. Positions and normals stay in the source solid's frame.
struct OutlineEdge {
    glm::vec3 a, b, normal_a, normal_b;
};

struct OutlineMesh {
    std::vector<OutlineEdge> edges;
};

struct OutlineInstance {
    glm::mat4 world;
    std::size_t mesh;
    bool selected;
};

// One local mesh serves every placement of this solid. Empty for a failed
// tessellation or a solid with no surface.
[[nodiscard]] OutlineMesh makeOutlineMesh(const ir::semantic::GeometryCatalogs &source,
                                          ir::semantic::ShapeId shape);

} // namespace nodehammer::viewer
