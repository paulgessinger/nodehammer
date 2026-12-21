// Opt-in differential check of the two CMS 2018 imports. See docs/cms.md.
#include <ir/semantic/flatbuffer.hpp>
#include <tessellation/boolean_tessellator.hpp>
#include <tessellation/primitive_tessellator.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <numbers>
#include <set>
#include <stdexcept>

namespace {
using namespace nodehammer;
using namespace nodehammer::ir::semantic;
using namespace nodehammer::tessellation;

void require(bool ok, const std::string &message) {
    if (!ok) {
        throw std::runtime_error(message);
    }
}

Scene load(const std::filesystem::path &path) {
    auto scene = readFlatbuffer(path);
    require(scene.validate() == 2104795, "unexpected CMS occurrence count");
    require(scene.materials.size() == 385, "unexpected material count");
    require(scene.shapes.size() == 4608, "unexpected shape count (disable deduplicate_shapes)");
    std::size_t traps = 0, cuts = 0;
    PrimitiveTessellator tess;
    for (const auto &[id, shape] : scene.shapes) {
        const bool trap = std::holds_alternative<GenericTrapShape>(shape.data);
        const bool cut = std::holds_alternative<CutTubeShape>(shape.data);
        require(!std::holds_alternative<UnknownShape>(shape.data) &&
                    !std::holds_alternative<TessellatedShape>(shape.data),
                "unexpected shape fallback");
        if (!trap && !cut) {
            continue;
        }
        traps += trap;
        cuts += cut;
        const auto mesh = tess.tessellate(shape.data, {});
        for (const auto &v : mesh.vertices) {
            require(std::abs(glm::length(v.normal) - 1.f) < 1e-5f,
                    "invalid normal for shape " + std::to_string(id.value));
        }
        DiagnosticList diags;
        const auto solid = meshToManifold(mesh, diags, "CMS");
        require(mesh.succeeded && solid && solid->Status() == manifold::Manifold::Error::NoError &&
                    solid->Volume() > 0,
                "invalid CMS mesh for shape " + std::to_string(id.value));
    }
    require(traps == 1107 && cuts == 144, "unexpected trap or cut tube count");
    std::cout << path << " " << std::filesystem::file_size(path) << " bytes, "
              << scene.shapes.size() << " shapes, " << traps << " traps, " << cuts
              << " cut tubes\n";
    return scene;
}

struct Comparison {
    const Scene &root;
    const Scene &gdml;
    std::size_t visited = 0, reflected = 0;
    double positionError = 0, rotationError = 0;

    std::set<std::pair<ShapeId, ShapeId>> checked{};

    void compareShape(ShapeId a, ShapeId b) {
        if (!checked.emplace(a, b).second) {
            return;
        }
        const auto &left = root.shapes.at(a).data;
        const auto &right = gdml.shapes.at(b).data;
        require(left.index() == right.index(), "different shape types");
        if (const auto *trap = std::get_if<GenericTrapShape>(&left)) {
            const auto &other = std::get<GenericTrapShape>(right);
            // Either winding and any starting corner are valid. Both ends
            // must use the same permutation to preserve the lateral faces.
            bool found = false;
            for (std::size_t start = 0; start < 4; ++start) {
                for (std::size_t step : {1u, 3u}) {
                    bool match = true;
                    for (std::size_t i = 0; i < 8; ++i) {
                        const auto j = (i / 4) * 4 + (start + step * i) % 4;
                        match &= glm::length(trap->vertices[i] - other.vertices[j]) < 1e-5;
                    }
                    found |= match;
                }
            }
            require(found && std::abs(trap->dz - other.dz) < 1e-5,
                    "trap corner mismatch at " + std::to_string(a.value));
        } else if (const auto *cut = std::get_if<CutTubeShape>(&left)) {
            const auto &other = std::get<CutTubeShape>(right);
            const auto &t = cut->tube, &u = other.tube;
            require(std::abs(t.rMin - u.rMin) < 1e-5 && std::abs(t.rMax - u.rMax) < 1e-5 &&
                        std::abs(t.dz - u.dz) < 1e-5 && std::abs(t.phiDelta - u.phiDelta) < 1e-7 &&
                        std::abs(std::remainder(t.phiStart - u.phiStart, 2 * std::numbers::pi)) <
                            1e-7 &&
                        glm::length(cut->low - other.low) < 1e-7 &&
                        glm::length(cut->high - other.high) < 1e-7,
                    "cut tube mismatch at " + std::to_string(a.value));
        } else if (isBooleanShape(left)) {
            std::visit(
                [&](const auto &op) {
                    using T = std::decay_t<decltype(op)>;
                    if constexpr (is_boolean_shape_v<T>) {
                        const auto &other = std::get<T>(right);
                        compareShape(op.left, other.left);
                        compareShape(op.right, other.right);
                        for (int c = 0; c < 4; ++c) {
                            require(glm::length(op.rightTransform[c] - other.rightTransform[c]) <
                                        1e-5,
                                    "Boolean operand transform mismatch");
                        }
                    }
                },
                left);
        }
    }

    void visit(const DaughterPlacement &a, const DaughterPlacement &b, glm::dmat4 x, glm::dmat4 y) {
        x *= a.localTransform;
        y *= b.localTransform;
        ++visited;
        reflected += glm::determinant(glm::dmat3(x)) < 0;
        positionError = std::max(positionError, glm::length(x[3] - y[3]));
        for (int i = 0; i < 3; ++i) {
            rotationError = std::max(rotationError, glm::length(x[i] - y[i]));
        }
        const auto &u = root.logVols.at(a.logVolId);
        const auto &v = gdml.logVols.at(b.logVolId);
        compareShape(u.shapeId, v.shapeId);
        if (u.daughters.size() != v.daughters.size() ||
            std::abs(root.materials.at(u.materialId).density -
                     gdml.materials.at(v.materialId).density) > 1e-6) {
            throw std::runtime_error("placement mismatch at " + a.name);
        }
        for (std::size_t i = 0; i < u.daughters.size(); ++i) {
            visit(u.daughters[i], v.daughters[i], x, y);
        }
    }
};
} // namespace

int main(int argc, char **argv) try {
    require(argc == 3, "usage: nodehammer_cms_bench ROOT.nhb.zst GDML.nhb.zst");
    const auto start = std::chrono::steady_clock::now();
    const auto root = load(argv[1]);
    const auto gdml = load(argv[2]);
    require(root.metadata.defaultSourceSystem == "tgeo" &&
                gdml.metadata.defaultSourceSystem == "geant4",
            "expected TGeo followed by Geant4");
    Comparison check{root, gdml};
    check.visit(root.root, gdml.root, glm::dmat4{1}, glm::dmat4{1});
    const auto elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start);
    std::cout << check.visited << " placements, " << check.reflected << " reflected, max errors "
              << check.positionError << " cm and " << check.rotationError << " per axis, "
              << elapsed.count() << " s\n";
    require(check.reflected == 585439 && check.positionError < 1e-5 && check.rotationError < 1e-7,
            "CMS transform mismatch");
    return 0;
} catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
}
