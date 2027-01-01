#include <catch2/catch_test_macros.hpp>

#include <detail/file_io.hpp>
#include <viewer/archive_export.hpp>
#include <viewer/event_file.hpp>
#include <viewer/log_sink.hpp>
#include <viewer/native_bag_project_fs.hpp>
#include <viewer/project_change.hpp>

#include <cstddef>
#include <cstring>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using nodehammer::viewer::NativeBagProjectFs;
using nodehammer::viewer::ProjectChange;
using nodehammer::viewer::SavePrompt;
using Kind = nodehammer::viewer::ProjectDropDecision::Kind;
using nodehammer::viewer::ResolveStatus;

namespace {

std::vector<std::byte> bytes(std::string_view s) {
    std::vector<std::byte> out(s.size());
    std::memcpy(out.data(), s.data(), s.size());
    return out;
}

std::string asString(std::span<const std::byte> data) {
    return {reinterpret_cast<const char *>(data.data()), data.size()};
}

} // namespace

TEST_CASE("NativeBagProjectFs writes drops through to disk", "[viewer][native_bag_project_fs]") {
    NativeBagProjectFs bag;
    REQUIRE(std::filesystem::is_directory(bag.storageDir()));

    auto contents = bytes("scene-bytes");
    bag.addBytes("scene.toml", std::span<const std::byte>{contents});

    const auto on_disk = bag.storageDir() / "scene.toml";
    REQUIRE(std::filesystem::is_regular_file(on_disk));
    auto disk_bytes = nodehammer::detail::file_io::readFile(on_disk);
    REQUIRE(asString(std::span<const std::byte>{disk_bytes}) == "scene-bytes");
}

TEST_CASE("NativeBagProjectFs resolves drops via inner FS read",
          "[viewer][native_bag_project_fs]") {
    NativeBagProjectFs bag;
    auto contents = bytes("hello");
    bag.addBytes("scene.toml", std::span<const std::byte>{contents});

    auto r = bag.resolve("scene.toml");
    REQUIRE(r.status == ResolveStatus::Ready);
    REQUIRE(asString(r.file.bytes.span()) == "hello");
}

TEST_CASE("NativeBagProjectFs list reflects current on-disk state",
          "[viewer][native_bag_project_fs]") {
    NativeBagProjectFs bag;
    auto a = bytes("a");
    auto b = bytes("b");
    bag.addBytes("a.toml", std::span<const std::byte>{a});
    bag.addBytes("b.toml", std::span<const std::byte>{b});

    auto top = bag.list("");
    REQUIRE(top.size() == 2);
    bool saw_a = false, saw_b = false;
    for (const auto &n : top) {
        if (n.name == "a.toml")
            saw_a = true;
        if (n.name == "b.toml")
            saw_b = true;
    }
    REQUIRE(saw_a);
    REQUIRE(saw_b);
}

TEST_CASE("NativeBagProjectFs replaces duplicate filenames without duplicate entries",
          "[viewer][native_bag_project_fs]") {
    NativeBagProjectFs bag;
    auto first = bytes("first");
    auto second = bytes("second");

    bag.addBytes("scene.toml", std::span<const std::byte>{first});
    const auto gen0 = bag.generation();

    REQUIRE(bag.planAddBytes("other.toml", std::span<const std::byte>{second}).kind ==
            Kind::Accept);
    REQUIRE(bag.planAddBytes("SCENE.toml", std::span<const std::byte>{second}).kind ==
            Kind::Confirm);
    bag.addBytes("SCENE.toml", std::span<const std::byte>{second});

    REQUIRE(bag.generation() > gen0);
    REQUIRE(bag.progress().size() == 1);
    REQUIRE(bag.progress().front().url == "SCENE.toml");
    REQUIRE_FALSE(bag.warnings().empty());

    auto resolved = bag.resolve("SCENE.toml");
    REQUIRE(resolved.status == ResolveStatus::Ready);
    REQUIRE(asString(resolved.file.bytes.span()) == "second");
}

TEST_CASE("NativeBagProjectFs subdir-key resolve falls back to flat basename drop",
          "[viewer][native_bag_project_fs]") {
    NativeBagProjectFs bag;
    auto contents = bytes("included");
    bag.addBytes("common.toml", std::span<const std::byte>{contents});

    auto r = bag.resolve("subdir/common.toml");
    REQUIRE(r.status == ResolveStatus::Ready);
    REQUIRE(asString(r.file.bytes.span()) == "included");
    REQUIRE(r.file.key == "subdir/common.toml");
}

