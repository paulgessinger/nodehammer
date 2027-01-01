// Assembling the directory the server serves.
//
// The assertion that matters most is the smallest: an `nh_manifest.json` next to
// the shell is the *entire* difference between the viewer coming up as a locked
// publication and coming up as the empty application. Nothing else in a staged
// root selects a posture, which means a stale sidecar left behind by a previous
// stage silently changes what the next one is.

#include "viewer/archive_project_fs.hpp"
#include "viewer/publication.hpp"
#include "web/publication.hpp"
#include "web/runtime_locator.hpp"
#include "web/stage.hpp"

#include <nlohmann/json.hpp>
#include <nodehammer/diagnostics.hpp>
#include <nodehammer/event_builder.hpp>
#include <nodehammer/event_recording.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <limits>
#include <sstream>
#include <string>

namespace fs = std::filesystem;
namespace web = nodehammer::web;

namespace {

class TempDir {
  public:
    TempDir() : path_(fs::temp_directory_path() / uniqueName()) { fs::create_directories(path_); }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path_, ec);
    }
    TempDir(const TempDir &) = delete;
    TempDir &operator=(const TempDir &) = delete;

    const fs::path &path() const { return path_; }

    fs::path write(std::string_view name, std::string_view content) const {
        const fs::path target = path_ / name;
        fs::create_directories(target.parent_path());
        std::ofstream out(target, std::ios::binary);
        out << content;
        return target;
    }

  private:
    static std::string uniqueName() {
        static int n = 0;
        const auto tick = std::chrono::steady_clock::now().time_since_epoch().count();
        return std::format("nh_stage_test_{}_{}", tick, n++);
    }
    fs::path path_;
};

/// A runtime directory shaped like an install tree's, minus the megabytes.
void makeRuntime(const TempDir &dir) {
    dir.write("index.html", "<!doctype html>");
    dir.write("compute_worker.js", "// worker");
    dir.write("nodehammer-gles3.js", "// loader");
    dir.write("nodehammer-gles3.wasm", "fake");
    dir.write("nh_runtime.json",
              std::format("{{\"schema\": {}, \"version\": \"test\"}}", web::compiledSchema()));
}

std::string readAll(const fs::path &p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

constexpr auto escapedKey = "run/007 \"test\" \\ #?&";
constexpr auto eventMap =
    R"({"A":{"Hits":{"Si":[]}},"run/007 \"test\" \\ #?&":{"Hits":{"Si":[]}}})";

void makeRecording(const fs::path &path, std::string first = "A") {
    nodehammer::EventRecordingWriter writer(path);
    writer.append(nodehammer::EventBuilder(first).finish());
    writer.append(nodehammer::EventBuilder(escapedKey).finish());
    writer.finish();
}

void checkNoScratch(const TempDir &dir) {
    for (const auto &entry : fs::directory_iterator(dir.path())) {
        CHECK(entry.is_regular_file());
        CHECK_FALSE(entry.path().filename().string().starts_with(".nh-"));
    }
}

} // namespace

TEST_CASE("with nothing to open, the staged root is the application", "[web][stage]") {
    TempDir runtime;
    TempDir target;
    makeRuntime(runtime);

    const web::StagedRoot staged =
        web::stageRoot({.runtime = runtime.path(), .target = target.path()});

    CHECK(staged.posture == web::Posture::Application);
    CHECK(staged.archive.empty());
    // The absence *is* the posture.
    CHECK_FALSE(fs::exists(target.path() / "nh_manifest.json"));
    // And the runtime came across whole.
    for (const auto *name : {"index.html", "compute_worker.js", "nodehammer-gles3.js",
                             "nodehammer-gles3.wasm", "nh_runtime.json"}) {
        CHECK(fs::is_regular_file(target.path() / name));
    }
}

