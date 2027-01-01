#include <viewer/progressive_aa.hpp>

#include <algorithm>
#include <vector>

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
    SECTION("background color") { view.quality.background.color = {1.f, 1.f, 1.f}; }
    SECTION("background override") {
        view.quality.background_override = BackgroundSpec{BackgroundMode::Solid, {0.f, 0.f, 0.f}};
    }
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

TEST_CASE("Restoring full detail after motion uses just one AA settle delay") {
    ProgressiveAa aa;
    ProgressiveAa::View view{.allow_aa = true};
    view.quality.progressive_aa_samples = 4;
    CHECK(aa.update(view, 0., true, false, true).render_scene);
    CHECK_FALSE(aa.update(view, 0.19, false, false, true).use_history);
    SECTION("first still frame starts accumulating") {
        const auto frame = aa.update(view, 0.21, false, false);
        CHECK(frame.render_scene);
        CHECK(frame.sample == 1);
    }
    SECTION("a simultaneous edit still restarts the delay") {
        ++view.revision;
        CHECK_FALSE(aa.update(view, 0.21, false, false).use_history);
        CHECK(aa.update(view, 0.42, false, false).sample == 1);
    }
    SECTION("without AA the settled frame still redraws after a long gap") {
        ProgressiveAa no_aa;
        view.allow_aa = false;
        REQUIRE(no_aa.update(view, 0., true, false, true).render_scene);
        CHECK(no_aa.motionPreview());
        CHECK(no_aa.update(view, 2., false, false).render_scene);
        CHECK_FALSE(no_aa.motionPreview());
        CHECK_FALSE(no_aa.update(view, 2.1, false, false).render_scene);
    }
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

TEST_CASE("A static cut preview reuses the scene until an edit or the capped upload") {
    ProgressiveAa aa;
    ProgressiveAa::View view{.allow_aa = true, .cut_preview = true};
    REQUIRE(aa.update(view, 0., false, false).render_scene);
    CHECK_FALSE(aa.update(view, 0.02, false, false).render_scene);
    CHECK_FALSE(aa.update(view, 1., false, false).use_history);
    CHECK_FALSE(aa.pending());
    CHECK(aa.update(view, 1.1, true, false).render_scene);
    CHECK(aa.update(view, 1.2, false, true).render_scene);
    ++view.revision;
    CHECK(aa.update(view, 1.3, false, false).render_scene);
    view.cut_end = 45.f;
    CHECK(aa.update(view, 1.4, false, false).render_scene);
    CHECK_FALSE(aa.update(view, 1.5, false, false).render_scene);
    view.cut_preview = false;
    view.cut_ready = true;
    CHECK(aa.update(view, 1.6, false, false).render_scene);
    CHECK(aa.update(view, 2., false, false).sample == 1);
}

TEST_CASE("Progressive AA adjusts FXAA only while accumulating") {
    RenderQualitySettings quality;
    quality.fxaa_subpix = 0.6f;
    for (int count : {2, 3, 4, 8, 32}) {
        CAPTURE(count);
        quality.progressive_aa_samples = count;
        for (bool enabled : {false, true}) {
            quality.enable_fxaa = enabled;
            const auto still = quality.compositeFxaa(true);
            CHECK(still.enabled == (enabled && count < 4));
            if (still.enabled) {
                CHECK(still.subpix == 0.3f);
            }
            const auto direct = quality.compositeFxaa(false);
            CHECK(direct.enabled == enabled);
            CHECK(direct.subpix == 0.6f);
        }
    }
}

TEST_CASE("Progressive AA centers every completed pair and covers both axes for every count") {
    for (int count = 2; count <= RenderQualitySettings::kMaxProgressiveSamples; ++count) {
        CAPTURE(count);
        glm::vec2 total{0.f};
        std::vector<float> x, y;
        for (int i = 1; i <= count; ++i) {
            CAPTURE(i);
            const auto offset = ProgressiveAa::offsetPixels(i, count);
            x.push_back(offset.x);
            y.push_back(offset.y);
            total += offset;
            if (i % 2 == count % 2) {
                // Includes the first (center) sample for odd counts.
                CHECK(glm::length(total) < 1e-6f);
            } else {
                // At most one unpaired offset contributes to the running mean.
                const float limit = i == 1 ? 0.25f : 0.5f;
                CHECK(glm::all(glm::lessThanEqual(glm::abs(total), glm::vec2{limit})));
            }
        }
        std::ranges::sort(x);
        std::ranges::sort(y);
        for (std::size_t i = 0; i < x.size(); ++i) {
            const float center = (static_cast<float>(i) + 0.5f) / static_cast<float>(count) - 0.5f;
            CHECK_THAT(x.at(i), WithinAbs(center, 1e-6));
            CHECK_THAT(y.at(i), WithinAbs(center, 1e-6));
        }
    }
}

TEST_CASE("Progressive AA visits all four quadrants in its first two pairs") {
    for (int count = 4; count <= RenderQualitySettings::kMaxProgressiveSamples; ++count) {
        CAPTURE(count);
        const int first = 1 + count % 2;
        const auto a = ProgressiveAa::offsetPixels(first, count);
        const auto b = ProgressiveAa::offsetPixels(first + 2, count);
        // The two pairs must lie on opposite diagonals.
        CHECK((a.x * a.y > 0.f) != (b.x * b.y > 0.f));
    }
}

TEST_CASE("Progressive AA spans the coarser of the scene and output pixels per axis") {
    const glm::uvec2 output{1001, 701};
    const auto check = [output](glm::uvec2 scene, glm::vec2 footprint) {
        CHECK(ProgressiveAa::offsetNdc(0, 8, scene, output) == glm::vec2{0.f});
        for (int i = 1; i <= 8; ++i) {
            const auto offset = ProgressiveAa::offsetNdc(i, 8, scene, output);
            const auto pixels = 0.5f * footprint * offset;
            CHECK(glm::distance(pixels, ProgressiveAa::offsetPixels(i, 8)) < 1e-6f);
        }
    };
    check({501, 351}, {501.f, 351.f});
    check(output, glm::vec2(output));
    check({2002, 1402}, glm::vec2(output));
    check({1000, 702}, {1000.f, 701.f});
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
