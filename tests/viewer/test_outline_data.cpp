#include <viewer/outline_data.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>

using namespace nodehammer::ir::semantic;
using nodehammer::viewer::makeOutlineMesh;

TEST_CASE("Outline adjacency welds flat-shaded corners without triangulation diagonals") {
    GeometryCatalogs source;
    const auto box = source.nextShapeId();
    const auto trap = source.nextShapeId();
    source.shapes[box] = {box, BoxShape{0.84, 3.6, 0.00625}};
    source.shapes[trap] = {trap, TrdShape{0.85, 1.45, 0.00625, 0.00625, 3.4}};
    for (const auto id : {box, trap}) {
        const auto mesh = makeOutlineMesh(source, id);
        REQUIRE(mesh.edges.size() == 12);
        for (const auto &edge : mesh.edges) {
            // Both normals point away from the (interior) local origin.
            CHECK(glm::dot(edge.normal_a, edge.a) > 0.f);
            CHECK(glm::dot(edge.normal_b, edge.a) > 0.f);
            CHECK(glm::length(edge.b - edge.a) > 0.f);
        }
    }
}

TEST_CASE("Outline adjacency keeps a Boolean solid's curved edge and inner rim") {
    GeometryCatalogs source;
    const auto trap = source.nextShapeId();
    const auto ring = source.nextShapeId();
    const auto sensor = source.nextShapeId();
    source.shapes[trap] = {trap, TrdShape{2., 3., 5., 5., 0.05}};
    source.shapes[ring] = {ring, TubeShape{1., 4., 1.}};
    source.shapes[sensor] = {sensor, BooleanIntersection{trap, ring}};
    const auto mesh = makeOutlineMesh(source, sensor);
    const auto hasRim = [&](float radius) {
        return std::ranges::any_of(mesh.edges, [&](const auto &edge) {
            return std::abs(glm::length(glm::vec2{edge.a}) - radius) < 1.e-4f &&
                   std::abs(glm::length(glm::vec2{edge.b}) - radius) < 1.e-4f &&
                   edge.a.z == edge.b.z;
        });
    };
    CHECK(hasRim(1.f));
    CHECK(hasRim(4.f));
}

TEST_CASE("Outline mesh skips unavailable source shapes") {
    GeometryCatalogs source;
    const auto id = source.nextShapeId();
    source.shapes[id] = {id, UnknownShape{}};
    CHECK(makeOutlineMesh(source, id).edges.empty());
}