TEST_CASE("an archive makes it a publication", "[web][stage]") {
    TempDir runtime;
    TempDir target;
    TempDir source;
    makeRuntime(runtime);
    const fs::path archive = source.write("my-detector.nhproj", "PK not really");

    const web::StagedRoot staged =
        web::stageRoot({.runtime = runtime.path(), .target = target.path(), .project = archive});

    CHECK(staged.posture == web::Posture::Viewer);
    CHECK(staged.archive == "my-detector.nhproj");
    CHECK(readAll(target.path() / "my-detector.nhproj") == "PK not really");

    const std::string sidecar = readAll(target.path() / "nh_manifest.json");
    CHECK_THAT(sidecar, Catch::Matchers::ContainsSubstring("\"archive\": \"my-detector.nhproj\""));
    CHECK_THAT(sidecar, Catch::Matchers::ContainsSubstring("\"lock\": true"));
    CHECK_THAT(sidecar, Catch::Matchers::ContainsSubstring("my-detector.nhproj\""));
}

TEST_CASE("a title overrides the derived one", "[web][stage]") {
    TempDir runtime, target, source;
    makeRuntime(runtime);
    const fs::path archive = source.write("p.nhproj", "PK");

    const web::StagedRoot staged = web::stageRoot({.runtime = runtime.path(),
                                                   .target = target.path(),
                                                   .project = archive,
                                                   .title = "ODD, tracker only"});
    (void)staged;
    CHECK_THAT(readAll(target.path() / "nh_manifest.json"),
               Catch::Matchers::ContainsSubstring("\"title\": \"ODD, tracker only\""));
}

TEST_CASE("re-staging without a project drops the previous sidecar", "[web][stage]") {
    // The failure this prevents is silent and total: a root that still claims a
    // publication it no longer contains comes up in viewer mode and fails to
    // fetch an archive that is not there, which reads as a broken viewer.
    TempDir runtime, target, source;
    makeRuntime(runtime);
    const fs::path archive = source.write("p.nhproj", "PK");

    static_cast<void>(
        web::stageRoot({.runtime = runtime.path(), .target = target.path(), .project = archive}));
    REQUIRE(fs::exists(target.path() / "nh_manifest.json"));

    const web::StagedRoot again =
        web::stageRoot({.runtime = runtime.path(), .target = target.path()});
    CHECK(again.posture == web::Posture::Application);
    CHECK_FALSE(fs::exists(target.path() / "nh_manifest.json"));
}

TEST_CASE("loose files need both halves", "[web][stage]") {
    TempDir runtime, target, source;
    makeRuntime(runtime);
    const fs::path config = source.write("scene.toml", "[project]\n");

    CHECK_THROWS_AS(
        web::stageRoot({.runtime = runtime.path(), .target = target.path(), .config = config}),
        nodehammer::Error);
}

TEST_CASE("what is not there is named, not guessed at", "[web][stage]") {
    TempDir runtime, target;
    makeRuntime(runtime);

    SECTION("a missing archive") {
        CHECK_THROWS_AS(web::stageRoot({.runtime = runtime.path(),
                                        .target = target.path(),
                                        .project = target.path() / "absent.nhproj"}),
                        nodehammer::Error);
    }
    SECTION("a missing runtime") {
        CHECK_THROWS_AS(
            web::stageRoot({.runtime = runtime.path() / "absent", .target = target.path()}),
            nodehammer::Error);
    }
}

TEST_CASE("staging a recording keeps indexed bytes separate from the locked archive",
          "[web][stage][event]") {
    TempDir runtime, target, source;
    makeRuntime(runtime);
    const auto recording = source.path() / "data.nhe";
    makeRecording(recording);
    const web::StageOptions options{.runtime = runtime.path(),
                                    .target = target.path(),
                                    .project = source.write("detector.nhproj", "PK"),
                                    .events = recording,
                                    .initialEvent = escapedKey,
                                    .event_world_scale = 0.1,
                                    .event_format = "nhe"};
    const auto staged = web::stageRoot(options);
    REQUIRE(staged.posture == web::Posture::Viewer);
    const auto sidecar = target.path() / "nh_manifest.json";
    const auto manifest = nlohmann::json::parse(readAll(sidecar));
    CHECK(manifest.at("archive") == "detector.nhproj");
    CHECK(manifest.at("lock") == true);
    const auto &events = manifest.at("events");
    CHECK(events.at("initialEvent") == escapedKey);
    CHECK(events.at("worldScale") == 0.1);
    CHECK(events.at("format") == "nhe");
    CHECK_FALSE(events.contains("initialIndex"));
    CHECK_FALSE(events.contains("energyScale"));
    const auto name = events.at("source").get<std::string>();
    CHECK(name.starts_with("events-"));
    CHECK(name.ends_with(".nhe"));
    const auto original = readAll(recording);
    CHECK(readAll(target.path() / name) == original);
    CHECK(nodehammer::EventRecording(target.path() / name).read(1).key() == escapedKey);

    // Same event count and key length, different record checksum.
    makeRecording(recording, "B");
    static_cast<void>(web::stageRoot(options));
    const auto updated = nlohmann::json::parse(readAll(sidecar));
    const auto changed = updated.at("events").at("source").get<std::string>();
    CHECK(changed != name);
    CHECK(readAll(target.path() / name) == original);
    CHECK(readAll(target.path() / changed) == readAll(recording));
    checkNoScratch(target);
}