TEST_CASE("NativeBagProjectFs generation bumps on every drop", "[viewer][native_bag_project_fs]") {
    NativeBagProjectFs bag;
    const auto g0 = bag.generation();

    auto a = bytes("a");
    bag.addBytes("a.toml", std::span<const std::byte>{a});
    const auto g1 = bag.generation();
    REQUIRE(g1 > g0);

    auto b = bytes("b");
    bag.addBytes("b.toml", std::span<const std::byte>{b});
    REQUIRE(bag.generation() > g1);
}

TEST_CASE("NativeBagProjectFs cleans its storage dir on destruction",
          "[viewer][native_bag_project_fs]") {
    std::filesystem::path captured;
    {
        NativeBagProjectFs bag;
        captured = bag.storageDir();
        auto data = bytes("x");
        bag.addBytes("x.toml", std::span<const std::byte>{data});
        REQUIRE(std::filesystem::is_directory(captured));
    }
    REQUIRE_FALSE(std::filesystem::exists(captured));
}

TEST_CASE("NativeBagProjectFs instances do not share storage", "[viewer][native_bag_project_fs]") {
    NativeBagProjectFs a;
    NativeBagProjectFs b;
    REQUIRE(a.storageDir() != b.storageDir());

    auto data = bytes("only-in-a");
    a.addBytes("scene.toml", std::span<const std::byte>{data});

    REQUIRE(a.resolve("scene.toml").status == ResolveStatus::Ready);
    REQUIRE(b.resolve("scene.toml").status == ResolveStatus::Missing);
}

TEST_CASE("NativeBagProjectFs rejects path-shaped filenames", "[viewer][native_bag_project_fs]") {
    NativeBagProjectFs bag;
    auto data = bytes("payload");
    bag.addBytes("with/slash.toml", std::span<const std::byte>{data});
    bag.addBytes("with\\backslash.toml", std::span<const std::byte>{data});
    bag.addBytes("..", std::span<const std::byte>{data});

    REQUIRE(bag.progress().empty());
    REQUIRE(bag.list("").empty());
}

TEST_CASE("Desktop launch falls back to loose files only for a rejected first archive batch",
          "[viewer][native_bag_project_fs]") {
    using namespace nodehammer::viewer;
    NativeBagProjectFs sandbox;
    DesktopProjectLaunch launch;
    std::vector<std::filesystem::path> files{"run.nhe", sandbox.storageDir() / "bad.NHPROJ"};
    SECTION("a corrupt archive leaves the startup project in place") {
        nodehammer::detail::file_io::writeFile(files.back(), bytes("broken"));
        REQUIRE(launch.deferForArchive(files, 1));
        REQUIRE(orderProjectDrop(files));
        REQUIRE(ArchiveProjectFs(files.front()).status() == ProjectFsStatus::Error);
        CHECK(launch.needsEmptyProject(1));
    }
    SECTION("ambiguous archive batches are refused before opening either archive") {
        files.emplace_back("other.nhproj");
        REQUIRE(launch.deferForArchive(files, 1));
        REQUIRE_FALSE(orderProjectDrop(files));
        CHECK(launch.needsEmptyProject(1));
    }
    SECTION("a successful replacement and subsequent failed opens keep the new project") {
        REQUIRE(launch.deferForArchive(files, 1));
        CHECK_FALSE(launch.needsEmptyProject(2));
        CHECK_FALSE(launch.needsEmptyProject(2));
    }
    SECTION("a loose-file launch already has its own session") {
        files.pop_back();
        CHECK_FALSE(launch.deferForArchive(files, 1));
    }
    CHECK_FALSE(launch.needsEmptyProject(1));
}

