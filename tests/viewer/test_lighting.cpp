#include <viewer/lighting.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <limits>

using namespace nodehammer::viewer;
using Catch::Approx;

TEST_CASE("Studio lighting lookup undoes the detector azimuth and local tilt",
          "[viewer][lighting]") {
    const glm::vec3 x{1, 0, 0}, y{0, 1, 0}, z{0, 0, 1};
    CHECK(studioLookupRotation(0, 0) == glm::mat3{1.f});
    CHECK(glm::distance(studioLookupRotation(90, 0) * y, x) < 1e-6f);
    CHECK(glm::distance(studioLookupRotation(0, 90) * x, z) < 1e-6f);
    // A +90 degree local tilt maps Z to X before the azimuth maps X to Y.
    const auto both = studioLookupRotation(90, 90);
    CHECK(glm::distance(both * y, z) < 1e-6f);
    CHECK(glm::distance(both * -x, y) < 1e-6f);
    CHECK(glm::determinant(both) == Approx(1.f));
}

TEST_CASE("Wedge light follows the removed sector across zero and major arcs",
          "[viewer][lighting]") {
    const auto check = [](float start, float end, float tilt, glm::vec3 expected) {
        CAPTURE(start, end, tilt);
        const auto light = wedgeLightDirection(true, start, end, tilt);
        REQUIRE(light.has_value());
        CHECK(glm::distance(*light, glm::normalize(expected)) < 1e-6f);
    };
    check(0, 90, 0, {1, 1, 0});
    check(315, 45, 0, {1, 0, 0});
    check(45, 315, 0, {-1, 0, 0});
    check(0, 180, 45, {0, 1, 1});
    check(-45, 405, -45, {1, 0, -1});
    check(270, 360, 0, {1, -1, 0});
}

TEST_CASE("Wedge lighting requires an open sector", "[viewer][lighting]") {
    CHECK_FALSE(wedgeLightDirection(false, 0, 90, 0));
    CHECK_FALSE(wedgeLightDirection(true, 60, 60, 0));
    CHECK_FALSE(wedgeLightDirection(true, 0, 360, 0));
    CHECK_FALSE(wedgeLightDirection(true, 360, 0, 0));
    CHECK_FALSE(wedgeLightDirection(true, 0, 1e-5f, 0));
    CHECK_FALSE(wedgeLightDirection(true, 1e-5f, 0, 0));
    CHECK_FALSE(wedgeLightDirection(true, 0, 90, std::numeric_limits<float>::quiet_NaN()));
}

TEST_CASE("Studio and wedge shadows track their own light directions", "[viewer][lighting]") {
    Config cfg;
    cfg.angle_cut = true;
    cfg.angle_cut_start_deg = 315.f;
    cfg.angle_cut_end_deg = 45.f;
    RenderQualitySettings quality;
    quality.sky_model = SkyModel::Studio;
    quality.wedge_light = true;
    quality.wedge_light_tilt_deg = 0.f;
    const auto both = sceneLighting(cfg, quality, false);
    REQUIRE(both.studio_key);
    REQUIRE(both.studio_shadow);
    REQUIRE(both.wedge_shadow);
    CHECK(both.studio_shadow->direction == *both.studio_key);
    CHECK(both.wedge_shadow->direction == glm::vec3{both.wedge});
    CHECK(both.wedge_shadow->direction.x == Approx(1.f));
    CHECK(both.studio_shadow != both.wedge_shadow);

    quality.studio_rotation_deg = 60.f;
    const auto rotated = sceneLighting(cfg, quality, false);
    CHECK(rotated.lookup != both.lookup);
    CHECK(rotated.studio_shadow != both.studio_shadow);
    CHECK(rotated.wedge_shadow == both.wedge_shadow);

    quality.wedge_light_tilt_deg = 20.f;
    const auto tilted = sceneLighting(cfg, quality, false);
    CHECK(tilted.studio_shadow == rotated.studio_shadow);
    CHECK(tilted.wedge_shadow != rotated.wedge_shadow);

    quality.studio_intensity = 0.5f;
    quality.wedge_light_intensity = 5.f;
    const auto adjusted = sceneLighting(cfg, quality, false);
    CHECK(adjusted.studio_shadow == tilted.studio_shadow);
    CHECK(adjusted.wedge_shadow == tilted.wedge_shadow);
}

