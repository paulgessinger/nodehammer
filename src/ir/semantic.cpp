#include <ir/semantic.hpp>

#include <detail/overloaded.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <stdexcept>

namespace nodehammer::ir::semantic {

namespace {
bool finitePoint(glm::dvec2 v) { return std::isfinite(v.x) && std::isfinite(v.y); }
double cross2(glm::dvec2 a, glm::dvec2 b) { return a.x * b.y - a.y * b.x; }
} // namespace

void validateShape(const CutTubeShape &s) {
    const auto &t = s.tube;
    const auto finite = [](glm::dvec3 v) {
        return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
    };
    constexpr double turn = 2 * std::numbers::pi;
    if (!(0 <= t.rMin && t.rMin < t.rMax && std::isfinite(t.rMax) && t.dz > 0 &&
          std::isfinite(t.dz) && std::isfinite(t.phiStart) && t.phiDelta > 0 &&
          t.phiDelta <= turn + 1e-10 && finite(s.low) && finite(s.high) && s.low.z < 0 &&
          s.high.z > 0)) {
        throw std::invalid_argument("invalid cut tube dimensions or outward normals");
    }
    // The minimum axial gap is on an end ray or opposite the gap gradient.
    const glm::dvec2 slope = glm::dvec2(s.low) / s.low.z - glm::dvec2(s.high) / s.high.z;
    const auto gap = [&](double angle) {
        return 2 * t.dz + t.rMax * glm::dot(slope, glm::dvec2(std::cos(angle), std::sin(angle)));
    };
    const double offset = std::remainder(std::atan2(-slope.y, -slope.x) - t.phiStart, turn);
    if (!(gap(t.phiStart) > 0 && gap(t.phiStart + t.phiDelta) > 0) ||
        ((offset < 0 ? offset + turn : offset) <= t.phiDelta &&
         t.rMax * glm::length(slope) >= 2 * t.dz)) {
        throw std::invalid_argument("cut tube end planes intersect inside the sector");
    }
}

void validateShape(const ExtrudedShape &s) {
    auto fail = [] {
        throw std::invalid_argument("invalid extruded shape: expected a simple polygon and "
                                    "increasing finite sections with positive scale");
    };
    if (s.polygon.size() < 3 || s.sections.size() < 2)
        fail();
    double area = 0;
    for (size_t i = 0; i < s.polygon.size(); ++i) {
        const auto a = s.polygon[i], b = s.polygon[(i + 1) % s.polygon.size()];
        if (!finitePoint(a) || a == b)
            fail();
        area += cross2(a, b);
        for (size_t j = i + 1; j < s.polygon.size(); ++j) {
            if (j == i + 1 || (i == 0 && j + 1 == s.polygon.size()))
                continue;
            const auto c = s.polygon[j], d = s.polygon[(j + 1) % s.polygon.size()];
            const auto ab = b - a, cd = d - c;
            const double denominator = cross2(ab, cd);
            if (denominator != 0) {
                const double t = cross2(c - a, cd) / denominator,
                             u = cross2(c - a, ab) / denominator;
                if (t >= 0 && t <= 1 && u >= 0 && u <= 1)
                    fail();
            } else if (cross2(c - a, ab) == 0 &&
                       std::max(std::min(a.x, b.x), std::min(c.x, d.x)) <=
                           std::min(std::max(a.x, b.x), std::max(c.x, d.x)) &&
                       std::max(std::min(a.y, b.y), std::min(c.y, d.y)) <=
                           std::min(std::max(a.y, b.y), std::max(c.y, d.y)))
                fail();
        }
    }
    if (!std::isfinite(area) || area == 0)
        fail();
    double previous = -std::numeric_limits<double>::infinity();
    for (const auto &section : s.sections) {
        if (!std::isfinite(section.z) || section.z <= previous || !finitePoint(section.offset) ||
            !std::isfinite(section.scale) || section.scale <= 0)
            fail();
        previous = section.z;
    }
}

void validateShape(const GenericTrapShape &s) {
    if (!std::isfinite(s.dz) || s.dz <= 0 ||
        std::any_of(s.vertices.begin(), s.vertices.end(), [](auto v) { return !finitePoint(v); }))
        throw std::invalid_argument(
            "invalid generic trap: expected finite vertices and positive half-length");
    double areas[2]{};
    for (size_t end = 0; end < 2; ++end)
        for (size_t i = 0; i < 4; ++i)
            areas[end] += cross2(s.vertices[end * 4 + i], s.vertices[end * 4 + (i + 1) % 4]);
    if (!std::isfinite(areas[0] + areas[1]) || areas[0] * areas[1] < 0 ||
        (areas[0] == 0 && areas[1] == 0))
        throw std::invalid_argument(
            "invalid generic trap: endcaps must have consistent winding and nonzero combined area");
}

namespace {

// ── Value-based shape hashing and equality ───────────────────────────────────
// We compare doubles bitwise (via bit_cast) because we want to detect shapes
// that came from the same source parameters, not approximate equality.

struct ShapeHash {
    std::size_t operator()(const ShapeVariant &v) const;
};

struct ShapeEqual {
    bool operator()(const ShapeVariant &a, const ShapeVariant &b) const;
};

// Hash helpers
inline std::size_t hashCombine(std::size_t seed, std::size_t h) {
    return seed ^ (h + 0x9e3779b9 + (seed << 6) + (seed >> 2));
}

inline std::size_t hashDouble(double d) {
    return std::hash<uint64_t>{}(std::bit_cast<uint64_t>(d));
}

inline std::size_t hashInt(int i) { return std::hash<int>{}(i); }

inline std::size_t hashId(ShapeId id) { return std::hash<uint64_t>{}(id.value); }

inline std::size_t hashMat(const glm::dmat4 &m) {
    std::size_t h = 0;
    for (int c = 0; c < 4; ++c) {
        for (int r = 0; r < 4; ++r) {
            h = hashCombine(h, hashDouble(m[c][r]));
        }
    }
    return h;
}

inline bool matEqual(const glm::dmat4 &a, const glm::dmat4 &b) {
    return std::memcmp(&a, &b, sizeof(glm::dmat4)) == 0;
}

inline std::size_t hashSections(const auto &sections) {
    std::size_t h = sections.size();
    for (const auto &s : sections) {
        h = hashCombine(h, hashDouble(s.z));
        h = hashCombine(h, hashDouble(s.rMin));
        h = hashCombine(h, hashDouble(s.rMax));
    }
    return h;
}

inline bool sectionsEqual(const auto &a, const auto &b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::bit_cast<uint64_t>(a[i].z) != std::bit_cast<uint64_t>(b[i].z) ||
            std::bit_cast<uint64_t>(a[i].rMin) != std::bit_cast<uint64_t>(b[i].rMin) ||
            std::bit_cast<uint64_t>(a[i].rMax) != std::bit_cast<uint64_t>(b[i].rMax)) {
            return false;
        }
    }
    return true;
}

