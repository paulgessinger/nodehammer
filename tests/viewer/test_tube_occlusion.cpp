#include <catch2/catch_test_macros.hpp>
#include <viewer/tube_lod.hpp>
#include <viewer/tube_occlusion.hpp>

#include <array>

using namespace nodehammer::viewer;

TEST_CASE("Tube occlusion bounds include every placement and the partial last block",
          "[tube_occlusion]") {
    std::array<glm::vec3, 17> mins;
    std::array<glm::vec3, 17> maxs;
    mins.fill(glm::vec3{1.f});
    maxs.fill(glm::vec3{2.f});
    mins.at(5).x = -12.f;
    maxs.at(15).z = 40.f;
    mins.back().y = -30.f;
    std::vector<TubeBlock> blocks;
    CHECK(TubeOcclusionPlan::appendBounds(blocks, mins, maxs) == 0);
    REQUIRE(blocks.size() == 2);
    CHECK(glm::vec3(blocks.front().min) == glm::vec3(-12.f, 1.f, 1.f));
    CHECK(glm::vec3(blocks.front().max) == glm::vec3(2.f, 2.f, 40.f));
    CHECK(glm::vec3(blocks.back().min) == glm::vec3(1.f, -30.f, 1.f));
    CHECK(glm::vec3(blocks.back().max) == glm::vec3(2.f));
    CHECK(TubeOcclusionPlan::appendBounds(blocks, mins, maxs) == 2);
}

TEST_CASE("Tube occlusion jobs preserve gaps and split blocks across LOD runs",
          "[tube_occlusion]") {
    TubeOcclusionPlan plan;
    plan.add(15, 4090, 100, 7, 96);
    plan.add(4105, 1, 100, 7, 48);
    plan.add(4108, 2, 100, 7, 96);
    REQUIRE(plan.jobs.size() == 5);
    CHECK(plan.instances == 4093);
    const std::array<uint32_t, 5> starts{15, 2048, 4096, 4105, 4108};
    const std::array<uint32_t, 5> ends{2048, 4096, 4105, 4106, 4110};
    uint32_t destination = 0;
    for (size_t i = 0; i < plan.jobs.size(); ++i) {
        const auto &job = plan.jobs.at(i);
        CHECK(job.first == starts.at(i));
        CHECK(job.end == ends.at(i));
        CHECK(job.destination == destination);
        CHECK(job.source == 100);
        CHECK(job.bounds == 7);
        CHECK(job.index_count == (i == 3 ? 48u : 96u));
        destination += job.end - job.first;
    }
}

TEST_CASE("Tube occlusion falls back for small workloads or any capacity overflow",
          "[tube_occlusion]") {
    TubeOcclusionPlan plan;
    plan.add(0, plan.minInstances - 1, 0, 0, 96);
    CHECK_FALSE(plan.eligible());
    plan.add(plan.minInstances - 1, 1, 0, 0, 96);
    REQUIRE(plan.eligible());
    SECTION("too many instances") {
        plan.add(plan.minInstances, plan.maxInstances - plan.minInstances, 0, 0, 96);
        REQUIRE(plan.eligible());
        plan.add(plan.maxInstances, 1, 0, 0, 96);
    }
    SECTION("too many disjoint jobs") {
        uint32_t start = plan.minInstances;
        for (auto i = plan.jobs.size(); i < plan.maxJobs; ++i) {
            plan.add(start, 1, 0, 0, 96);
            start += 2;
        }
        REQUIRE(plan.eligible());
        plan.add(start, 1, 0, 0, 96);
    }
    CHECK_FALSE(plan.eligible());
    plan.reset();
    CHECK(plan.jobs.empty());
    CHECK(plan.instances == 0);
    plan.add(0, plan.minInstances, 0, 0, 96);
    CHECK(plan.eligible());
}

TEST_CASE("Tube occlusion bounds scratch use by visible count, not source index",
          "[tube_occlusion]") {
    TubeOcclusionPlan plan;
    const auto first = plan.maxInstances + 15;
    plan.add(first, plan.minInstances, 0, 0, 72);
    REQUIRE(plan.eligible());
    REQUIRE_FALSE(plan.jobs.empty());
    CHECK(plan.jobs.front().first == first);
    CHECK(plan.jobs.front().destination == 0);
    CHECK(plan.jobs.back().end == first + plan.minInstances);
    CHECK(plan.jobs.back().destination + plan.jobs.back().end - plan.jobs.back().first ==
          plan.minInstances);
}

TEST_CASE("Tube occlusion without motion LOD submits the original mesh", "[tube_occlusion]") {
    const TubeLodRanges ranges;
    int calls = 0;
    ranges.visit(21, 70, [&](int first, int count, bool coarse) {
        ++calls;
        CHECK(first == 21);
        CHECK(count == 70);
        CHECK_FALSE(coarse);
    });
    CHECK(calls == 1);
}
