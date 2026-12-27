#include <catch2/catch_test_macros.hpp>

#include <diagnostic_codes.hpp>
#include <ir/expanded/adapt.hpp>
#include <ir/synthetic/semantic/importer.hpp>
#include <viewer/native_job.hpp>
#include <viewer/scene_build_job.hpp>

#include <chrono>
#include <future>
#include <memory>
#include <stdexcept>
#include <thread>
#include <utility>

namespace {

using namespace nodehammer;
using namespace std::chrono_literals;
using viewer::NativeJob;
using viewer::SceneBuildJob;

std::shared_ptr<const ir::semantic::Scene> nestedBoxes() {
    return std::make_shared<const ir::semantic::Scene>(
        ir::semantic::fromExpanded(ir::SyntheticSceneBuilder::buildNestedBoxes()));
}

void waitForJob(auto &job) {
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (!job.poll()) {
        REQUIRE(std::chrono::steady_clock::now() < deadline);
        std::this_thread::sleep_for(1ms);
    }
    // Completion remains observable until the viewer consumes the result.
    REQUIRE(job.poll());
}

TEST_CASE("SceneBuildJob preserves native progress and recovers after a failed build",
          "[viewer][scene_build_job]") {
    SceneBuildJob job;
    const auto scene = nestedBoxes();
    const auto valid = std::make_shared<const config::NHConfig>();
    CHECK(job.phase() == SceneBuildJob::Phase::Idle);
    CHECK_FALSE(job.poll());

    job.start(valid, scene, "cut", "boxes",
              tessellation::WedgeCutParams{.startDeg = 0., .endDeg = 90., .margin = 2.});
    waitForJob(job);
    CHECK(job.phase() == SceneBuildJob::Phase::Done);
    CHECK(job.wedgeCutTotal() > 0);
    CHECK(job.wedgeCutProcessed() == job.wedgeCutTotal());
    CHECK(job.tessellationTotal() > 0);
    CHECK(job.tessellationProcessed() == job.tessellationTotal());
    const auto cut = job.take();
    REQUIRE_FALSE(cut.failure);
    REQUIRE(cut.scene);
    CHECK_FALSE(cut.scene->meshAssets.empty());
    CHECK(job.phase() == SceneBuildJob::Phase::Idle);
    CHECK_FALSE(job.poll());

    auto invalid = std::make_shared<config::NHConfig>();
    invalid->rules.emplace_back().material = "missing-material";
    job.start(std::move(invalid), scene, "invalid", "boxes");
    waitForJob(job);
    CHECK(job.wedgeCutTotal() == 0);
    CHECK(job.tessellationTotal() == 0);
    const auto failed = job.take();
    REQUIRE(failed.failure);
    CHECK(failed.failure->code() == codes::kErrUndefinedMaterialRef);
    CHECK_FALSE(failed.scene);

    job.start(valid, scene, "uncut", "boxes");
    waitForJob(job);
    CHECK(job.wedgeCutTotal() == 0);
    CHECK(job.tessellationProcessed() == job.tessellationTotal());
    const auto uncut = job.take();
    REQUIRE_FALSE(uncut.failure);
    REQUIRE(uncut.scene);
    CHECK(uncut.scene->nodes.size() == 2);
    REQUIRE(uncut.scene->meshAssets.size() == 2);
    for (const auto &[id, mesh] : uncut.scene->meshAssets) {
        CHECK(mesh.indices.size() == 36);
    }
    CHECK(job.phase() == SceneBuildJob::Phase::Idle);
}

TEST_CASE("SceneBuildJob completes while another native job is blocked",
          "[viewer][scene_build_job]") {
    NativeJob<int> other;
    std::promise<void> entered;
    auto started = entered.get_future();
    std::promise<void> release;
    other.start([ready = std::move(entered), gate = release.get_future()]() mutable {
        ready.set_value();
        return gate.wait_for(10s) == std::future_status::ready ? 42 : -1;
    });
    REQUIRE(started.wait_for(5s) == std::future_status::ready);
    CHECK_FALSE(other.poll());
    CHECK_THROWS_AS(other.start([] { return 1; }), std::logic_error);
    CHECK_THROWS_AS(other.take(), std::logic_error);

    SceneBuildJob geometry;
    geometry.start(std::make_shared<const config::NHConfig>(), nestedBoxes(), "test", "boxes");
    waitForJob(geometry);
    const auto built = geometry.take();
    REQUIRE(built.scene);
    CHECK_FALSE(built.scene->meshAssets.empty());
    CHECK_FALSE(other.poll());

    release.set_value();
    waitForJob(other);
    CHECK(other.take() == 42);
}

TEST_CASE("SceneBuildJob safely releases inputs on shutdown without polling",
          "[viewer][scene_build_job]") {
    auto scene = nestedBoxes();
    const std::weak_ptr<const ir::semantic::Scene> input = scene;
    {
        SceneBuildJob job;
        job.start(std::make_shared<const config::NHConfig>(), std::move(scene), "test", "boxes");
    }
    CHECK(input.expired());
}

TEST_CASE("NativeJob preserves an unconsumed exception and accepts work after take",
          "[viewer][native_job]") {
    NativeJob<int> job;
    CHECK_FALSE(job.poll());
    CHECK_THROWS_AS(job.take(), std::logic_error);
    job.start([]() -> int { throw std::runtime_error("worker failure"); });
    waitForJob(job);
    CHECK_THROWS_AS(job.start([] { return 2; }), std::logic_error);
    CHECK_THROWS_AS(job.take(), std::runtime_error);
    CHECK_FALSE(job.poll());

    job.start([] { return 3; });
    waitForJob(job);
    CHECK(job.take() == 3);
    CHECK_FALSE(job.poll());
    CHECK_THROWS_AS(job.take(), std::logic_error);
}

} // namespace