std::size_t ShapeHash::operator()(const ShapeVariant &v) const {
    std::size_t h = std::hash<std::size_t>{}(v.index());
    return hashCombine(
        h, std::visit(
               detail::overloaded{
                   [](const BoxShape &s) {
                       return hashCombine(hashCombine(hashDouble(s.dx), hashDouble(s.dy)),
                                          hashDouble(s.dz));
                   },
                   [](const TubeShape &s) {
                       std::size_t hh = hashCombine(hashDouble(s.rMin), hashDouble(s.rMax));
                       hh = hashCombine(hh, hashDouble(s.dz));
                       hh = hashCombine(hh, hashDouble(s.phiStart));
                       return hashCombine(hh, hashDouble(s.phiDelta));
                   },
                   [](const CutTubeShape &s) {
                       auto hash = ShapeHash{}(s.tube);
                       for (double component :
                            {s.low.x, s.low.y, s.low.z, s.high.x, s.high.y, s.high.z}) {
                           hash = hashCombine(hash, hashDouble(component));
                       }
                       return hash;
                   },
                   [](const ConeShape &s) {
                       std::size_t hh = hashCombine(hashDouble(s.rMin1), hashDouble(s.rMax1));
                       hh = hashCombine(hh, hashDouble(s.rMin2));
                       hh = hashCombine(hh, hashDouble(s.rMax2));
                       hh = hashCombine(hh, hashDouble(s.dz));
                       hh = hashCombine(hh, hashDouble(s.phiStart));
                       return hashCombine(hh, hashDouble(s.phiDelta));
                   },
                   [](const TrdShape &s) {
                       std::size_t hh = hashCombine(hashDouble(s.dx1), hashDouble(s.dx2));
                       hh = hashCombine(hh, hashDouble(s.dy1));
                       hh = hashCombine(hh, hashDouble(s.dy2));
                       return hashCombine(hh, hashDouble(s.dz));
                   },
                   [](const ParaShape &s) {
                       std::size_t hh = hashCombine(hashDouble(s.dx), hashDouble(s.dy));
                       hh = hashCombine(hh, hashDouble(s.dz));
                       hh = hashCombine(hh, hashDouble(s.alpha));
                       hh = hashCombine(hh, hashDouble(s.theta));
                       return hashCombine(hh, hashDouble(s.phi));
                   },
                   [](const PconShape &s) {
                       std::size_t hh = hashCombine(hashDouble(s.phiStart), hashDouble(s.phiDelta));
                       return hashCombine(hh, hashSections(s.sections));
                   },
                   [](const PgonShape &s) {
                       std::size_t hh = hashCombine(hashDouble(s.phiStart), hashDouble(s.phiDelta));
                       hh = hashCombine(hh, hashInt(s.nSides));
                       return hashCombine(hh, hashSections(s.sections));
                   },
                   [](const TorusShape &s) {
                       std::size_t hh = hashCombine(hashDouble(s.rMin), hashDouble(s.rMax));
                       hh = hashCombine(hh, hashDouble(s.rTor));
                       hh = hashCombine(hh, hashDouble(s.phiStart));
                       return hashCombine(hh, hashDouble(s.phiDelta));
                   },
                   [](const ExtrudedShape &s) {
                       std::size_t hh = s.polygon.size();
                       for (const auto &p : s.polygon) {
                           hh = hashCombine(hh, hashDouble(p.x));
                           hh = hashCombine(hh, hashDouble(p.y));
                       }
                       for (const auto &z : s.sections) {
                           hh = hashCombine(hh, hashDouble(z.z));
                           hh = hashCombine(hh, hashDouble(z.offset.x));
                           hh = hashCombine(hh, hashDouble(z.offset.y));
                           hh = hashCombine(hh, hashDouble(z.scale));
                       }
                       return hh;
                   },
                   [](const GenericTrapShape &s) {
                       auto hh = hashDouble(s.dz);
                       for (const auto &p : s.vertices) {
                           hh = hashCombine(hh, hashDouble(p.x));
                           hh = hashCombine(hh, hashDouble(p.y));
                       }
                       return hh;
                   },
                   [](const TessellatedShape &s) {
                       std::size_t hh = s.triangles.size();
                       for (const auto &tri : s.triangles) {
                           for (const auto &vert : tri.vertices) {
                               hh = hashCombine(hh, hashDouble(vert.x));
                               hh = hashCombine(hh, hashDouble(vert.y));
                               hh = hashCombine(hh, hashDouble(vert.z));
                           }
                       }
                       return hh;
                   },
                   [](const BooleanUnion &s) -> std::size_t {
                       return hashCombine(hashCombine(hashId(s.left), hashId(s.right)),
                                          hashMat(s.rightTransform));
                   },
                   [](const BooleanIntersection &s) -> std::size_t {
                       return hashCombine(hashCombine(hashId(s.left), hashId(s.right)),
                                          hashMat(s.rightTransform));
                   },
                   [](const BooleanSubtraction &s) -> std::size_t {
                       return hashCombine(hashCombine(hashId(s.left), hashId(s.right)),
                                          hashMat(s.rightTransform));
                   },
                   [](const UnknownShape &s) { return std::hash<std::string>{}(s.originalType); },
               },
               v));
}

