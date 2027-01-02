#include <catch2/catch_test_macros.hpp>

#include <viewer/app.hpp>
#include <viewer/archive_project_fs.hpp>
#include <viewer/native_bag_project_fs.hpp>
#include <viewer/zip_working_set.hpp>

#include <array>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <utility>

namespace {
using namespace nodehammer::viewer;
namespace fs = std::filesystem;

constexpr std::array payload{std::byte{42}};

TEST_CASE("Promoting loose files retains recovery until the archive is saved",
          "[viewer][project_storage]") {
    NativeBagProjectFs sandbox;
    REQUIRE(sandbox.status() == ProjectFsStatus::Ready);
    const auto slot = sandbox.storageDir() / "slot";
    auto bag = NativeBagProjectFs::openSession(slot, false);
    REQUIRE(bag);
    bag->addBytes("detector.nhb", payload);
    const auto storage = bag->storageDir();
    const auto promote = [&](App &app) {
        app.setProject(std::move(bag));
        app.createArchiveFromScene();
        auto *archive = dynamic_cast<ArchiveProjectFs *>(app.project());
        REQUIRE(archive);
        REQUIRE_FALSE(archive->isBound());
        REQUIRE_FALSE(NativeBagProjectFs::openSession(slot, true));

        // The loose files and their parent directory are retired together.
        for (const auto &dir : {storage, storage.parent_path()}) {
            const auto target = dir / "unsafe.nhproj";
            app.saveActiveArchiveTo(target);
            REQUIRE_FALSE(fs::exists(target));
            REQUIRE_FALSE(archive->isBound());
        }
        app.saveActiveArchiveTo({});
        const auto blocked = sandbox.storageDir() / "blocked.nhproj";
        REQUIRE(fs::create_directory(blocked));
        app.saveActiveArchiveTo(blocked);
        REQUIRE_FALSE(archive->isBound());
        REQUIRE(archive->dirty());
        REQUIRE_FALSE(NativeBagProjectFs::openSession(slot, true));
    };

    SECTION("Saving elsewhere releases the slot while the app remains open") {
        App::Handle app({});
        promote(*app);
        const auto path = sandbox.storageDir() / "saved.nhproj";
        app->saveActiveArchiveTo(path);
        const auto &archive = dynamic_cast<const ArchiveProjectFs &>(*app->project());
        REQUIRE(archive.isBound());
        CHECK_FALSE(archive.dirty());
        CHECK(ArchiveProjectFs(path).resolve("detector.nhb").status == ResolveStatus::Ready);
        REQUIRE(NativeBagProjectFs::openSession(slot, false));
    }
    SECTION("Leaving without saving keeps the loose project recoverable") {
        {
            App::Handle app({});
            promote(*app);
        }
        const auto restored = NativeBagProjectFs::openSession(slot, true);
        REQUIRE(restored);
        CHECK(restored->resolve("detector.nhb").status == ResolveStatus::Ready);
    }
}

TEST_CASE("Saving during a pending replacement opens the correct archive snapshot",
          "[viewer][project_storage]") {
    NativeBagProjectFs sandbox;
    REQUIRE(sandbox.status() == ProjectFsStatus::Ready);
    const auto path = sandbox.storageDir() / "scene.nhproj";
    auto archive = std::make_unique<ArchiveProjectFs>(ZipWorkingSet::create());
    archive->addBytes("original.nhb", payload);
    REQUIRE(archive->saveTo(path));
    archive->addBytes("edit.toml", payload);

    App::Handle app({});
    app->setProject(std::move(archive));
    // The replacement has already read the file by the time the user saves.
    auto incoming = std::make_unique<ArchiveProjectFs>(path);
    const auto fresh = incoming->generation();
    REQUIRE(incoming->resolve("edit.toml").status == ResolveStatus::Missing);
    app->setProject(std::move(incoming));
    REQUIRE(app->project()->resolve("edit.toml").status == ResolveStatus::Ready);

    SECTION("Reopening the same file installs the newly saved bytes") {
        app->saveActiveArchiveTo(path);
        CHECK(app->project()->generation() == fresh);
        CHECK(app->project()->resolve("edit.toml").status == ResolveStatus::Ready);
    }
    SECTION("A cancelled or failed save retires the pending replacement") {
        SECTION("Cancel") { app->saveActiveArchiveTo({}); }
        SECTION("Failed write") {
            const auto blocked = sandbox.storageDir() / "blocked.nhproj";
            REQUIRE(fs::create_directory(blocked));
            app->saveActiveArchiveTo(blocked);
        }
        REQUIRE(app->project()->resolve("edit.toml").status == ResolveStatus::Ready);
        REQUIRE(ArchiveProjectFs(path).resolve("edit.toml").status == ResolveStatus::Missing);
        auto other = std::make_unique<ArchiveProjectFs>(ZipWorkingSet::create());
        other->addBytes("other.nhb", payload);
        app->setProject(std::move(other));
        app->saveActiveArchiveTo(path);
        CHECK(app->project()->resolve("other.nhb").status == ResolveStatus::Ready);
    }
    CHECK(ArchiveProjectFs(path).resolve("edit.toml").status == ResolveStatus::Ready);
}

} // namespace