TEST_CASE("NativeBagProjectFs restores the exclusive loose project until explicitly discarded",
          "[viewer][native_bag_project_fs]") {
    NativeBagProjectFs sandbox;
    const auto slot = sandbox.storageDir() / "slot";
    std::string warning = "stale";
    REQUIRE_FALSE(NativeBagProjectFs::openSession(slot, true, &warning));
    REQUIRE(warning.empty());
    {
        auto bag = NativeBagProjectFs::openSession(slot, false);
        REQUIRE(bag);
        REQUIRE(bag->persistent());
        REQUIRE(projectSavePrompt(*bag, ProjectChange::Close, false) == SavePrompt::None);
        bag->addBytes("scene.toml", bytes("first"));
        bag->addBytes("scene.toml", bytes("replacement"));
        bag->addBytes("detector.nhb", bytes("blob"));
        bag->rememberRoots({"scene.toml", "detector.nhb"});
        REQUIRE(projectSavePrompt(*bag, ProjectChange::Close, false) == SavePrompt::SaveAs);
        REQUIRE(projectSavePrompt(*bag, ProjectChange::Replace, false) == SavePrompt::SaveAs);
        REQUIRE(projectSavePrompt(*bag, ProjectChange::Quit, false) == SavePrompt::None);
        REQUIRE_FALSE(NativeBagProjectFs::openSession(slot, true, &warning));
        REQUIRE(warning.contains(slot.string()));
        REQUIRE_FALSE(NativeBagProjectFs::openSession(slot, false));
    }
    // A second instance that missed restoration cannot claim a populated slot
    // even after the first viewer has exited and released its lock.
    REQUIRE_FALSE(NativeBagProjectFs::openSession(slot, false, &warning));
    REQUIRE(warning.contains(slot.string()));
    auto restored = NativeBagProjectFs::openSession(slot, true, &warning);
    REQUIRE(restored);
    REQUIRE(warning.empty());
    REQUIRE(restored->list().size() == 2);
    REQUIRE(restored->progress().size() == 2);
    REQUIRE(restored->roots().config_key == "scene.toml");
    REQUIRE(restored->roots().geometry_key == "detector.nhb");
    REQUIRE(asString(restored->resolve("scene.toml").file.bytes.span()) == "replacement");
    REQUIRE(restored->planAddBytes("SCENE.toml", {}).kind == Kind::Confirm);

    auto sibling = slot / "unrelated";
    nodehammer::detail::file_io::writeFile(sibling, bytes("keep"));
    REQUIRE(restored->discardSession());
    restored.reset();
    REQUIRE_FALSE(NativeBagProjectFs::openSession(slot, true));
    REQUIRE(asString(nodehammer::detail::file_io::readFile(sibling)) == "keep");
    auto fresh = NativeBagProjectFs::openSession(slot, false);
    REQUIRE(fresh);
    REQUIRE(fresh->list().empty());
    REQUIRE(fresh->roots().config_key.empty());
    fresh.reset();
    REQUIRE_FALSE(NativeBagProjectFs::openSession(slot, true, &warning));
    REQUIRE(warning.empty());
}

TEST_CASE("NativeBagProjectFs retries saving roots and warns once per failed selection",
          "[viewer][native_bag_project_fs]") {
    namespace fs = std::filesystem;
    NativeBagProjectFs sandbox;
    nodehammer::viewer::CapturingLogSink log;
    auto bag = NativeBagProjectFs::openSession(sandbox.storageDir() / "slot", false);
    REQUIRE(bag);
    bag->setLogSink(&log);
    bag->addBytes("scene.toml", bytes("scene"));
    const auto target = bag->storageDir().parent_path() / "roots.toml";
    REQUIRE(fs::create_directory(target)); // Prevent a file from replacing the target.
    const nodehammer::viewer::ProjectManifest first{"scene.toml", "one.nhb"};
    const nodehammer::viewer::ProjectManifest second{"scene.toml", "two.nhb"};
    bag->rememberRoots(first);
    bag->rememberRoots(first);
    CHECK(log.warnings().size() == 1);
    CHECK(bag->roots().geometry_key.empty());
    bag->rememberRoots(second);
    bag->rememberRoots(second);
    CHECK(log.warnings().size() == 2);
    REQUIRE(fs::remove(target));
    bag->rememberRoots(second);
    CHECK(log.warnings().size() == 2);
    CHECK(bag->roots().geometry_key == second.geometry_key);
    REQUIRE(fs::is_regular_file(target));

    REQUIRE(fs::remove(target));
    REQUIRE(fs::create_directory(target));
    bag->rememberRoots(first);
    bag->rememberRoots(second); // Returning to the saved roots ends the failed selection.
    bag->rememberRoots(first);
    CHECK(log.warnings().size() == 4);
}

TEST_CASE("NativeBagProjectFs protects temporary and incomplete projects on quit",
          "[viewer][native_bag_project_fs]") {
    NativeBagProjectFs bag;
    REQUIRE_FALSE(bag.persistent());
    REQUIRE(projectSavePrompt(bag, ProjectChange::Quit, false) == SavePrompt::None);
    bag.addBytes("nodehammer.toml", bytes("custom = 1"));
    REQUIRE(projectSavePrompt(bag, ProjectChange::Quit, false) == SavePrompt::SaveAs);
    auto partial = buildLooseArchive(bag, {}, {});
    REQUIRE(asString(partial.read("nodehammer.toml")->span()) == "custom = 1");
    bag.addBytes("scene.nhb", bytes("geometry"));
    auto complete = buildLooseArchive(bag, "nodehammer.toml", "scene.nhb");
    REQUIRE(asString(complete.read("nodehammer.toml")->span()) == "custom = 1");
    REQUIRE(complete.contains("scene.nhb"));
    // A failed read must prevent a save-and-close from silently dropping a file.
    REQUIRE(std::filesystem::remove(bag.storageDir() / "scene.nhb"));
    REQUIRE_THROWS(buildLooseArchive(bag, "nodehammer.toml", "scene.nhb"));
}