// Bitwise-equal helper for doubles (exact match, not approximate).
inline bool deq(double a, double b) {
    return std::bit_cast<uint64_t>(a) == std::bit_cast<uint64_t>(b);
}

bool ShapeEqual::operator()(const ShapeVariant &a, const ShapeVariant &b) const {
    return std::visit(
        detail::overloaded{
            // Same-type cases:
            [](const BoxShape &sa, const BoxShape &sb) {
                return deq(sa.dx, sb.dx) && deq(sa.dy, sb.dy) && deq(sa.dz, sb.dz);
            },
            [](const TubeShape &sa, const TubeShape &sb) {
                return deq(sa.rMin, sb.rMin) && deq(sa.rMax, sb.rMax) && deq(sa.dz, sb.dz) &&
                       deq(sa.phiStart, sb.phiStart) && deq(sa.phiDelta, sb.phiDelta);
            },
            [](const CutTubeShape &sa, const CutTubeShape &sb) {
                const auto same = [](glm::dvec3 x, glm::dvec3 y) {
                    return deq(x.x, y.x) && deq(x.y, y.y) && deq(x.z, y.z);
                };
                return ShapeEqual{}(sa.tube, sb.tube) && same(sa.low, sb.low) &&
                       same(sa.high, sb.high);
            },
            [](const ConeShape &sa, const ConeShape &sb) {
                return deq(sa.rMin1, sb.rMin1) && deq(sa.rMax1, sb.rMax1) &&
                       deq(sa.rMin2, sb.rMin2) && deq(sa.rMax2, sb.rMax2) && deq(sa.dz, sb.dz) &&
                       deq(sa.phiStart, sb.phiStart) && deq(sa.phiDelta, sb.phiDelta);
            },
            [](const TrdShape &sa, const TrdShape &sb) {
                return deq(sa.dx1, sb.dx1) && deq(sa.dx2, sb.dx2) && deq(sa.dy1, sb.dy1) &&
                       deq(sa.dy2, sb.dy2) && deq(sa.dz, sb.dz);
            },
            [](const ParaShape &sa, const ParaShape &sb) {
                return deq(sa.dx, sb.dx) && deq(sa.dy, sb.dy) && deq(sa.dz, sb.dz) &&
                       deq(sa.alpha, sb.alpha) && deq(sa.theta, sb.theta) && deq(sa.phi, sb.phi);
            },
            [](const PconShape &sa, const PconShape &sb) {
                return deq(sa.phiStart, sb.phiStart) && deq(sa.phiDelta, sb.phiDelta) &&
                       sectionsEqual(sa.sections, sb.sections);
            },
            [](const PgonShape &sa, const PgonShape &sb) {
                return deq(sa.phiStart, sb.phiStart) && deq(sa.phiDelta, sb.phiDelta) &&
                       sa.nSides == sb.nSides && sectionsEqual(sa.sections, sb.sections);
            },
            [](const TorusShape &sa, const TorusShape &sb) {
                return deq(sa.rMin, sb.rMin) && deq(sa.rMax, sb.rMax) && deq(sa.rTor, sb.rTor) &&
                       deq(sa.phiStart, sb.phiStart) && deq(sa.phiDelta, sb.phiDelta);
            },
            [](const ExtrudedShape &sa, const ExtrudedShape &sb) {
                if (sa.polygon.size() != sb.polygon.size() ||
                    sa.sections.size() != sb.sections.size())
                    return false;
                for (std::size_t i = 0; i < sa.polygon.size(); ++i)
                    if (!deq(sa.polygon[i].x, sb.polygon[i].x) ||
                        !deq(sa.polygon[i].y, sb.polygon[i].y))
                        return false;
                for (std::size_t i = 0; i < sa.sections.size(); ++i) {
                    const auto &x = sa.sections[i], &y = sb.sections[i];
                    if (!deq(x.z, y.z) || !deq(x.offset.x, y.offset.x) ||
                        !deq(x.offset.y, y.offset.y) || !deq(x.scale, y.scale))
                        return false;
                }
                return true;
            },
            [](const GenericTrapShape &sa, const GenericTrapShape &sb) {
                if (!deq(sa.dz, sb.dz))
                    return false;
                for (std::size_t i = 0; i < 8; ++i)
                    if (!deq(sa.vertices[i].x, sb.vertices[i].x) ||
                        !deq(sa.vertices[i].y, sb.vertices[i].y))
                        return false;
                return true;
            },
            [](const TessellatedShape &sa, const TessellatedShape &sb) {
                if (sa.triangles.size() != sb.triangles.size()) {
                    return false;
                }
                return std::memcmp(sa.triangles.data(), sb.triangles.data(),
                                   sa.triangles.size() * sizeof(TessellatedShape::Triangle)) == 0;
            },
            [](const BooleanUnion &sa, const BooleanUnion &sb) {
                return sa.left == sb.left && sa.right == sb.right &&
                       matEqual(sa.rightTransform, sb.rightTransform);
            },
            [](const BooleanIntersection &sa, const BooleanIntersection &sb) {
                return sa.left == sb.left && sa.right == sb.right &&
                       matEqual(sa.rightTransform, sb.rightTransform);
            },
            [](const BooleanSubtraction &sa, const BooleanSubtraction &sb) {
                return sa.left == sb.left && sa.right == sb.right &&
                       matEqual(sa.rightTransform, sb.rightTransform);
            },
            [](const UnknownShape &sa, const UnknownShape &sb) {
                return sa.originalType == sb.originalType;
            },
            // Cross-type case: different types are never equal.
            [](const auto &, const auto &) { return false; },
        },
        a, b);
}

} // namespace