TEST_CASE("event-only JSON publications preserve source bytes, selections and scales",
          "[web][stage][event]") {
    TempDir runtime, target, source;
    makeRuntime(runtime);
    web::StageOptions options{.runtime = runtime.path(),
                              .target = target.path(),
                              .events = source.write("run.json", eventMap),
                              .event_index = 0,
                              .event_world_scale = 0.1,
                              .event_energy_scale = 0.001,
                              .event_format = "phoenix"};
    const auto staged = web::stageRoot(options);
    CHECK(staged.posture == web::Posture::Viewer);
    CHECK(staged.archive.empty());
    const auto sidecar = target.path() / "nh_manifest.json";
    const auto manifest = nlohmann::json::parse(readAll(sidecar));
    CHECK_FALSE(manifest.contains("archive"));
    CHECK_FALSE(manifest.contains("lock"));
    CHECK(manifest.at("title") == "nodehammer events");
    const auto &events = manifest.at("events");
    const auto filename = events.at("source").get<std::string>();
    CHECK(filename.starts_with("events-"));
    CHECK(filename.ends_with(".json"));
    CHECK(events.at("initialIndex") == 0);
    CHECK_FALSE(events.contains("initialEvent"));
    CHECK(events.at("format") == "phoenix");
    CHECK(events.at("energyScale") == 0.001);
    CHECK(events.at("worldScale") == 0.1);
    CHECK(readAll(target.path() / filename) == eventMap);

    options.event_index.reset();
    options.initialEvent = escapedKey;
    options.event_format = "auto";
    static_cast<void>(web::stageRoot(options));
    const auto automatic = nlohmann::json::parse(readAll(sidecar));
    CHECK(automatic.at("events").at("initialEvent") == escapedKey);
    CHECK_FALSE(automatic.at("events").contains("format"));
    checkNoScratch(target);
}

TEST_CASE("a live detector can supply a scale without an event source", "[web][stage][event]") {
    TempDir runtime, target;
    makeRuntime(runtime);
    const auto staged = web::stageRoot(
        {.runtime = runtime.path(), .target = target.path(), .event_world_scale = 0.1});
    CHECK(staged.posture == web::Posture::Viewer);
    const auto manifest = nlohmann::json::parse(readAll(target.path() / "nh_manifest.json"));
    CHECK(manifest.at("events") == nlohmann::json{{"worldScale", 0.1}});
    CHECK_FALSE(manifest.contains("lock"));
    checkNoScratch(target);
}

TEST_CASE("bad event inputs fail staging without publishing a source or leaving scratch",
          "[web][stage][event]") {
    TempDir runtime, target, source;
    makeRuntime(runtime);
    web::StageOptions options{.runtime = runtime.path(), .target = target.path()};
    SECTION("unsupported file type") { options.events = source.write("file.bin", eventMap); }
    SECTION("missing file") { options.events = source.path() / "missing.json"; }
    SECTION("directory with a JSON name") {
        options.events = source.path() / "directory.json";
        REQUIRE(fs::create_directory(options.events));
    }
    SECTION("malformed JSON") { options.events = source.write("bad.json", "{"); }
    SECTION("an undecidable JSON map needs a format") {
        options.events = source.write("unknown.json", R"({"a":{}})");
    }
    SECTION("oversized JSON") {
        options.events = source.write("large.json", "{}");
        fs::resize_file(options.events, (64u << 20) + 1);
    }
    SECTION("unindexed NHE") { options.events = source.write("bad.nhe", "NHE1"); }
    SECTION("empty recording") {
        options.events = source.path() / "empty.nhe";
        nodehammer::EventRecordingWriter(options.events).finish();
    }
    SECTION("damaged selected event") {
        options.events = source.path() / "bad.nhe";
        makeRecording(options.events);
        auto bytes = readAll(options.events);
        bytes.at(nodehammer::eventRecordHeaderSize) ^= 1;
        source.write("bad.nhe", bytes);
    }
    CHECK_THROWS_AS(web::stageRoot(options), nodehammer::Error);
    for (const auto &entry : fs::directory_iterator(target.path())) {
        CHECK(fs::exists(runtime.path() / entry.path().filename()));
    }
    checkNoScratch(target);
}