TEST_CASE("NativeBagProjectFs leaves unknown recovery paths alone",
          "[viewer][native_bag_project_fs]") {
    NativeBagProjectFs sandbox;
    const auto slot = sandbox.storageDir() / "recovery";
    const auto foreign = slot / "current" / "files" / "unexpected-dir" / "keep";
    std::filesystem::create_directories(foreign.parent_path());
    nodehammer::detail::file_io::writeFile(foreign, bytes("untouched"));
    std::string warning;
    REQUIRE_FALSE(NativeBagProjectFs::openSession(slot, true, &warning));
    REQUIRE(warning.contains(slot.string()));
    REQUIRE_FALSE(NativeBagProjectFs::openSession(slot, false));
    REQUIRE(asString(nodehammer::detail::file_io::readFile(foreign)) == "untouched");
}

TEST_CASE("NativeBagProjectFs reports unreadable recovery storage without replacing it",
          "[viewer][native_bag_project_fs]") {
    NativeBagProjectFs sandbox;
    const auto slot = sandbox.storageDir() / "recovery";
    std::filesystem::create_directories(slot / "current");
    const auto files = slot / "current" / "files";
    nodehammer::detail::file_io::writeFile(files, bytes("unexpected file"));
    std::string warning;
    REQUIRE_FALSE(NativeBagProjectFs::openSession(slot, true, &warning));
    REQUIRE(warning.contains(slot.string()));
    REQUIRE(asString(nodehammer::detail::file_io::readFile(files)) == "unexpected file");
}

TEST_CASE("NativeBagProjectFs clears abandoned saves only with the recovery lock",
          "[viewer][native_bag_project_fs]") {
    namespace fs = std::filesystem;
    NativeBagProjectFs sandbox;
    const auto slot = sandbox.storageDir() / "slot";
    const auto current = slot / "current";
    auto bag = NativeBagProjectFs::openSession(slot, false);
    REQUIRE(bag);
    bag->addBytes("scene.toml", bytes("committed"));
    const auto abandoned = current / ".nodehammer-save-1234-56";
    fs::create_directory(abandoned);
    nodehammer::detail::file_io::writeFile(abandoned / "payload", bytes("partial"));
    REQUIRE_FALSE(NativeBagProjectFs::openSession(slot, true));
    REQUIRE(fs::exists(abandoned / "payload"));
    bag.reset();

    auto restored = NativeBagProjectFs::openSession(slot, true);
    REQUIRE(restored);
    REQUIRE_FALSE(fs::exists(abandoned));
    REQUIRE(asString(restored->resolve("scene.toml").file.bytes.span()) == "committed");
    fs::create_directory(abandoned);
    nodehammer::detail::file_io::writeFile(abandoned / "payload", bytes("partial"));
    fs::create_directory(current / ".nodehammer-save-2-0");
    REQUIRE(restored->discardSession());
    restored.reset();
    for (const auto &entry : fs::directory_iterator(slot)) {
        REQUIRE(entry.path().filename() == "lock");
    }
}

TEST_CASE("NativeBagProjectFs cleanup ignores unrelated directories and links",
          "[viewer][native_bag_project_fs]") {
    namespace fs = std::filesystem;
    NativeBagProjectFs sandbox;
    const auto slot = sandbox.storageDir() / "slot";
    const auto current = slot / "current";
    const auto unrelated = current / ".nodehammer-save-123-456-other";
    const auto mixed = current / ".nodehammer-save-8-0";
    const auto outside = sandbox.storageDir() / "unrelated";
    for (const auto &dir : {unrelated, mixed, outside}) {
        fs::create_directories(dir);
        nodehammer::detail::file_io::writeFile(dir / "payload", bytes("keep"));
    }
    nodehammer::detail::file_io::writeFile(mixed / "extra", bytes("keep"));
#if !defined(_WIN32)
    const auto linked_dir = current / ".nodehammer-save-1-2";
    const auto linked_file = current / ".nodehammer-save-3-4" / "payload";
    fs::create_directory_symlink(outside, linked_dir);
    fs::create_directory(linked_file.parent_path());
    fs::create_symlink(outside / "payload", linked_file);
#endif
    auto bag = NativeBagProjectFs::openSession(slot, false);
    REQUIRE(bag);
    for (const auto &dir : {unrelated, mixed, outside}) {
        REQUIRE(asString(nodehammer::detail::file_io::readFile(dir / "payload")) == "keep");
    }
    REQUIRE(fs::exists(mixed / "extra"));
#if !defined(_WIN32)
    REQUIRE(fs::is_symlink(linked_dir));
    REQUIRE(fs::is_symlink(linked_file));
#endif
}
