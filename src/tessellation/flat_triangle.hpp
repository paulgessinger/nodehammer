#pragma once

#include <glm/glm.hpp>
#include <optional>

namespace nodehammer::tessellation {

// Narrow trap ends and Boolean slivers may collapse at render precision.
// Compute from the rounded positions, with double intermediates for thin faces.
inline std::optional<glm::vec3> flatTriangleNormal(glm::vec3 a, glm::vec3 b, glm::vec3 c) {
    const auto cross = glm::cross(glm::dvec3(b) - glm::dvec3(a), glm::dvec3(c) - glm::dvec3(a));
    const double length = glm::length(cross);
    if (!(length > 0)) {
        return std::nullopt;
    }
    return glm::vec3(cross / length);
}

} // namespace nodehammer::tessellation
