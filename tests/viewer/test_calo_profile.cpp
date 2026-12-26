#include <viewer/calo_profile.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <cmath>
#include <limits>
#include <numbers>

using Catch::Approx;
using namespace nodehammer::ir::semantic;
using nodehammer::viewer::CaloProfile;

TEST_CASE("Calorimeter profiles keep the beam hole and return the nearest forward surface") {
    CaloProfile profile;
    const glm::dmat4 identity{1.};
    CHECK_FALSE(profile.distance({1., 0., 0.}));
    REQUIRE(profile.add(TubeShape{15., 20., 25.}, identity));
    REQUIRE(profile.add(TubeShape{10., 12., 25.}, identity));
    CHECK(profile.distance({0., -1., 0.}).value() == Approx(10.));
    CHECK(profile.distance({0.6, 0., -0.8}).value() == Approx(10. / 0.6));
    CHECK_FALSE(profile.distance({0., 0., 1.}));
    CHECK_FALSE(profile.distance({0., 0., -1.}));

    // At the exact rim a cap and the inner wall share an endpoint.
    const auto front = glm::normalize(glm::dvec3{10., 0., 25.});
    CHECK(profile.distance(front).value() == Approx(std::hypot(10., 25.)));
    REQUIRE(profile.add(TubeShape{0., 8., 1.}, glm::translate(identity, {0., 0., 40.})));
    CHECK(profile.distance({0., 0., 1.}).value() == Approx(39.));
    CHECK_FALSE(profile.distance({0., 0., -1.}));
}

TEST_CASE("A solid calorimeter envelope projects oblique rays past the beam axis") {
    CaloProfile profile;
    const PconShape solid{.sections = {{-100., 0., 80.}, {230., 0., 80.}}};
    REQUIRE(profile.add(solid, glm::dmat4{1.}));
    for (int i = -500; i <= 500; ++i) {
        const auto ray = glm::normalize(glm::dvec3{60., 80., i});
        const double wall = 80. / std::hypot(ray.x, ray.y);
        const double depth = i == 0 ? wall : std::min(wall, (i < 0 ? -100. : 230.) / ray.z);
        CHECK(profile.distance(ray).value() == Approx(depth));
    }
}

TEST_CASE("Calorimeter profiles resolve ATLAS forward rays and a reflected detector half") {
    CaloProfile profile;
    const glm::dmat4 identity{1.};
    const PconShape emec{.sections = {{-3050.5, 279., 2070.}, {-2420.5, 324., 2070.}}};
    const TubeShape fcal{72., 449.6, 222.1};
    const double eta = 4.1733922958;
    const glm::dvec3 direction{1. / std::cosh(eta), 0., std::tanh(eta)};
    for (double sign : {1., -1.}) {
        const auto half =
            sign > 0. ? identity : glm::rotate(identity, std::numbers::pi, {0., 1., 0.});
        const glm::dvec3 forward{direction.x, 0., sign * direction.z};
        REQUIRE(profile.add(emec, glm::translate(half, {0., 0., 6734.5})));
        CHECK_FALSE(profile.distance(forward));
        REQUIRE(profile.add(fcal, glm::translate(half, {0., 0., 4935.6})));
        CHECK(profile.distance(forward).value() * forward.z == Approx(sign * 4713.5));
    }
}

TEST_CASE("Calorimeter profiles include slanted walls and coincident-z polycone steps") {
    const glm::dmat4 identity{1.};
    CaloProfile profile;
    REQUIRE(profile.add(ConeShape{6., 8., 10., 12., 10.}, identity));
    CHECK(profile.distance({1., 0., 0.}).value() == Approx(8.));
    const PconShape stepped{.sections = {{9., 1., 8.}, {6., 1., 8.}, {6., 5., 8.}, {3., 5., 8.}}};
    REQUIRE(profile.add(stepped, identity));
    CHECK(profile.distance(glm::normalize(glm::dvec3{3., 0., 6.})).value() ==
          Approx(std::hypot(3., 6.)));
}

TEST_CASE("A ray along a projective cone wall starts at its front rim") {
    CaloProfile profile;
    constexpr double z = 199.2504984502816, r = 108.01846448999395;
    const PconShape wall{.sections = {{z, r, 200.}, {587.3467268070908, 318.41471939281985, 400.}}};
    REQUIRE(profile.add(wall, glm::dmat4{1.}));
    CHECK(profile.distance({0.47659392400496975, 0., 0.8791235587797345}).value() ==
          Approx(std::hypot(r, z)));
}

TEST_CASE("Unsupported calorimeter placements leave the analytic profile unchanged") {
    CaloProfile profile;
    const glm::dmat4 identity{1.};
    const TubeShape tube{1., 2., 3.};
    REQUIRE(profile.add(TubeShape{10., 12., 25.}, identity));
    CHECK_FALSE(profile.add(BoxShape{1., 1., 1.}, identity));
    CHECK_FALSE(profile.add(TubeShape{1., 2., 3., 0., std::numbers::pi}, identity));
    CHECK_FALSE(profile.add(tube, glm::translate(identity, {1., 0., 0.})));
    CHECK_FALSE(profile.add(tube, glm::rotate(identity, 0.2, {0., 1., 0.})));
    CHECK_FALSE(profile.add(tube, glm::scale(identity, {1., 2., 1.})));
    auto invalid = identity;
    invalid[3].z = std::numeric_limits<double>::quiet_NaN();
    CHECK_FALSE(profile.add(tube, invalid));
    CHECK_FALSE(
        profile.add(PconShape{.sections = {{-5., 1., 2.}, {1., 1., 2.}, {3., 5., 2.}}}, identity));
    CHECK(profile.distance({1., 0., 0.}).value() == Approx(10.));
}
