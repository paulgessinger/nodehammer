#include <viewer/calo_projection.hpp>

#include <ir/semantic/occurrence_index.hpp>
#include <tessellation/boolean_tessellator.hpp>
#include <tessellation/primitive_tessellator.hpp>

#include <algorithm>
#include <exception>
#include <unordered_set>

namespace nodehammer::viewer {
namespace {
using namespace ir::semantic;

// Select only the source branches that contain marked volumes. Work over
// logical definitions first: ATLAS has millions of unmarked placements.
struct Branch {
    bool marked{};
    std::vector<const DaughterPlacement *> children{};
};

auto projectionBranches(const Scene &source, std::span<const std::string> volumes) {
    std::unordered_set<std::string_view> names(volumes.begin(), volumes.end());
    ankerl::unordered_dense::map<LogVolId, Branch> branches;
    auto order = SourceOccurrenceIndex{source, source.root.logVolId}.volumeOrder;
    for (auto id : order) {
        const auto &volume = source.logVols.at(id);
        Branch branch{.marked = names.contains(volume.name)};
        for (const auto &daughter : volume.daughters) {
            if (branches.contains(daughter.logVolId)) {
                branch.children.push_back(&daughter);
            }
        }
        if (branch.marked || !branch.children.empty()) {
            branches.emplace(id, std::move(branch));
        }
    }
    return branches;
}
} // namespace

std::shared_ptr<const CaloProjection> CaloProjection::build(const Scene &source,
                                                            std::span<const std::string> volumes) {
    if (volumes.empty()) {
        return {};
    }
    auto result = std::make_shared<CaloProjection>();
    if (source.detector) {
        result->revision_ = source.detector->revision;
    }
    if (source.logVols.empty()) {
        return result;
    }
    const auto branches = projectionBranches(source, volumes);
    if (branches.empty()) {
        return result;
    }

    // Visit placements with their full transform, caching each local mesh once.
    // The limit protects against accidental matches on repeated fine structure.
    constexpr std::size_t max_placements = 4096;
    std::size_t visited = 0;
    ankerl::unordered_dense::map<ShapeId, tessellation::TessellationOutput> meshes;
    const tessellation::PrimitiveTessellator primitives;
    const auto add = [&](ShapeId id, const glm::dmat4 &world) {
        const auto &shape = source.shapes.at(id).data;
        if (result->profile_.add(shape, world)) {
            return;
        }
        const auto [it, fresh] = meshes.try_emplace(id);
        if (fresh) {
            try {
                it->second =
                    isBooleanShape(shape)
                        ? tessellation::tessellateBooleanShape(shape, source, primitives, {})
                        : primitives.tessellate(shape, {});
            } catch (const std::exception &) {
                // One unsupported envelope must not invalidate other surfaces.
                it->second.succeeded = false;
            }
        }
        if (!result->mesh_.add(it->second, world) && !result->mesh_.fits(it->second)) {
            // Do not retain oversized tessellations for later placements.
            it->second = {};
        }
    };

    struct Frame {
        const DaughterPlacement &placement;
        glm::dmat4 world;
        std::size_t next{};
    };
    std::vector<Frame> stack{{source.root, source.root.localTransform}};
    while (!stack.empty()) {
        auto &frame = stack.back();
        const auto id = frame.placement.logVolId;
        const auto &branch = branches.at(id);
        if (frame.next == 0 && branch.marked) {
            if (visited == max_placements) {
                result->truncated_ = true;
                break;
            }
            ++visited;
            add(source.logVols.at(id).shapeId, frame.world);
        }
        if (frame.next == branch.children.size()) {
            stack.pop_back();
        } else {
            const auto &child = *branch.children.at(frame.next++);
            stack.push_back({child, frame.world * child.localTransform});
        }
    }
    result->mesh_.finish();
    return result;
}

std::optional<double> CaloProjection::distance(glm::dvec3 ray) const {
    const auto profile = profile_.distance(ray);
    const auto mesh = mesh_.distance(ray);
    if (profile && mesh) {
        return std::min(*profile, *mesh);
    }
    return profile ? profile : mesh;
}

} // namespace nodehammer::viewer