namespace {
uint64_t allocateCatalogId(uint64_t &next) {
    if (next == 0)
        throw std::overflow_error("geometry catalog ID space exhausted");
    const auto result = next;
    next = next == std::numeric_limits<uint64_t>::max() ? 0 : next + 1;
    return result;
}
} // namespace
LogVolId GeometryCatalogs::nextLogVolId() { return LogVolId{allocateCatalogId(nextLogVolId_)}; }
ShapeId GeometryCatalogs::nextShapeId() { return ShapeId{allocateCatalogId(nextShapeId_)}; }
MaterialId GeometryCatalogs::nextMaterialId() {
    return MaterialId{allocateCatalogId(nextMaterialId_)};
}
void GeometryCatalogs::reseedIdCounters() {
    auto reseed = [](const auto &map, uint64_t next) {
        if (next == 0)
            return next;
        for (const auto &[id, value] : map) {
            (void)value;
            if (id.value == std::numeric_limits<uint64_t>::max())
                return uint64_t{0};
            if (id.value >= next)
                next = id.value + 1;
        }
        return next;
    };
    nextLogVolId_ = reseed(logVols, nextLogVolId_);
    nextShapeId_ = reseed(shapes, nextShapeId_);
    nextMaterialId_ = reseed(materials, nextMaterialId_);
}

