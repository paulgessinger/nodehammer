#include <viewer/event_pick.hpp>

#include <viewer/camera.hpp>
#include <viewer/event_wedge.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

namespace nodehammer::viewer {
namespace {

struct Ray {
    glm::dvec3 origin;
    glm::dvec3 direction;

    glm::dvec3 at(double t) const { return origin + t * direction; }
};

// Parameterize by camera-space depth, so the clip limits apply even off
// axis and for orthographic projections whose near plane is behind the eye.
Ray cameraRay(const Camera &camera, glm::vec2 pixel, glm::vec2 viewport) {
    const auto proj = camera.proj(viewport.x / viewport.y, true);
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

// Roots of a*t*t + 2*b*t + c. Test both surfaces because the nearest
// one may lie inside the wedge or in front of the camera's near plane.
template <class Hit> void quadratic(double a, double b, double c, Hit hit) {
    if (a == 0.0) {
        if (b != 0.0) {
            hit(-0.5 * c / b);
        }
        return;
    }
    const double d = b * b - a * c;
    if (d < 0.0) {
        return;
    }
    if (d == 0.0) {
        hit(-b / a);
        return;
    }
    const double q = -b - std::copysign(std::sqrt(d), b);
    hit(q / a);
    hit(c / q);
}

template <class Hit> void intersect(EventShape shape, const Ray &ray, Hit hit) {
    const auto &[o, d] = ray;
    if (shape == EventShape::Box) {
        double enter = -std::numeric_limits<double>::infinity();
        double leave = std::numeric_limits<double>::infinity();
        for (int i = 0; i < 3; ++i) {
            if (d[i] == 0.0) {
                if (std::abs(o[i]) > 0.5) {
                    return;
                }
                continue;
            }
            const double a = (-0.5 - o[i]) / d[i];
            const double b = (0.5 - o[i]) / d[i];
            enter = std::max(enter, std::min(a, b));
            leave = std::min(leave, std::max(a, b));
        }
        if (enter <= leave) {
            hit(enter);
            hit(leave);
        }
        return;
    }
    if (shape == EventShape::Sphere) {
        quadratic(glm::dot(d, d), glm::dot(o, d), glm::dot(o, o) - 0.25, hit);
        return;
    }

    // Both remaining shapes have a circular cross section. The cylinder
    // has constant radius while the cone grows from zero at z = -0.5.
    const bool cone = shape == EventShape::Cone;
    const double radius = cone ? 0.5 * (o.z + 0.5) : 0.5;
    const double slope = cone ? 0.5 * d.z : 0.0;
    const glm::dvec2 p{o}, v{d};
    quadratic(glm::dot(v, v) - slope * slope, glm::dot(p, v) - radius * slope,
              glm::dot(p, p) - radius * radius, [&](double t) {
                  if (std::abs(o.z + t * d.z) <= 0.5) {
                      hit(t);
                  }
              });
    if (d.z != 0.0) {
        const auto cap = [&](double z) {
            const double t = (z - o.z) / d.z;
            const auto xy = p + t * v;
            if (glm::dot(xy, xy) <= 0.25) {
                hit(t);
            }
        };
        cap(0.5);
        if (!cone) {
            cap(-0.5);
        }
    }
}

} // namespace

std::optional<EventSelection> pickEvent(const EventRenderData &event, const Camera &camera,
                                        const Config &cfg, glm::vec2 pixel, glm::vec2 viewport) {
    if (!(camera.near_plane < camera.far_plane) ||
        !(pixel.x >= 0 && pixel.y >= 0 && pixel.x < viewport.x && pixel.y < viewport.y) ||
        !std::isfinite(viewport.x) || !std::isfinite(viewport.y)) {
        return {};
    }
    const Ray ray = cameraRay(camera, pixel, viewport);
    const double inv_length2 = 1.0 / glm::dot(ray.direction, ray.direction);
    const EventWedge wedge{cfg};
    const double near_depth = camera.near_plane;
    double nearest = camera.far_plane;
    std::optional<EventSelection> result;
    for (std::size_t i = 0; i < event.layers.size(); ++i) {
        const auto &layer = event.layers[i];
        if (!layer.visible) {
            continue;
        }
        for (const auto &batch : layer.batches) {
            for (const auto &item : batch.instances) {
                if (layer.has_energy && std::abs(item.energy) < layer.energy_cut) {
                    continue;
                }

                // Cull against a sphere enclosing the transformed unit cube
                // before inverting any matrix. Recenter the ray at the closest
                // point to keep the quadratic accurate for tiny distant hits.
                const glm::dmat3 axes{glm::mat3(item.transform)};
                const glm::dvec3 delta = glm::dvec3(item.transform[3]) - ray.origin;
                const auto depth =
                    std::clamp(glm::dot(delta, ray.direction) * inv_length2, near_depth, nearest);
                const auto offset = depth * ray.direction - delta;
                const auto extent =
                    0.5 * (glm::abs(axes[0]) + glm::abs(axes[1]) + glm::abs(axes[2]));
                if (glm::dot(offset, offset) > glm::dot(extent, extent) ||
                    glm::determinant(axes) == 0.0) {
                    continue;
                }
                const auto inverse = glm::inverse(axes);
                const Ray local{inverse * offset, inverse * ray.direction};
                intersect(batch.shape, local, [&](double t) {
                    const double z = depth + t;
                    if (z >= near_depth && z <= nearest && !wedge.clips(glm::vec2(ray.at(z)))) {
                        nearest = z;
                        result = EventSelection{i, item.row};
                    }
                });
            }
        }
    }
    return result;
}

} // namespace nodehammer::viewer
