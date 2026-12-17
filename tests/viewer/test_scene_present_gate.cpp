#include <viewer/scene_present_gate.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace nodehammer::viewer;

namespace {
/// A Boolean cut whose bake is resident at the committed angle.
BooleanCutStatus settledCut() {
    BooleanCutStatus s;
    s.enabled = true;
    s.cut_uploaded = true;
    s.built_start_deg = 0.f;
    s.built_end_deg = 90.f;
    s.committed_start_deg = 0.f;
    s.committed_end_deg = 90.f;
    return s;
}
} // namespace

TEST_CASE("scene present gate is a no-op without the Boolean cut") {
    BooleanCutStatus s; // enabled = false, nothing resident
    CHECK(booleanCutSettled(s));
    CHECK_FALSE(booleanCutStalled(s));
    CHECK(scenePresentable(s, /*frame_drew_cut=*/false));
    s.build_in_progress = true;
    s.rebuild_pending = true;
    CHECK(scenePresentable(s, false));
}

TEST_CASE("scene present gate waits for the cut bake to be drawn") {
    auto s = settledCut();
    REQUIRE(booleanCutSettled(s));
    CHECK(scenePresentable(s, /*frame_drew_cut=*/true));
    // Settled, but the frame just rendered still showed the base scene.
    CHECK_FALSE(scenePresentable(s, false));
}

TEST_CASE("scene present gate holds the base scene while the cut is in flight") {
    SECTION("base landed, cut bake building") {
        auto s = settledCut();
        s.cut_uploaded = false;
        s.build_in_progress = true;
        CHECK_FALSE(booleanCutSettled(s));
        CHECK_FALSE(booleanCutStalled(s));
        CHECK_FALSE(scenePresentable(s, false));
    }
    SECTION("cut rebuild queued for the next poll") {
        auto s = settledCut();
        s.cut_uploaded = false;
        s.rebuild_pending = true;
        CHECK_FALSE(scenePresentable(s, false));
    }
    SECTION("cut bake landed and is uploading") {
        auto s = settledCut();
        s.cut_uploaded = false;
        s.cut_upload_pending = true;
        CHECK_FALSE(scenePresentable(s, false));
    }
    SECTION("a resident bake with a queued rebuild is not settled") {
        auto s = settledCut();
        s.rebuild_pending = true;
        CHECK_FALSE(booleanCutSettled(s));
        CHECK_FALSE(scenePresentable(s, true));
    }
    SECTION("a resident bake at a stale angle, rebuild running") {
        auto s = settledCut();
        s.committed_end_deg = 120.f;
        s.build_in_progress = true;
        CHECK_FALSE(booleanCutSettled(s));
        CHECK_FALSE(scenePresentable(s, true));
    }
}

TEST_CASE("scene present gate falls back to the base scene when the cut stalls") {
    SECTION("cut build failed: nothing resident, nothing in flight") {
        auto s = settledCut();
        s.cut_uploaded = false;
        CHECK(booleanCutStalled(s));
        CHECK(scenePresentable(s, false));
    }
    SECTION("cut upload failed: bake present but not uploading") {
        auto s = settledCut();
        s.cut_uploaded = false;
        s.cut_upload_pending = false;
        CHECK(scenePresentable(s, false));
    }
    SECTION("stale resident bake, no rebuild requested") {
        auto s = settledCut();
        s.committed_start_deg = 10.f;
        CHECK(booleanCutStalled(s));
        CHECK(scenePresentable(s, false));
    }
}
