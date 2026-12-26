#pragma once

#include <viewer/camera.hpp>

#include <cmath>

namespace nodehammer::viewer {

struct PickRay {
    glm::dvec3 origin;
    glm::dvec3 direction;

    glm::dvec3 at(double t) const { return origin + t * direction; }
};

inline bool validPick(const Camera &camera, glm::vec2 pixel, glm::vec2 viewport) {
    return camera.near_plane < camera.far_plane && pixel.x >= 0 && pixel.y >= 0 &&
           pixel.x < viewport.x && pixel.y < viewport.y && std::isfinite(viewport.x) &&
           std::isfinite(viewport.y);
}

// Parameterize by camera-space depth, so the clip limits apply even off
// axis and for orthographic projections whose near plane is behind the eye.
inline PickRay cameraRay(const Camera &camera, glm::vec2 pixel, glm::vec2 viewport,
                         const glm::mat4 &proj) {
    const auto world = glm::inverse(glm::dmat4(camera.view()));
    const double x = (2.0 * pixel.x / viewport.x - 1.0) / proj[0][0];
    const double y = (1.0 - 2.0 * pixel.y / viewport.y) / proj[1][1];
    const glm::dvec3 offset = glm::dmat3(world) * glm::dvec3{x, y, 0};
    const glm::dvec3 eye{world[3]};
    const glm::dvec3 forward = -glm::dvec3(world[2]);
    if (camera.projection == ProjectionMode::Orthographic) {
        return {eye + offset, forward};
    }
    return {eye, forward + offset};
}

} // namespace nodehammer::viewer
