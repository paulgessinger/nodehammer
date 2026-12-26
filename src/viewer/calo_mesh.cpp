#include <viewer/calo_mesh.hpp>

#include <tessellation/tessellator.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <span>

namespace nodehammer::viewer {
namespace {
// The tessellator stores vertices as floats. Allow a few ulps at shared rims,
// even though intersection and placement transforms use double precision.
constexpr double tolerance = 8. * std::numeric_limits<float>::epsilon();
} // namespace

bool CaloMesh::fits(const tessellation::TessellationOutput &mesh) const {
    // Bound the extra CPU copy even if a rule matches thousands of modules.
    // Skip an oversized placement intact so it cannot leave a partial shell.
    constexpr std::size_t max_triangles = 262144;
    return mesh.indices.size() / 3 <= max_triangles - triangles_.size();
}

bool CaloMesh::add(const tessellation::TessellationOutput &mesh, const glm::dmat4 &world) {
    const auto determinant = glm::determinant(glm::dmat3{world});
    if (!mesh.succeeded || determinant == 0. || !std::isfinite(determinant) || world[0].w != 0. ||
        world[1].w != 0. || world[2].w != 0. || world[3].w != 1.) {
        return false;
    }
    if (!fits(mesh)) {
        truncated_ = true;
        return false;
    }

    const auto point = [&](std::size_t i) {
        return glm::dvec3{world * glm::dvec4{mesh.vertices.at(i).position, 1.}};
    };
    const auto valid = [](glm::dvec3 p) {
        return glm::all(glm::lessThan(glm::abs(p), glm::dvec3{1.e18}));
    };
    const auto start = triangles_.size();
    for (std::size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const auto a = mesh.indices[i], b = mesh.indices[i + 1], c = mesh.indices[i + 2];
        if (std::max({a, b, c}) >= mesh.vertices.size()) {
            continue;
        }
        Triangle t{point(a), point(b), point(c)};
        if (!valid(t.a) || !valid(t.b) || !valid(t.c)) {
            continue;
        }
        // The determinant is the signed triangle double area projected
        // along the ray. Ignore grazing faces at a phi boundary.
        t.min_det = tolerance * glm::length(glm::cross(t.b - t.a, t.c - t.a));
        if (t.min_det > 0.) {
            triangles_.push_back(t);
        }
    }
    return start != triangles_.size();
}

void CaloMesh::finish() {
    nodes_.clear();
    if (!triangles_.empty()) {
        build(0, triangles_.size());
    }
}

// Store a balanced bounding volume hierarchy in preorder. Each node points
// past its subtree so a miss needs neither recursion nor a per-ray stack.
void CaloMesh::build(std::size_t first, std::size_t count) {
    auto triangles = std::span{triangles_}.subspan(first, count);
    Node node{triangles.front().a, triangles.front().a};
    for (const auto &t : triangles) {
        node.lo = glm::min(node.lo, glm::min(t.a, glm::min(t.b, t.c)));
        node.hi = glm::max(node.hi, glm::max(t.a, glm::max(t.b, t.c)));
    }
    const auto extent = glm::max(glm::abs(node.lo), glm::abs(node.hi));
    const double padding = tolerance * std::max({extent.x, extent.y, extent.z});
    node.lo -= padding;
    node.hi += padding;
    const auto index = nodes_.size();
    nodes_.push_back(node);
    if (count <= 8) {
        nodes_.back().first = first;
        nodes_.back().count = count;
    } else {
        const auto size = node.hi - node.lo;
        const int axis = size.x >= size.y && size.x >= size.z ? 0 : (size.y >= size.z ? 1 : 2);
        const auto half = count / 2;
        std::ranges::nth_element(
            triangles, triangles.begin() + static_cast<std::ptrdiff_t>(half), {},
            [axis](const Triangle &t) { return t.a[axis] + t.b[axis] + t.c[axis]; });
        build(first, half);
        build(first + half, count - half);
    }
    nodes_.at(index).after = nodes_.size();
}

bool CaloMesh::Node::intersects(glm::dvec3 ray, double limit) const {
    double enter = 0.;
    for (int i = 0; i < 3; ++i) {
        if (ray[i] == 0.) {
            if (lo[i] > 0. || hi[i] < 0.) {
                return false;
            }
        } else {
            const auto a = lo[i] / ray[i], b = hi[i] / ray[i];
            enter = std::max(enter, std::min(a, b));
            limit = std::min(limit, std::max(a, b));
            if (enter > limit) {
                return false;
            }
        }
    }
    return true;
}

std::optional<double> CaloMesh::distance(glm::dvec3 unit_ray) const {
    double nearest = std::numeric_limits<double>::infinity();
    for (std::size_t i = 0; i < nodes_.size();) {
        const auto &node = nodes_[i++];
        if (!node.intersects(unit_ray, nearest)) {
            i = node.after;
            continue;
        }
        // Two-sided Moller-Trumbore with the interaction point at the origin.
        for (const auto &t : std::span{triangles_}.subspan(node.first, node.count)) {
            const auto e1 = t.b - t.a, e2 = t.c - t.a;
            const auto p = glm::cross(unit_ray, e2);
            const double det = glm::dot(e1, p);
            if (std::abs(det) <= t.min_det) {
                continue;
            }
            const double u = glm::dot(-t.a, p) / det;
            const auto q = glm::cross(-t.a, e1);
            const double v = glm::dot(unit_ray, q) / det;
            if (u >= -tolerance && v >= -tolerance && u + v <= 1. + tolerance) {
                // Recover the world point on the panel rather than dividing
                // a second nearly vanishing triple product by the determinant.
                const double depth = glm::dot(t.a + u * e1 + v * e2, unit_ray);
                if (depth > 0. && depth < nearest) {
                    nearest = depth;
                }
            }
        }
    }
    return std::isfinite(nearest) ? std::optional{nearest} : std::nullopt;
}

} // namespace nodehammer::viewer
