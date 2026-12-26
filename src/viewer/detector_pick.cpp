#include <viewer/detector_pick.hpp>

#include <tessellation/boolean_tessellator.hpp>
#include <tessellation/occurrence_nodes.hpp>
#include <tessellation/primitive_tessellator.hpp>
#include <viewer/event_wedge.hpp>
#include <viewer/pick_ray.hpp>
#include <viewer/wire_lod.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <span>

namespace nodehammer::viewer {
namespace {
namespace render = ir::render;

bool overlaps(const PickRay &ray, const MeshBounds &bounds, double enter, double leave) {
    for (int i = 0; i < 3; ++i) {
        const double o = ray.origin[i], d = ray.direction[i];
        if (d == 0.) {
            if (o < bounds.min[i] || o > bounds.max[i]) {
                return false;
            }
        } else {
            const double a = (bounds.min[i] - o) / d, b = (bounds.max[i] - o) / d;
            enter = std::max(enter, std::min(a, b));
            leave = std::min(leave, std::max(a, b));
            if (enter > leave) {
                return false;
            }
        }
    }
    return true;
}

// Same interleaved gradient noise and complementary detail/proxy test as scene.glsl.
float dither(glm::vec2 pixel, glm::vec2 viewport, glm::vec2 size, bool topLeft) {
    auto center = glm::floor(pixel / viewport * size) + 0.5f;
    if (!topLeft) {
        center.y = size.y - center.y;
    }
    return glm::fract(52.9829189f *
                      glm::fract(glm::dot(center, glm::vec2{0.06711056f, 0.00583715f})));
}

// A merged mesh has the baked caps, but its contributors' original solids
// do not. Intersect each radial half-plane once per click. A crossing lies
// inside a closed solid iff the first subsequent surface is an exit. This
// also rejects hits in actual holes, which an AABB test alone would accept.
struct Cap {
    double depth;
    bool back;
    double next = std::numeric_limits<double>::infinity();
    bool inside{};
};

struct Query {
    DetectorPicker &cache;
    const Camera &camera;
    const Config &cfg;
    const RenderQualitySettings &quality;
    const glm::vec2 size;
    const glm::mat4 view, proj;
    const PickRay ray;
    const HullFade hull;
    const float noise;
    const bool liveCut;
    EventWedge clip, sourceClip;
    double nearest;
    std::array<Cap, 2> caps{};
    std::size_t capCount{};

    Query(DetectorPicker &cache_, const Camera &camera_, const Config &cfg_, glm::vec2 pixel,
          glm::vec2 viewport, bool cutReady, const RenderQualitySettings &quality_,
          glm::vec2 renderSize, bool topLeft)
        : cache(cache_), camera(camera_), cfg(cfg_), quality(quality_),
          size(renderSize.x > 0 && renderSize.y > 0 ? renderSize : viewport), view(camera.view()),
          proj(camera.proj(size.x / size.y, true)), ray(cameraRay(camera, pixel, viewport, proj)),
          hull(view, proj * view, size.x, quality.lod_hull_screen_px, quality.lod_hull_band_px),
          noise(dither(pixel, viewport, size, topLeft)),
          liveCut(!cutReady && (cfg.angle_cut || cfg.boolean_cut)), clip(cfg), sourceClip(cfg),
          nearest(camera.far_plane) {
        // The event's full-azimuth preference never affects detector geometry.
        // A baked cut is already in the rendered triangles, but not the original solids.
        clip.active = liveCut && (cfg.boolean_cut || cfg.shader_angle_cut);
        sourceClip.active = clip.active;
        if (cutReady && cfg.boolean_cut) {
            const auto start = glm::radians(double(cfg.angle_cut_start_deg));
            const auto end = glm::radians(double(cfg.angle_cut_end_deg));
            // Same no-op tolerance as WedgeCutJob, including 0 -> 360.
            if (std::abs(std::remainder(end - start, 2. * std::numbers::pi)) >= 1.e-6) {
                sourceClip.active = true;
                addCap(start, 1.);
                addCap(end, -1.);
            }
        }
    }