TEST_CASE("invalid event options never replace a previous publication", "[web][stage][event]") {
    TempDir runtime, target, source;
    makeRuntime(runtime);
    web::StageOptions options{.runtime = runtime.path(),
                              .target = target.path(),
                              .events = source.write("old.json", eventMap)};
    static_cast<void>(web::stageRoot(options));
    const auto sidecar = target.path() / "nh_manifest.json";
    const auto original = readAll(sidecar);
    options.events = source.write("new.json", R"({"new":{"Hits":{"Si":[]}}})");
    SECTION("ambiguous event key") {
        options.events = source.path() / "duplicates.nhe";
        makeRecording(options.events, escapedKey);
        options.initialEvent = escapedKey;
    }
    SECTION("out-of-range ordinal") { options.event_index = 1; }
    SECTION("missing JSON event") { options.initialEvent = "absent"; }
    SECTION("missing source") {
        options.events.clear();
        options.event_index = 0;
    }
    SECTION("conflicting selections") {
        options.event_index = 0;
        options.initialEvent = "new";
    }
    SECTION("invalid world scale") { options.event_world_scale = 0.; }
    SECTION("unrepresentable world scale") { options.event_world_scale = 1e100; }
    SECTION("invalid energy scale") {
        options.event_energy_scale = std::numeric_limits<double>::infinity();
    }
    SECTION("EDM4hep has fixed units") {
        options.events = source.write(
            "edm.json", R"({"A":{"Tracks":{"collID":1,"collType":"Track","collection":[]}}})");
        options.event_energy_scale = 1.;
    }
    SECTION("recording") {
        options.events = source.path() / "run.nhe";
        makeRecording(options.events);
        SECTION("missing NHE event") { options.initialEvent = "absent"; }
        SECTION("invalid ordinal") { options.event_index = 2; }
        SECTION("wrong format") { options.event_format = "phoenix"; }
        SECTION("fixed units") { options.event_energy_scale = 0.1; }
    }
    CHECK_THROWS_AS(web::stageRoot(options), nodehammer::Error);
    CHECK(readAll(sidecar) == original);
    const auto file = nlohmann::json::parse(original).at("events").at("source").get<std::string>();
    CHECK(readAll(target.path() / file) == eventMap);
    for (const auto &entry : fs::directory_iterator(target.path())) {
        if (entry.path().filename().string().starts_with("events-")) {
            CHECK(entry.path().filename() == file);
        }
    }
    checkNoScratch(target);
}

