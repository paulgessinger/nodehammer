#include <viewer/camera.hpp>

#include <catch2/catch_test_macros.hpp>

#include <initializer_list>

using namespace nodehammer::viewer;

TEST_CASE("Camera depth covers a second box around a panned orbit target") {
    Camera camera;
    const float radius = camera.frameBounds({13, 3, 13}, {15, 5, 15});
    camera.dolly(30.f, radius);
    camera.pan(5.f, -4.f);
    const auto before = camera;

    // The farthest corner combines coordinates from both ends of the box.
    // Opposite orbits place it on the near and far side of the target.
    const glm::vec3 lo{-3, -12, -8}, hi{24, 28, 28};
    const float reach = glm::distance(camera.target, glm::vec3{lo.x, hi.y, lo.z});
    REQUIRE(camera.near_plane > camera.distance - reach);
    REQUIRE(camera.far_plane < camera.distance + reach);
    camera.includeBounds(lo, hi);
    CHECK(camera.near_plane > 0.f);
    CHECK(camera.near_plane < camera.distance - reach);
    CHECK(camera.far_plane > camera.distance + reach);
    CHECK(camera.target == before.target);
    CHECK(camera.distance == before.distance);
    CHECK(camera.fov_deg == before.fov_deg);
    CHECK(camera.eye() == before.eye());
}

TEST_CASE("Camera depth includes a larger detector without changing the event framing") {
    for (const auto mode : {ProjectionMode::Perspective, ProjectionMode::Orthographic}) {
        Camera camera;
        camera.projection = mode;
        camera.frameBounds({-1, -1, -1}, {1, 1, 1});
        const float distance = camera.distance;
        camera.includeBounds({-10, -10, -400}, {10, 10, 400});
        CHECK(camera.distance == distance);
        CHECK(camera.far_plane > distance + 400.f);
        if (mode == ProjectionMode::Orthographic) {
            CHECK(camera.near_plane < distance - 400.f);
        } else {
            CHECK(camera.near_plane > 0.f);
            CHECK(camera.near_plane < distance);
        }

        // Including a smaller event again must preserve the detector range.
        const auto expanded = camera;
        camera.includeBounds({-1, -1, -1}, {1, 1, 1});
        CHECK(camera.near_plane == expanded.near_plane);
        CHECK(camera.far_plane == expanded.far_plane);

        camera.projection = ProjectionMode::Perspective;
        camera.includeBounds({-10, -10, -400}, {10, 10, 400});
        CHECK(camera.near_plane > 0.f);
    }
}
