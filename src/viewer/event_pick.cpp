#include <viewer/event_pick.hpp>

#include <viewer/event_inspector.hpp>
#include <viewer/event_wedge.hpp>
#include <viewer/pick_ray.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <span>

namespace nodehammer::viewer {
namespace {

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

struct PickShape {
    glm::dmat3 axes;
    glm::dvec2 radii{0.5}; // local radii at z = -0.5 and +0.5
};

PickShape scaledShape(const EventInstance &item, EventShape shape, const EventBatchStyle &style,
                      const glm::mat4 &view_proj, float pixel_scale) {
    PickShape result{glm::dmat3{glm::mat3{item.transform}}};
    if (shape == EventShape::Cone) {
        result.radii.x = 0.;
    }
    if (style.scale == 1.f && style.min_pixels == 0.f) {
        return result;
    }
    const double width = glm::length(result.axes[0]);
    if (!(width > 0.)) {
        return result; // singular, rejected before inversion
    }
    // Mirror event.glsl. A tube's two endpoints may project at different
    // depths. Normalize both radii to the larger one for conservative culling.
    const auto scaleAt = [&](float z) {
        const auto axis = item.transform[3] + z * item.transform[2];
        const float w = (view_proj * axis).w;
        return std::max<double>(style.scale, style.min_pixels * pixel_scale * w / width);
    };
    if (shape == EventShape::Sphere) {
        result.axes *= scaleAt(0.f);
    } else {
        const glm::dvec2 scales{scaleAt(-0.5f), scaleAt(0.5f)};
        const double scale = std::max(scales.x, scales.y);
        result.axes[0] *= scale;
        result.axes[1] *= scale;
        result.radii *= scales / scale;
    }
    return result;
}

template <class Hit>
void intersect(EventShape shape, const PickRay &ray, glm::dvec2 radii, Hit hit) {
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

    const double inner = shape == EventShape::Ring ? kRingInnerRadius : 0.;
    const double taper = radii.y - radii.x;
    const double radius = radii.x + taper * (o.z + 0.5);
    const double slope = taper * d.z;
    const glm::dvec2 p{o}, v{d};
    quadratic(glm::dot(v, v) - slope * slope, glm::dot(p, v) - radius * slope,
              glm::dot(p, p) - radius * radius, [&](double t) {
                  if (std::abs(o.z + t * d.z) <= 0.5) {
                      hit(t);
                  }
              });
    if (inner > 0.) {
        quadratic(glm::dot(v, v), glm::dot(p, v), glm::dot(p, p) - inner * inner, [&](double t) {
            if (std::abs(o.z + t * d.z) <= 0.5) {
                hit(t);
            }
        });
    }
    if (d.z != 0.0) {
        const auto cap = [&](double z, double r) {
            const double t = (z - o.z) / d.z;
            const auto xy = p + t * v;
            if (glm::dot(xy, xy) <= r * r && glm::dot(xy, xy) >= inner * inner) {
                hit(t);
            }
        };
        cap(0.5, radii.y);
        if (radii.x > 0.) {
            cap(-0.5, radii.x);
        }
    }
}

} // namespace

std::optional<EventSelection> pickEvent(const EventRenderData &event, const Camera &camera,
                                        const Config &cfg, glm::vec2 pixel, glm::vec2 viewport) {
    if (!validPick(camera, pixel, viewport)) {
        return {};
    }
    const auto projection = camera.proj(viewport.x / viewport.y, true);
    const auto ray = cameraRay(camera, pixel, viewport, projection);
    const auto view_proj = projection * camera.view();
    const float pixel_scale = 2.f / (viewport.y * projection[1][1]);
    const auto selected = selectedEventRows(event);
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
            const auto style = event.batchStyle(i, batch);
            visitEventRanges(
                batch, i, style.visibility, selected, [&](std::size_t first, std::size_t count) {
                    for (const auto &item : std::span{batch.instances}.subspan(first, count)) {
                        if (layer.has_energy && std::abs(item.energy) < layer.energy_cut) {
                            continue;
                        }

                        // Cull against a sphere enclosing the transformed unit cube
                        // before inverting any matrix. Recenter the ray at the closest
                        // point to keep the quadratic accurate for tiny distant hits.
                        const auto [axes, radii] =
                            scaledShape(item, batch.shape, style, view_proj, pixel_scale);
                        const glm::dvec3 delta = glm::dvec3(item.transform[3]) - ray.origin;
                        const auto depth = std::clamp(glm::dot(delta, ray.direction) * inv_length2,
                                                      near_depth, nearest);
                        const auto offset = depth * ray.direction - delta;
                        const auto extent =
                            0.5 * (glm::abs(axes[0]) + glm::abs(axes[1]) + glm::abs(axes[2]));
                        if (glm::dot(offset, offset) > glm::dot(extent, extent) ||
                            glm::determinant(axes) == 0.0) {
                            continue;
                        }
                        const auto inverse = glm::inverse(axes);
                        const PickRay local{inverse * offset, inverse * ray.direction};
                        intersect(batch.shape, local, radii, [&](double t) {
                            const double z = depth + t;
                            if (z >= near_depth && z <= nearest &&
                                !wedge.clips(glm::vec2(ray.at(z)))) {
                                nearest = z;
                                result = EventSelection{i, item.row};
                            }
                        });
                    }
                });
        }
    }
    return result;
}

std::optional<MeshBounds> eventSelectionBounds(const EventRenderData &event) {
    if (!event.selection || !eventRowVisible(event, *event.selection)) {
        return {};
    }
    const auto [index, row] = *event.selection;
    MeshBounds box;
    for (const auto &batch : event.layers.at(index).batches) {
        const auto style = event.batchStyle(index, batch);
        if (style.visibility == EventVisibility::Hidden) {
            continue;
        }
        // Width scaling preserves the endpoints of tracks and hit strips.
        glm::vec3 half{0.5f * style.scale};
        if (batch.shape != EventShape::Sphere) {
            half.z = 0.5f;
        }
        for (const auto &item :
             std::ranges::equal_range(batch.instances, row, {}, &EventInstance::row)) {
            glm::vec3 lo, hi;
            transformAabb(item.transform, -half, half, lo, hi);
            box.min = glm::min(box.min, lo);
            box.max = glm::max(box.max, hi);
        }
    }
    if (!glm::all(glm::lessThanEqual(box.min, box.max))) {
        return {};
    }
    return box;
}

} // namespace nodehammer::viewer
