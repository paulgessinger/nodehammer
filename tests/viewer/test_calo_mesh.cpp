#include <viewer/calo_mesh.hpp>

#include <tessellation/tessellator.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <limits>

using namespace nodehammer;
using namespace nodehammer::viewer;

namespace {

tessellation::TessellationOutput panel() {
    tessellation::TessellationOutput mesh;
    mesh.vertices = {{{-1, -1, 0}, {}}, {{1, -1, 0}, {}}, {{1, 1, 0}, {}}, {{-1, 1, 0}, {}}};
    mesh.indices = {0, 1, 2, 0, 2, 3};
    return mesh;
}

} // namespace

TEST_CASE("Calorimeter mesh rays find the nearest positive crossing on either face") {
    CaloMesh surface;
    const auto mesh = panel();
    // Enough overlapping placements to split the spatial index. A ray along
    // the beam axis lands on the shared edge and skips the panel at z = 0.
    for (int z = -10; z <= 10; ++z) {
        REQUIRE(surface.add(mesh, glm::translate(glm::dmat4{1.}, glm::dvec3{0., 0., 2. * z})));
    }
    surface.finish();
    CHECK(surface.distance({0., 0., 1.}) == 2.);
    CHECK(surface.distance({0., 0., -1.}) == 2.);
    CHECK_FALSE(surface.distance({1., 0., 0.}));
    CHECK_FALSE(surface.distance(glm::normalize(glm::dvec3{2., 0., 1.})));
}

TEST_CASE("Calorimeter mesh projection preserves openings and transformed panel positions") {
    CaloMesh surface;
    auto mesh = panel();
    mesh.indices.resize(3); // upper left half absent
    const glm::dmat4 world{{0., 2., 0., 0.}, {0., 0., -3., 0.}, {1., 0., 0., 0.}, {5., 1., 0., 1.}};
    REQUIRE(surface.add(mesh, world));
    surface.finish();
    const glm::dvec3 inside{5., 2., 1.};
    const auto hit = surface.distance(glm::normalize(inside));
    REQUIRE(hit);
    CHECK(*hit == Catch::Approx(glm::length(inside)));
    CHECK_FALSE(surface.distance({1., 0., 0.})); // inside the bounds but outside the triangle
    CHECK_FALSE(surface.distance(-glm::normalize(inside)));
}

TEST_CASE("A ray along a rotated phi boundary hits the entrance instead of the grazing face") {
    const auto world = glm::rotate(glm::dmat4{1.}, 0.1, glm::dvec3{0., 0., 1.});
    const glm::dvec3 ray{world[0]};
    tessellation::TessellationOutput mesh;
    mesh.vertices = {
        {{5, 0, -1}, {}}, {{11, 0, 1}, {}}, {{11, 0, -1}, {}}, {{5, 0, 1}, {}}, {{5, 2, 0}, {}}};
    mesh.indices = {0, 1, 2};
    CaloMesh surface;
    REQUIRE(surface.add(mesh, world));
    surface.finish();
    CHECK_FALSE(surface.distance(ray));

    mesh.indices = {0, 3, 4};
    REQUIRE(surface.add(mesh, world));
    surface.finish();
    const auto hit = surface.distance(ray);
    REQUIRE(hit);
    CHECK(*hit == Catch::Approx(5.));
}

TEST_CASE("Calorimeter mesh rims tolerate float rounding while retaining real gaps") {
    auto mesh = panel();
    mesh.vertices.at(0).position.x = mesh.vertices.at(3).position.x = 1.f / 3.f;
    for (double angle : {0., 0.7}) {
        CAPTURE(angle);
        const auto rotation = glm::rotate(glm::dmat4{1.}, angle, glm::dvec3{0., 0., 1.});
        CaloMesh surface;
        REQUIRE(surface.add(mesh, glm::translate(rotation, glm::dvec3{0., 0., 5.})));
        surface.finish();
        // The ideal rim is just outside its rounded single-precision edge.
        // At angle zero the unpadded bounding box would also reject the ray.
        const auto ray = [&](double x) {
            return glm::normalize(glm::dmat3{rotation} * glm::dvec3{x, 0., 5.});
        };
        const auto hit = surface.distance(ray(1. / 3.));
        REQUIRE(hit);
        CHECK(*hit == Catch::Approx(glm::length(glm::dvec3{1. / 3., 0., 5.})));
        CHECK_FALSE(surface.distance(ray(1. / 3. - 1.e-4)));
    }
}

TEST_CASE("Unusable calorimeter mesh placements cannot erase or poison other surfaces") {
    CaloMesh surface;
    const auto world = glm::translate(glm::dmat4{1.}, glm::dvec3{0., 0., 5.});
    auto mesh = panel();
    mesh.vertices.front().position.z = std::numeric_limits<float>::quiet_NaN();
    mesh.indices = {0, 1, 2, 99, 1, 2, 1, 1, 1, 0};
    CHECK_FALSE(surface.add(mesh, world));
    surface.finish();
    CHECK_FALSE(surface.distance({0., 0., 1.}));

    mesh.indices.insert(mesh.indices.begin(), {1, 2, 3});
    REQUIRE(surface.add(mesh, world));
    CHECK_FALSE(surface.add(panel(), glm::scale(world, glm::dvec3{1., 1., 0.})));
    mesh.succeeded = false;
    CHECK_FALSE(surface.add(mesh, world));
    CHECK_FALSE(surface.truncated());
    mesh.succeeded = true;
    mesh.indices.resize(3 * 262144);
    CHECK_FALSE(surface.add(mesh, world)); // the first valid triangle consumed part of the budget
    CHECK(surface.truncated());
    surface.finish();
    CHECK(surface.distance({0., 0., 1.}) == 5.);
}
