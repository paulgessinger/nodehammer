#include <viewer/progressive_aa.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

using namespace nodehammer::viewer;
using Catch::Matchers::WithinAbs;

TEST_CASE("Progressive AA takes one sample per still frame and stops at the requested count") {
    for (int count : {2, 8, 13, 32}) {
        CAPTURE(count);
        ProgressiveAa aa;
        ProgressiveAa::View view{.allow_aa = true};
        view.quality.progressive_aa_samples = count;
        const auto moving = aa.update(view, 0.0, true, false);
        CHECK(moving.render_scene);
        CHECK_FALSE(moving.use_history);
        CHECK_FALSE(aa.update(view, 0.1, false, false).use_history);
        CHECK(aa.pending());
        for (int i = 1; i <= count; ++i) {
            // A slow GPU can take longer than the old one-second settle window.
            const auto frame = aa.update(view, 0.25 * i, false, i == 1);
            CHECK(frame.render_scene);
            CHECK(frame.use_history);
            CHECK(frame.sample == i);
            CHECK(aa.pending() == (i < count));
        }
        const auto done = aa.update(view, 10.0, false, false);
        CHECK_FALSE(done.render_scene);
        CHECK(done.use_history);
        CHECK(done.sample == 0);
        CHECK_FALSE(aa.pending());
    }
}

TEST_CASE("Progressive AA discards stale history before displaying a changed view") {
    ProgressiveAa aa;
    ProgressiveAa::View view{.allow_aa = true};
    view.quality.progressive_aa_samples = 2;
    REQUIRE(aa.update(view, 0.0, false, false).render_scene);
    REQUIRE(aa.update(view, 1.0, false, false).sample == 1);
    REQUIRE(aa.update(view, 2.0, false, false).sample == 2);
    bool busy = false;
    SECTION("camera or job") { busy = true; }
    SECTION("resize") { view.output_size = {1001, 701}; }
    SECTION("lighting or event edit") { ++view.revision; }
    SECTION("studio rotation") { view.quality.studio_rotation_deg = 90.f; }
    SECTION("wedge light") { view.quality.wedge_light = true; }
    SECTION("shadows") { view.quality.cast_shadows = false; }
    SECTION("cut geometry") { view.cut_ready = true; }
    SECTION("shader cut") { view.cut_start = 45.f; }
    SECTION("quality") { view.quality.enable_ao = false; }
    SECTION("new count") { view.quality.progressive_aa_samples = 13; }
    SECTION("off") { view.quality.progressive_aa_samples = 1; }
    SECTION("debug") { view.quality.debug_view = DebugView::Depth; }
    SECTION("export or unavailable target") { view.allow_aa = false; }
    const auto first = aa.update(view, 3.0, busy, false);
    CHECK(first.render_scene);
    CHECK_FALSE(first.use_history);
    CHECK(first.sample == 0);
    const auto next = aa.update(view, 4.5, false, false);
    const bool enabled = view.allow_aa && view.quality.progressive_aa_samples > 1 &&
                         view.quality.debug_view == DebugView::Off;
    CHECK(next.use_history == enabled);
    CHECK(next.sample == (enabled ? 1 : 0));
}

TEST_CASE("Progressive AA restarts an incomplete average when scene resolution changes") {
    ProgressiveAa aa;
    ProgressiveAa::View view{.allow_aa = true};
    view.quality.pause_when_static = false;
    view.quality.enable_fxaa = false;
    REQUIRE(aa.update(view, 0.0, false, false).render_scene);
    REQUIRE(aa.update(view, 1.0, false, false).sample == 1);
    REQUIRE(aa.update(view, 2.0, false, false).sample == 2);
    CHECK(aa.update(view, 3.0, false, true).sample == 1);
    CHECK(aa.update(view, 4.0, true, false).sample == 0);
    CHECK(aa.update(view, 5.0, false, false).sample == 1);
}

TEST_CASE("Progressive AA offsets span a centered pixel for every count") {
    for (int count = 2; count <= RenderQualitySettings::kMaxProgressiveSamples; ++count) {
        CAPTURE(count);
        glm::vec2 total{0.f};
        for (int i = 1; i <= count; ++i) {
            const auto offset = ProgressiveAa::offsetPixels(i, count);
            CHECK(glm::all(glm::lessThan(glm::abs(offset), glm::vec2{0.5f})));
            for (int j = 1; j < i; ++j) {
                const auto other = ProgressiveAa::offsetPixels(j, count);
                REQUIRE(offset.x != other.x);
                REQUIRE(offset.y != other.y);
            }
            total += offset;
        }
        CHECK(glm::length(total) < 1e-5f);
    }
}

TEST_CASE("Progressive AA shifts both camera projections without changing depth or picking") {
    Camera camera;
    const glm::vec2 offset{0.00025f, -0.0005f};
    for (auto projection : {ProjectionMode::Perspective, ProjectionMode::Orthographic}) {
        camera.projection = projection;
        for (bool gl : {false, true}) {
            for (bool reverse : {false, true}) {
                const auto centered = camera.proj(1.5f, gl, reverse);
                const auto shifted = camera.proj(1.5f, gl, reverse, offset);
                for (float z : {-1.f, -50.f}) {
                    const glm::vec4 p{0.2f, 0.1f, z, 1.f};
                    const auto a = centered * p;
                    const auto b = shifted * p;
                    CHECK_THAT(b.x / b.w - a.x / a.w, WithinAbs(offset.x, 1e-6));
                    CHECK_THAT(b.y / b.w - a.y / a.w, WithinAbs(offset.y, 1e-6));
                    CHECK(a.z == b.z);
                    CHECK(a.w == b.w);
                }
                CHECK(camera.proj(1.5f, gl, reverse) == centered);
            }
        }
    }
}
