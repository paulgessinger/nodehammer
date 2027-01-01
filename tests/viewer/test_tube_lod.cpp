#include <catch2/catch_test_macros.hpp>
#include <viewer/tube_lod.hpp>

#include <array>

using namespace nodehammer::viewer;

TEST_CASE("Tube bounds enclose the original and the four-sided motion proxy", "[tube_lod]") {
    MeshBounds bounds{{-1.8f, -1.9f, -100.f}, {2.f, 1.9f, 100.f}};
    includeTubeProxy(bounds, 2.f);
    CHECK(bounds.min == glm::vec3(-2.f, -2.f, -100.f));
    CHECK(bounds.max == glm::vec3(2.f, 2.f, 100.f));
}

TEST_CASE("Tube LOD projects diameter once at the landscape framebuffer size", "[tube_lod]") {
    glm::mat4 projection{1.f};
    projection[1][1] = 1.f / std::tan(glm::radians(27.5f));
    projection[0][0] = projection[1][1] * 876.f / 2622.f;
    const auto focal = focalLengthPixels(projection, 2622, 876);
    CHECK(focal > 841.f);
    CHECK(focal < 842.f);
    TubeLod lod;
    lod.diameter = 4.17f;
    lod.center.z = -2700.f;
    CHECK(lod.update(true, glm::mat4{1.f}, focal, true, 0.1f));
    lod.center.z = -240.f;
    CHECK_FALSE(lod.update(true, glm::mat4{1.f}, focal, true, 0.1f));
}

TEST_CASE("Tube LOD switches together, with hysteresis and full detail when still", "[tube_lod]") {
    TubeLod lod;
    const std::array transforms{glm::mat4{1.f}};
    // A long tube across the view. Diameter is two units, nearest depth 100.
    const std::array mins{glm::vec3{-500.f, -1.f, -102.f}};
    const std::array maxs{glm::vec3{500.f, 1.f, -100.f}};
    lod.build(1.f, transforms, mins, maxs);
    const glm::mat4 view{1.f};
    CHECK_FALSE(lod.update(true, view, 140.f, true, 0.1f));
    CHECK(lod.update(true, view, 130.f, true, 0.1f));
    CHECK(lod.update(true, view, 140.f, true, 0.1f));
    CHECK_FALSE(lod.update(true, view, 151.f, true, 0.1f));
    CHECK(lod.update(true, view, 100.f, true, 0.1f));
    CHECK_FALSE(lod.update(false, view, 100.f, true, 0.1f));
    CHECK_FALSE(lod.update(true, view, 140.f, true, 0.1f));
    CHECK_FALSE(lod.update(true, view, 1.f, true, 100.f));
    CHECK(lod.update(true, view, 1.f, false, 100.f));
}

TEST_CASE("Tube LOD respects the closest placement and radial scaling", "[tube_lod]") {
    glm::mat4 stretched{1.f};
    stretched[1].y = 3.f;
    stretched[2].z = 100.f;
    const std::array transforms{glm::mat4{1.f}, stretched};
    const std::array mins{glm::vec3{-1, -1, -1001}, glm::vec3{-1, -3, -300}};
    const std::array maxs{glm::vec3{1, 1, -999}, glm::vec3{1, 3, -100}};
    TubeLod lod;
    lod.build(1.f, transforms, mins, maxs);
    CHECK(lod.diameter == 6.f);
    CHECK_FALSE(lod.update(true, glm::mat4{1.f}, 55.f, true, .1f));
    CHECK(lod.update(true, glm::mat4{1.f}, 40.f, true, .1f));
    glm::mat4 view{1.f};
    view[3].z = 120.f;
    CHECK_FALSE(lod.update(true, view, 1.f, true, .1f));
}

TEST_CASE("Tube LOD splits only where nearby and distant placements meet", "[tube_lod]") {
    constexpr int n = TubeLodRanges::minSize;
    constexpr int total = 3 * n + 37;
    std::vector<glm::mat4> transforms(total, glm::mat4{1.f});
    std::vector<glm::vec3> bounds(total, glm::vec3{0, 0, -100});
    // A single close placement keeps its entire range detailed. The last
    // range ends partway through a block.
    bounds.at(n - 1).z = -50;
    bounds.back().z = -50;
    TubeLodRanges lod;
    lod.build(1.f, transforms, bounds, bounds);
    lod.update(true, glm::mat4{1.f}, 100, true, .1f);

    struct Run {
        int first;
        int count;
        bool coarse;
        bool operator==(const Run &) const = default;
    };
    std::vector<Run> runs;
    const auto draw = [&](int first, int count, bool coarse) {
        runs.push_back({first, count, coarse});
    };
    lod.visit(7, total - 7, draw);
    CHECK(runs == std::vector<Run>{{7, n - 7, false}, {n, 2 * n, true}, {3 * n, 37, false}});

    runs.clear();
    lod.visit(n, 13, draw);
    lod.visit(2 * n, n, draw);
    lod.visit(total, 0, draw);
    CHECK(runs == std::vector<Run>{{n, 13, true}, {2 * n, n, true}});

    runs.clear();
    lod.update(false, glm::mat4{1.f}, 100, true, .1f);
    lod.visit(0, total, draw);
    CHECK(runs == std::vector<Run>{{0, total, false}});
}

TEST_CASE("Tube LOD limits extra draws for very large groups", "[tube_lod]") {
    constexpr int total = TubeLodRanges::maxRanges * TubeLodRanges::minSize + 1;
    std::vector<glm::mat4> transforms(total, glm::mat4{1.f});
    std::vector<glm::vec3> bounds(total, glm::vec3{0, 0, -100});
    TubeLodRanges lod;
    lod.build(1.f, transforms, bounds, bounds);
    REQUIRE(lod.ranges.size() <= TubeLodRanges::maxRanges);
    bool coarse = false;
    for (auto &range : lod.ranges) {
        range.coarse = coarse;
        coarse = !coarse;
    }
    int next = 0;
    int draws = 0;
    lod.visit(0, total, [&](int first, int count, bool) {
        CHECK(first == next);
        next += count;
        ++draws;
    });
    CHECK(next == total);
    CHECK(draws <= TubeLodRanges::maxRanges);
}