    void addCap(double angle, double orientation) {
        const glm::dvec2 radial{std::cos(angle), std::sin(angle)};
        const auto normal = orientation * glm::dvec2{-radial.y, radial.x};
        const auto slope = glm::dot(normal, glm::dvec2{ray.direction});
        if (slope == 0.) {
            return;
        }
        const double depth = -glm::dot(normal, glm::dvec2{ray.origin}) / slope;
        if (depth >= camera.near_plane && depth <= nearest &&
            glm::dot(radial, glm::dvec2{ray.at(depth)}) >= 0.) {
            caps.at(capCount++) = Cap{depth, slope > 0.};
        }
    }

    // Moller-Trumbore in mesh coordinates. Preserve the camera-space depth
    // parameter even under nonuniform scales. A reflected transform flips
    // the front face unless the source was reoriented during merging.
    bool triangles(const render::MeshAsset &mesh, const glm::mat4 &world, const EventWedge &wedge,
                   bool cull, bool source = false) {
        const auto axes = glm::dmat3{world};
        const auto determinant = glm::determinant(axes);
        if (determinant == 0. || !std::isfinite(determinant)) {
            return false;
        }
        const auto inverse = glm::inverse(axes);
        const auto origin = inverse * (ray.origin - glm::dvec3(world[3]));
        const auto direction = inverse * ray.direction;
        const bool reversed = !source && determinant < 0.;
        auto candidates = caps;
        const auto crossings = std::span{candidates}.first(source ? capCount : 0);
        bool found = false;
        for (std::size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
            const auto a = mesh.indices[i], b = mesh.indices[i + 1], c = mesh.indices[i + 2];
            if (std::max({a, b, c}) >= mesh.vertices.size()) {
                continue;
            }
            const glm::dvec3 v0{mesh.vertices[a].position};
            const auto e1 = glm::dvec3{mesh.vertices[b].position} - v0;
            const auto e2 = glm::dvec3{mesh.vertices[c].position} - v0;
            const auto p = glm::cross(direction, e2);
            const double det = glm::dot(e1, p);
            const bool culled = cull && ((det < 0.) != reversed);
            if (det == 0. || (culled && crossings.empty())) {
                continue;
            }
            const auto delta = origin - v0;
            const double u = glm::dot(delta, p) / det;
            if (u < 0. || u > 1.) {
                continue;
            }
            const auto q = glm::cross(delta, e1);
            const double v = glm::dot(direction, q) / det;
            if (v < 0. || u + v > 1.) {
                continue;
            }
            const double z = glm::dot(e2, q) / det;
            for (auto &cap : crossings) {
                if (cap.depth < z && z < cap.next) {
                    cap.next = z;
                    cap.inside = det < 0.;
                }
            }
            if (!culled && z >= camera.near_plane && z <= nearest &&
                !wedge.clips(glm::vec2{ray.at(z)})) {
                nearest = z;
                found = true;
            }
        }
        for (const auto &cap : crossings) {
            if (cap.inside && (!cull || !cap.back) && cap.depth <= nearest) {
                nearest = cap.depth;
                found = true;
            }
        }
        return found;
    }

    bool wireTransform(const render::Node &node, glm::mat4 &transform) const {
        const auto wire = wireHintBounds(wireLodBounds(node.wireLod, transform));
        const bool perspective = camera.projection == ProjectionMode::Perspective;
        if (wireDistanceFade(wireSampleRank(wire), wirePointDistance(wire, camera.eye()),
                             wire.maxDistance, wire.policy) > noise ||
            wireLodFade(wire, view, proj, size.x, size.y, perspective, camera.near_plane) > noise) {
            return false;
        }
        const float focal = std::max(std::abs(proj[0][0]) * size.x, std::abs(proj[1][1]) * size.y);
        const float scale = wireHintScale(wire, view, focal, perspective, camera.near_plane);
        transform[0] *= scale;
        transform[1] *= scale;
        return true;
    }