std::size_t GeometryCatalogs::deduplicateShapes() {
    const std::size_t before = shapes.size();
    if (before <= 1) {
        return 0;
    }

    // Phase 1: remap boolean operand IDs so that shapes referencing the same
    // canonical children hash/compare identically. We iterate in ID order
    // (parents reference children with lower IDs because dispatchTGeoShape
    // creates operands before the composite).
    // Build value → canonical ID map, processing shapes in order.
    std::unordered_map<ShapeVariant, ShapeId, ShapeHash, ShapeEqual> canonical;
    std::unordered_map<ShapeId, ShapeId> remap;

    // Collect and sort shape IDs for deterministic processing order
    std::vector<ShapeId> orderedIds;
    orderedIds.reserve(shapes.size());
    for (const auto &[id, _] : shapes) {
        orderedIds.push_back(id);
    }
    std::sort(orderedIds.begin(), orderedIds.end(),
              [](ShapeId a, ShapeId b) { return a.value < b.value; });

    for (const ShapeId id : orderedIds) {
        auto &shape = shapes.at(id);

        // Rewrite boolean operand references to canonical IDs
        std::visit(
            [&](auto &s) {
                using T = std::decay_t<decltype(s)>;
                if constexpr (std::is_same_v<T, BooleanUnion> ||
                              std::is_same_v<T, BooleanIntersection> ||
                              std::is_same_v<T, BooleanSubtraction>) {
                    if (auto it = remap.find(s.left); it != remap.end()) {
                        s.left = it->second;
                    }
                    if (auto it = remap.find(s.right); it != remap.end()) {
                        s.right = it->second;
                    }
                }
            },
            shape.data);

        auto [it, inserted] = canonical.try_emplace(shape.data, id);
        if (!inserted) {
            remap[id] = it->second;
        }
    }

    if (remap.empty()) {
        return 0;
    }

    // Phase 2: update all logical volumes to use canonical shape IDs
    for (auto &[_, lv] : logVols) {
        if (auto it = remap.find(lv.shapeId); it != remap.end()) {
            lv.shapeId = it->second;
        }
    }

    // Phase 3: remove duplicate shapes
    for (const auto &[dupId, _] : remap) {
        shapes.erase(dupId);
    }

    return before - shapes.size();
}

