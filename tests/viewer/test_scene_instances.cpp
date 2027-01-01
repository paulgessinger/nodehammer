#include <catch2/catch_test_macros.hpp>
#include <viewer/scene_instances.hpp>

#include <cmath>

using namespace nodehammer::viewer;

namespace {
constexpr std::array<glm::vec4, 6> planes{
    {{1, 0, 0, 1}, {-1, 0, 0, 1}, {0, 1, 0, 1}, {0, -1, 0, 1}, {0, 0, 1, 1}, {0, 0, -1, 1}}};
}

TEST_CASE("Static instance ranges match individual frustum tests in placement order",
          "[viewer][scene_instances]") {
    // Blocks cross the frustum in both directions. Include an incomplete last
    // block and a placement touching a plane exactly.
    std::vector<glm::vec3> mins, maxs;
    for (int i = 0; i < 8195; ++i) {
        const glm::vec3 center{2.f * std::cos(0.009f * static_cast<float>(i)), 0.5f,
                               1.4f * std::sin(0.02f * static_cast<float>(i))};
        mins.push_back(center - 0.2f);
        maxs.push_back(center + 0.2f);
    }
    mins.back() = {1.f, 0.f, 0.f};
    maxs.back() = {2.f, 1.f, 1.f};
    InstanceRanges visible;
    visible.build(mins, maxs);
    for (float offset : {0.f, -5.f, 5.f, 0.f}) {
        auto frustum = planes;
        for (auto &plane : frustum) {
            plane.w += offset;
        }
        REQUIRE(visible.collect(mins, maxs, frustum));
        std::vector<int> expected, actual;
        for (size_t i = 0; i < mins.size(); ++i) {
            if (!aabbOutsideFrustum(mins[i], maxs[i], frustum)) {
                expected.push_back(static_cast<int>(i));
            }
        }
        for (const auto &run : visible.runs) {
            for (int i = 0; i < run.count; ++i) {
                actual.push_back(run.first + i);
            }
        }
        CHECK(actual == expected);
        CHECK(visible.count == expected.size());
        if (offset == 5.f) {
            CHECK(visible.runs.size() == 1);
        }
    }
}

TEST_CASE("Sparse static placements fall back without leaving partial draw ranges",
          "[viewer][scene_instances]") {
    std::vector<glm::vec3> positions(8192, glm::vec3{0.f});
    for (size_t i = 0; i < positions.size(); i += 2) {
        positions[i].x = 2.f;
    }
    InstanceRanges visible;
    visible.build(positions, positions);
    REQUIRE_FALSE(visible.collect(positions, positions, planes));
    CHECK(visible.runs.empty());
    CHECK(visible.count == 0);
    positions.resize(16);
    visible.build(positions, positions);
    CHECK_FALSE(visible.collect(positions, positions, planes));
}