    bool hit(const render::Scene &scene, const render::Node &node,
             const DetectorPicker::Filter &accept, bool boundsOnly = false) {
        auto world = node.worldTransform;
        if (node.wireLod && !wireTransform(node, world)) {
            return false;
        }
        bool found = false;
        bool accepted = false;
        for (const bool proxy : {false, true}) {
            if (!node.lodProxyBindings.empty() &&
                (proxy ? !quality.lod_hull_enable && !quality.lod_hull_force
                       : quality.lod_hull_force)) {
                continue;
            }
            for (const auto &binding : proxy ? node.lodProxyBindings : node.meshBindings) {
                const auto bounds = cache.bounds(scene, binding.meshId);
                if (!bounds) {
                    continue;
                }
                MeshBounds box;
                transformAabb(world, bounds->min, bounds->max, box.min, box.max);
                if (!overlaps(ray, box, camera.near_plane, nearest)) {
                    continue;
                }
                if (liveCut) {
                    // Wire hints are widened only after the renderer's instance cut.
                    if (node.wireLod) {
                        transformAabb(node.worldTransform, bounds->min, bounds->max, box.min,
                                      box.max);
                    }
                    if (aabbFullyInsideAngleCut(box.min, box.max,
                                                glm::radians(cfg.angle_cut_start_deg),
                                                glm::radians(cfg.angle_cut_end_deg))) {
                        continue;
                    }
                }
                if (!node.lodProxyBindings.empty() && quality.lod_hull_enable &&
                    !quality.lod_hull_force) {
                    const auto fade = hull(node.worldTransform, (bounds->min + bounds->max) * 0.5f,
                                           glm::length(bounds->max - bounds->min) * 0.5f);
                    if (proxy != (fade > noise)) {
                        continue;
                    }
                }
                const auto mat = scene.materials.find(binding.materialId);
                const bool present = mat != scene.materials.end();
                if (present && mat->second.alphaMode == "MASK" &&
                    mat->second.baseColorFactor.a < mat->second.alphaCutoff) {
                    continue;
                }
                if (!accepted && accept && !accept(node)) {
                    return false;
                }
                if (boundsOnly) {
                    return true;
                }
                accepted = true;
                const bool cull =
                    cfg.cull == CullOverride::ForceCull ||
                    (cfg.cull == CullOverride::Auto && (!present || !mat->second.doubleSided));
                if (triangles(scene.meshAssets.at(binding.meshId), world, clip, cull)) {
                    found = true;
                }
            }
        }
        return found;
    }
};
} // namespace

std::optional<MeshBounds> DetectorPicker::bounds(const ir::render::Scene &scene,
                                                 ir::render::MeshAssetId id) {
    if (&scene != scene_) {
        bounds_.clear();
        scene_ = &scene;
    }
    auto cached = bounds_.find(id);
    if (cached != bounds_.end()) {
        return cached->second;
    }
    const auto mesh = scene.meshAssets.find(id);
    if (mesh == scene.meshAssets.end() || mesh->second.indices.empty() ||
        mesh->second.vertices.empty()) {
        return {};
    }
    return bounds_.emplace(id, meshBounds(mesh->second)).first->second;
}

void DetectorPicker::clear() {
    scene_ = nullptr;
    source_ = nullptr;
    bounds_.clear();
    sensors_.clear();
}

std::optional<ir::render::NodeId>
DetectorPicker::pick(const ir::render::Scene &scene, const Camera &camera, const Config &cfg,
                     glm::vec2 pixel, glm::vec2 viewport, bool cut_ready, const Filter &accept,
                     const RenderQualitySettings &quality, glm::vec2 render_size,
                     bool origin_top_left) {
    if (!validPick(camera, pixel, viewport)) {
        return {};
    }
    Query query{*this,     camera,  cfg,         pixel,          viewport,
                cut_ready, quality, render_size, origin_top_left};
    std::optional<ir::render::NodeId> result;
    for (const auto &[id, node] : scene.nodes) {
        if (query.hit(scene, node, accept)) {
            result = id;
        }
    }
    return result;
}

std::optional<std::uint64_t> DetectorPicker::pickSensitive(
    const ir::render::Scene &scene, const Camera &camera, const Config &cfg, glm::vec2 pixel,
    glm::vec2 viewport, bool cut_ready, const Filter &visible,
    const std::function<bool(std::uint64_t)> &sensitive, const ir::semantic::Scene &source,
    const tessellation::OccurrenceNodes &sourceNodes, const RenderQualitySettings &quality,
    glm::vec2 render_size, bool origin_top_left) {
    if (!validPick(camera, pixel, viewport) || !sensitive) {
        return {};
    }
    if (source_ != &source) {
        source_ = &source;
        sensors_.clear();
    }
    const Filter accept = [&](const auto &node) {
        return (!visible || visible(node)) &&
               (!node.mergedOrdinals.empty() ||
                (node.sourceOrdinal && *node.sourceOrdinal < sourceNodes.size() &&
                 sensitive(*node.sourceOrdinal)));
    };
    Query query{*this,     camera,  cfg,         pixel,          viewport,
                cut_ready, quality, render_size, origin_top_left};
    std::optional<std::uint64_t> result;
    for (const auto &[id, node] : scene.nodes) {
        // A replacement hull has no individual contributors. Its owner
        // can still be sensitive, in which case pick its actual mesh.
        const bool contributors = !node.mergedOrdinals.empty();
        if (!query.hit(scene, node, accept, contributors)) {
            continue;
        }
        if (!contributors) {
            result = node.sourceOrdinal;
            continue;
        }
        // Only a merged owner under the cursor needs expansion. Its placement
        // list excludes filtered/skipped descendants, even on a shared mesh.
        // A merge does not retain per-contributor material IDs. Respect a
        // two-sided stack and keep front faces for ambiguous mixed groups.
        const bool cull =
            cfg.cull == CullOverride::ForceCull ||
            (cfg.cull == CullOverride::Auto &&
             std::ranges::any_of(node.meshBindings, [&](const auto &binding) {
                 const auto material = scene.materials.find(binding.materialId);
                 return material == scene.materials.end() || !material->second.doubleSided;
             }));
        for (const auto ordinal : node.mergedOrdinals) {
            if (ordinal >= sourceNodes.size() || !sensitive(ordinal)) {
                continue;
            }
            const auto placement = sourceNodes.geometryAt(ir::expanded::NodeId{ordinal + 1});
            const auto shape = source.logVols.at(placement.volume).shapeId;
            auto [it, inserted] = sensors_.try_emplace(shape);
            auto &sensor = it->second;
            if (inserted) {
                const auto &solid = source.shapes.at(shape).data;
                const tessellation::PrimitiveTessellator primitives;
                auto out = ir::semantic::isBooleanShape(solid)
                               ? tessellation::tessellateBooleanShape(solid, source, primitives, {})
                               : primitives.tessellate(solid, {});
                if (out.succeeded) {
                    sensor.mesh.vertices = std::move(out.vertices);
                    sensor.mesh.indices = std::move(out.indices);
                    sensor.bounds = meshBounds(sensor.mesh);
                }
            }
            if (sensor.mesh.indices.empty()) {
                continue;
            }
            const glm::mat4 world{placement.world};
            MeshBounds box;
            transformAabb(world, sensor.bounds.min, sensor.bounds.max, box.min, box.max);
            if (overlaps(query.ray, box, camera.near_plane, query.nearest) &&
                query.triangles(sensor.mesh, world, query.sourceClip, cull, true)) {
                result = ordinal;
            }
        }
    }
    return result;
}

} // namespace nodehammer::viewer