std::map<LogVolId, LogVolId> GeometryCatalogs::deduplicateVolumeDefinitions() {
    const std::size_t before = logVols.size();
    if (before <= 1) {
        return {};
    }

    // Key: own shape/material plus optional source-level daughter placements.
    // Backends that do not populate daughters retain the old (shapeId, materialId)
    // behavior. Backends that do populate daughters avoid collapsing containers with
    // different prototype subtrees, including placement names used in source paths.
    struct DaughterKey {
        std::string name;
        uint64_t logVol;
        glm::dmat4 localTransform;

        bool operator==(const DaughterKey &o) const {
            return name == o.name && logVol == o.logVol &&
                   matEqual(localTransform, o.localTransform);
        }
    };
    struct Key {
        uint64_t shape;
        uint64_t material;
        std::vector<DaughterKey> daughters;

        // Defaulted == delegates to DaughterKey::operator== which uses bitwise
        // matEqual for transforms, matching the KeyHash behavior.
        bool operator==(const Key &) const = default;
    };
    struct KeyHash {
        std::size_t operator()(const Key &k) const {
            std::size_t h =
                hashCombine(std::hash<uint64_t>{}(k.shape), std::hash<uint64_t>{}(k.material));
            h = hashCombine(h, std::hash<std::size_t>{}(k.daughters.size()));
            for (const auto &d : k.daughters) {
                h = hashCombine(h, std::hash<std::string>{}(d.name));
                h = hashCombine(h, std::hash<uint64_t>{}(d.logVol));
                h = hashCombine(h, hashMat(d.localTransform));
            }
            return h;
        }
    };

    std::unordered_map<Key, LogVolId, KeyHash> canonical;
    std::map<LogVolId, LogVolId> remap;

    enum class VisitState { Visiting, Done };
    std::unordered_map<LogVolId, VisitState> states;

    auto canonicalize = [&](auto &&self, LogVolId id) -> LogVolId {
        if (auto it = remap.find(id); it != remap.end()) {
            return it->second;
        }
        auto lvIt = logVols.find(id);
        if (lvIt == logVols.end()) {
            return id;
        }
        if (auto stateIt = states.find(id); stateIt != states.end()) {
            // Logical-volume daughter graphs should be acyclic. If a backend ever
            // provides a cycle, keep the back-edge as-is rather than recursing forever.
            // Already-done nodes that were remapped are caught by the remap check above.
            return id;
        }

        states[id] = VisitState::Visiting;

        const auto &lv = lvIt->second;
        Key key{lv.shapeId.value, lv.materialId.value, {}};
        key.daughters.reserve(lv.daughters.size());
        for (const auto &daughter : lv.daughters) {
            const auto canonicalDaughter = self(self, daughter.logVolId);
            key.daughters.push_back(
                {daughter.name, canonicalDaughter.value, daughter.localTransform});
        }

        const auto [it, inserted] = canonical.try_emplace(std::move(key), id);
        if (!inserted) {
            remap[id] = it->second;
        }
        states[id] = VisitState::Done;
        return inserted ? id : it->second;
    };

    std::vector<LogVolId> ids;
    ids.reserve(logVols.size());
    for (const auto &[id, _] : logVols) {
        ids.push_back(id);
    }
    std::sort(ids.begin(), ids.end());

    for (const auto id : ids) {
        canonicalize(canonicalize, id);
    }

    if (remap.empty()) {
        return {};
    }

    // Update prototype daughter references as well.
    for (auto &[_, lv] : logVols) {
        for (auto &daughter : lv.daughters) {
            daughter.logVolId = canonicalize(canonicalize, daughter.logVolId);
        }
    }

    // Remove duplicates.
    for (const auto &[dupId, _] : remap) {
        logVols.erase(dupId);
    }

    return remap;
}

