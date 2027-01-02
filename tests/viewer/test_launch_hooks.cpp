#include <catch2/catch_test_macros.hpp>

#include <desktop/launch.hpp>
#include <detail/file_io.hpp>
#include <viewer/app.hpp>
#include <viewer/archive_project_fs.hpp>
#include <viewer/event_file.hpp>
#include <viewer/native_bag_project_fs.hpp>
#include <viewer/project_change.hpp>
#include <viewer/zip_working_set.hpp>

#include <array>
#include <cstddef>
#include <utility>

namespace {

using nodehammer::desktop::makeLaunchHooks;
using namespace nodehammer::viewer;
using Files = LaunchHooks::Files;
using InitialProject = LaunchHooks::InitialProject;

TEST_CASE("A viewer without launch hooks still opens archive companions", "[viewer][launch]") {
    const LaunchHooks launch;
    CHECK_FALSE(launch.on_ready);
    CHECK_FALSE(launch.queue_files);
    CHECK_FALSE(launch.poll_files);
    CHECK_FALSE(launch.choose_export_path);
    CHECK(launch.bundled_runtime.empty());

    PendingOpens pending;
    pending.afterInstall({"run.nhe"});
    CHECK(pending.next(launch) == Files{"run.nhe"});
    CHECK(pending.next(launch).empty());
}

TEST_CASE("A native app accepts OS documents before the first window callback",
          "[viewer][launch]") {
    auto launch = makeLaunchHooks();
    const auto ready = launch.on_ready;
    const auto poll = launch.poll_files;
    {
        App::Handle app({}, std::move(launch));
        REQUIRE(App::instance() == &*app);
        App::instance()->queueOpenFiles({"detector.nhproj"});
        CHECK(ready() == InitialProject::OpenFiles);
        CHECK(poll() == Files{"detector.nhproj"});
    }
    CHECK(App::instance() == nullptr);
}

TEST_CASE("Desktop launches own independent queues and start from the first nonempty batch",
          "[viewer][launch]") {
    const Files loose{"scene.nhb", "scene.toml"};
    auto launch = makeLaunchHooks(loose);
    auto plain = makeLaunchHooks();
    plain.queue_files({});
    launch.queue_files({"before.nhproj"});
    CHECK(plain.on_ready() == InitialProject::Restore);
    CHECK(launch.on_ready() == InitialProject::Empty);
    CHECK(launch.choose_export_path);
    launch.queue_files({});
    launch.queue_files({"after.nhe"});
    CHECK(launch.poll_files() == loose);
    CHECK(launch.poll_files() == Files{"before.nhproj"});
    CHECK(launch.poll_files() == Files{"after.nhe"});
    CHECK(launch.poll_files().empty());
    CHECK(plain.poll_files().empty());
}

TEST_CASE("An archive delivered before startup defers loose-file recovery once",
          "[viewer][launch]") {
    NativeBagProjectFs sandbox;
    const auto archive = sandbox.storageDir() / "scene.NHPROJ";
    auto launch = makeLaunchHooks();
    launch.queue_files({"run.nhe", archive});
    REQUIRE(launch.on_ready() == InitialProject::OpenFiles);
    PendingOpens pending;
    pending.deferStartup(1);
    auto batch = pending.next(launch);
    REQUIRE(batch.size() == 2);
    launch.queue_files({"next.nhproj"});

    SECTION("a corrupt archive leaves the startup project in place") {
        nodehammer::detail::file_io::writeFile(archive, std::array{std::byte{0}});
        REQUIRE(orderProjectDrop(batch));
        REQUIRE(ArchiveProjectFs(batch.front()).status() == ProjectFsStatus::Error);
        CHECK(pending.needsEmptyProject(1));
    }
    SECTION("multiple archives are rejected") {
        batch.emplace_back("other.nhproj");
        REQUIRE_FALSE(orderProjectDrop(batch));
        CHECK(pending.needsEmptyProject(1));
    }
    SECTION("a successful replacement finishes its batch before a later Open event") {
        auto zip = ZipWorkingSet::create();
        zip.writeEntry("scene.nhb", {std::byte{1}});
        nodehammer::detail::file_io::writeFile(archive, zip.serialize());
        REQUIRE(orderProjectDrop(batch));
        REQUIRE(ArchiveProjectFs(batch.front()).status() == ProjectFsStatus::Ready);
        pending.afterInstall({batch.begin() + 1, batch.end()});
        CHECK_FALSE(pending.needsEmptyProject(2));
        CHECK(pending.next(launch) == Files{"run.nhe"});
    }
    CHECK(pending.next(launch) == Files{"next.nhproj"});
    CHECK_FALSE(pending.needsEmptyProject(1));
    CHECK(pending.next(launch).empty());
}

} // namespace