TEST_CASE("Only active lights request a shadow map", "[viewer][lighting]") {
    Config cfg;
    RenderQualitySettings quality;
    const auto defaults = sceneLighting(cfg, quality, false);
    CHECK_FALSE(defaults.studio_shadow);
    CHECK_FALSE(defaults.wedge_shadow);

    quality.sky_model = SkyModel::Studio;
    quality.wedge_light = true;
    const auto closed = sceneLighting(cfg, quality, false);
    REQUIRE(closed.studio_shadow);
    CHECK(closed.studio_shadow->cut == ShadowCut{});
    CHECK_FALSE(closed.wedge_shadow);
    CHECK(closed.wedge.w == 0.f);

    cfg.angle_cut = true;
    const auto both = sceneLighting(cfg, quality, false);
    REQUIRE(both.studio_shadow);
    REQUIRE(both.wedge_shadow);
    SECTION("wedge disabled or dark") {
        quality.wedge_light = false;
        const auto disabled = sceneLighting(cfg, quality, false);
        CHECK(disabled.studio_shadow == both.studio_shadow);
        CHECK_FALSE(disabled.wedge_shadow);
        quality.wedge_light = true;
        quality.wedge_light_intensity = 0.f;
        const auto dark = sceneLighting(cfg, quality, false);
        CHECK(dark.studio_shadow == both.studio_shadow);
        CHECK_FALSE(dark.wedge_shadow);
    }
    SECTION("studio dark or unavailable") {
        quality.studio_intensity = 0.f;
        const auto dark = sceneLighting(cfg, quality, false);
        CHECK_FALSE(dark.studio_shadow);
        CHECK(dark.wedge_shadow == both.wedge_shadow);
        quality.sky_model = SkyModel::Nishita;
        quality.studio_intensity = 1.f;
        const auto sky = sceneLighting(cfg, quality, false);
        CHECK_FALSE(sky.studio_shadow);
        CHECK(sky.wedge_shadow == both.wedge_shadow);
    }
    const auto check_unshadowed = [&] {
        const auto lights = sceneLighting(cfg, quality, false);
        CHECK_FALSE(lights.studio_shadow);
        CHECK_FALSE(lights.wedge_shadow);
        CHECK(lights.wedge == both.wedge);
        CHECK(lights.studio_key == both.studio_key);
    };
    SECTION("shadows disabled") {
        quality.cast_shadows = false;
        check_unshadowed();
    }
    SECTION("debug view") {
        quality.debug_view = DebugView::Overdraw;
        check_unshadowed();
    }
    SECTION("PBR disabled") {
        cfg.enable_pbr = false;
        const auto lambert = sceneLighting(cfg, quality, false);
        CHECK_FALSE(lambert.studio_shadow);
        CHECK_FALSE(lambert.wedge_shadow);
        CHECK_FALSE(lambert.studio_key);
        CHECK(lambert.wedge.w == 0.f);
    }
}

TEST_CASE("Both shadow maps follow instance, shader and baked cuts", "[viewer][lighting]") {
    Config cfg;
    RenderQualitySettings quality;
    quality.sky_model = SkyModel::Studio;
    quality.wedge_light = true;
    const auto check = [&](bool ready, const ShadowCut &expected) {
        const auto lights = sceneLighting(cfg, quality, ready);
        REQUIRE(lights.studio_shadow);
        REQUIRE(lights.wedge_shadow);
        CHECK(lights.studio_shadow->cut == expected);
        CHECK(lights.wedge_shadow->cut == expected);
    };
    cfg.angle_cut = true;
    cfg.shader_angle_cut = false;
    check(false, {0.f, 90.f, false, true});
    cfg.shader_angle_cut = true;
    check(false, {0.f, 90.f, true, true});

    cfg.angle_cut = false;
    cfg.shader_angle_cut = false;
    cfg.boolean_cut = true;
    cfg.angle_cut_start_deg = 315.f;
    cfg.angle_cut_end_deg = 45.f;
    check(false, {315.f, 45.f, true, true});
    check(true, {});
    CHECK(sceneLighting(cfg, quality, true).wedge == sceneLighting(cfg, quality, false).wedge);
}

TEST_CASE("Directional shadow map encloses a translated detector with reversed depth",
          "[viewer][lighting]") {
    const glm::vec3 lo{-10, 52, -135}, hi{46, 80, 19};
    const auto center = (lo + hi) * 0.5f;
    for (const auto light :
         {glm::vec3{3, -7, 2}, glm::vec3{-3, 5, -12}, glm::vec3{0, 0, 1}, glm::vec3{0, 0, -1}}) {
        CAPTURE(light.x, light.y, light.z);
        const auto shadow = shadowProjection(lo, hi, light, 2048);
        const auto project = [&](glm::vec3 p) { return shadow.world_to_light * glm::vec4{p, 1}; };
        CHECK(glm::distance(project(center), glm::vec4{0, 0, 0.5f, 1}) < 1e-6f);
        const auto closer = project(center + glm::normalize(light) * (0.25f * shadow.depth_span));
        CHECK(glm::distance(closer, glm::vec4{0, 0, 0.75f, 1}) < 1e-6f);
        float extent = 0.f;
        for (const float x : {lo.x, hi.x}) {
            for (const float y : {lo.y, hi.y}) {
                for (const float z : {lo.z, hi.z}) {
                    const auto p = project({x, y, z});
                    CHECK(p.w == 1.f);
                    CHECK(p.z > 0.f);
                    CHECK(p.z < 1.f);
                    extent = std::max({extent, std::abs(p.x), std::abs(p.y)});
                }
            }
        }
        CHECK(extent > 0.95f);
        CHECK(extent < 1.f);
    }
}

TEST_CASE("Directional shadow map uses square texels with upright beam axis",
          "[viewer][lighting]") {
    const glm::vec3 lo{-8, -9, -10}, hi{8, 9, 10}, light{1, 0, 0};
    const auto a = shadowProjection(lo, hi, light, 1024);
    const auto b = shadowProjection(lo, hi, light, 2048);
    CHECK(a.world_to_light == b.world_to_light);
    CHECK(a.texel_world == Approx(2 * b.texel_world));
    const auto right = a.world_to_light * glm::vec4{0, a.texel_world, 0, 0};
    const auto up = a.world_to_light * glm::vec4{0, 0, a.texel_world, 0};
    CHECK(right.x == Approx(2.f / 1024));
    CHECK(up.y == Approx(2.f / 1024));
    const auto flat = shadowProjection({0, -1, -2}, {0, 1, 2}, light, 512);
    CHECK(flat.depth_span > 0.f);
    CHECK((flat.world_to_light * glm::vec4{0, 0, 0, 1}).z == Approx(0.5f));
}