std::size_t GeometryCatalogs::deduplicateMaterials() {
    const std::size_t before = materials.size();
    if (before <= 1) {
        return 0;
    }

    struct MatKey {
        std::string name;
        uint64_t density{0};
        bool hasColor{false};
        uint32_t r{0}, g{0}, b{0};

        bool operator==(const MatKey &) const = default;
    };
    struct MatKeyHash {
        std::size_t operator()(const MatKey &k) const {
            std::size_t h = std::hash<std::string>{}(k.name);
            h = hashCombine(h, std::hash<uint64_t>{}(k.density));
            h = hashCombine(h, std::hash<bool>{}(k.hasColor));
            if (k.hasColor) {
                h = hashCombine(h, std::hash<uint32_t>{}(k.r));
                h = hashCombine(h, std::hash<uint32_t>{}(k.g));
                h = hashCombine(h, std::hash<uint32_t>{}(k.b));
            }
            return h;
        }
    };

    auto makeKey = [](const SourceMaterial &m) -> MatKey {
        MatKey k;
        k.name = m.name;
        k.density = std::bit_cast<uint64_t>(m.density);
        k.hasColor = m.color.has_value();
        if (k.hasColor) {
            k.r = std::bit_cast<uint32_t>(m.color->r);
            k.g = std::bit_cast<uint32_t>(m.color->g);
            k.b = std::bit_cast<uint32_t>(m.color->b);
        } else {
            k.r = k.g = k.b = 0;
        }
        return k;
    };

    std::unordered_map<MatKey, MaterialId, MatKeyHash> canonical;
    std::unordered_map<MaterialId, MaterialId> remap;

    // Process in ID order for determinism
    std::vector<MaterialId> ids;
    ids.reserve(materials.size());
    for (const auto &[id, _] : materials) {
        ids.push_back(id);
    }
    std::sort(ids.begin(), ids.end());

    for (const auto id : ids) {
        const auto &mat = materials.at(id);
        auto key = makeKey(mat);
        auto [it, inserted] = canonical.try_emplace(std::move(key), id);
        if (!inserted) {
            remap[id] = it->second;
        }
    }

    if (remap.empty()) {
        return 0;
    }

    // Update all logical volumes to use canonical material IDs
    for (auto &[_, lv] : logVols) {
        if (auto it = remap.find(lv.materialId); it != remap.end()) {
            lv.materialId = it->second;
        }
    }

    // Remove duplicates
    for (const auto &[dupId, _] : remap) {
        materials.erase(dupId);
    }

    return before - materials.size();
}

} // namespace nodehammer::ir::semantic