TEST_CASE("native and browser publishing agree on recording selection and archive contents",
          "[web][stage][publication]") {
    TempDir runtime, target, source;
    for (const auto file : web::kRuntimeFiles) {
        runtime.write(file, "runtime");
    }
    makeRuntime(runtime);
    runtime.write("private.nhe", "must not travel");
    const auto path = source.path() / "local-recording.nhe";
    makeRecording(path);
    const auto raw = readAll(path);
    const auto bytes = std::as_bytes(std::span{raw});
    const web::PublicationEvents selection{.event_index = 1, .event_world_scale = 0.1};
    const auto name = web::publicationFileName(bytes, true, selection);
    CHECK_THROWS_AS(web::publicationFileName(bytes, true, {.event_index = 2}), nodehammer::Error);

    namespace viewer = nodehammer::viewer;
    auto ws = viewer::ZipWorkingSet::create();
    ws.writeEntry("detector.nhb", {});
    ws.writeEntry("events/example.nhe", {bytes.begin(), bytes.end()});
    ws.writeEntry("extra.JSON", {});
    ws.writeEntry("removed.xml", {});
    auto copy = viewer::ZipWorkingSet::openFromBytes(ws.serialize());
    copy.removeEntry("removed.xml");
    copy.writeEntry("extra.JSON", {});
    copy.writeEntry("data/test.XML", {});
    copy.writeEntry("legacy.NHPROJ", {});
    viewer::ArchiveProjectFs project(std::move(copy));
    CHECK(viewer::archiveEventFiles(project) ==
          std::vector<std::string>{"data/test.XML", "events/example.nhe", "extra.JSON",
                                   "legacy.NHPROJ"});
    const auto archive = project.serialize();
    const auto out = target.path() / "site";
    const web::LadderInputs assets{.explicitDir = runtime.path()};
    CHECK_THROWS_WITH(
        viewer::publishNative(archive, out, path, selection, true,
                              {.explicitDir = source.path(), .embedderDir = runtime.path()}),
        Catch::Matchers::ContainsSubstring("Web runtime folder"));
    const auto eventsOnly = target.path() / "events-only";
    viewer::publishNative({}, eventsOnly, path, selection, true, assets);
    const auto noProject = nlohmann::json::parse(readAll(eventsOnly / "nh_manifest.json"));
    CHECK_FALSE(noProject.contains("archive"));
    CHECK(noProject.at("events").at("source") == name);
    CHECK_THROWS(viewer::publishNative(archive, out, path, {.event_index = 4}, false, assets));
    CHECK(fs::is_empty(out));
    viewer::publishNative(archive, out, path, selection, false, assets);
    const auto manifest = readAll(out / "nh_manifest.json");
    const auto site = nlohmann::json::parse(manifest);
    const auto archiveName = site.at("archive").get<std::string>();
    auto browser = selection;
    browser.source = name;
    CHECK(site == nlohmann::json::parse(web::publicationManifest(archiveName, false, browser)));
    CHECK_FALSE(site.at("lock").get<bool>());
    CHECK(site.at("events").at("initialIndex") == 1);
    CHECK(site.at("events").at("worldScale") == 0.1);
    CHECK(manifest.find("local-recording") == std::string::npos);
    CHECK(readAll(out / name) == raw);
    CHECK_FALSE(fs::exists(out / "private.nhe"));
    CHECK(readAll(out / archiveName) ==
          std::string(reinterpret_cast<const char *>(archive.data()), archive.size()));
    CHECK_THROWS(viewer::publishNative(archive, out, {}, {}, true, assets));
    CHECK(readAll(out / "nh_manifest.json") == manifest);
}

TEST_CASE("CLI staging inherits the project units even without a recording", "[web][stage]") {
    TempDir runtime, target, source;
    makeRuntime(runtime);
    namespace viewer = nodehammer::viewer;
    auto ws = viewer::ZipWorkingSet::create();
    const auto manifest = viewer::serializeProjectManifest(
        {.config_key = "a.toml", .geometry_key = "a.nhb", .world_scale = 0.5f});
    auto raw = std::as_bytes(std::span{manifest});
    ws.writeEntry("nodehammer.toml", {raw.begin(), raw.end()});
    const auto archive = ws.serialize();
    const auto file = source.write(
        "project.nhproj",
        std::string_view(reinterpret_cast<const char *>(archive.data()), archive.size()));
    web::StageOptions options{.runtime = runtime.path(), .target = target.path(), .project = file};
    auto published = [&]() {
        static_cast<void>(web::stageRoot(options));
        return nlohmann::json::parse(readAll(target.path() / "nh_manifest.json")).at("events");
    };
    CHECK(published() == nlohmann::json{{"worldScale", 0.5}});
    options.project.clear();
    options.config = source.write("a.toml", "[project]\n");
    options.geometry = source.write("a.nhb", "blob");
    source.write("nodehammer.toml", manifest);
    CHECK(published() == nlohmann::json{{"worldScale", 0.5}});
    options.event_world_scale = 1.;
    CHECK(published() == nlohmann::json{{"worldScale", 1.}});
}
