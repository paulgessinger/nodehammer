#include <event/event_record_internal.hpp>
#include <viewer/archive_project_fs.hpp>
#include <viewer/publication.hpp>
#include <viewer/ui/publish_dialog.hpp>
#include <viewer/web_package.hpp>

#include <nlohmann/json.hpp>
#include <nodehammer/event_builder.hpp>

#include <catch2/catch_test_macros.hpp>

namespace {
using namespace nodehammer;
using namespace nodehammer::viewer;

std::vector<std::byte> project() {
    auto archive = ZipWorkingSet::create();
    archive.writeEntry("detector.nhb", {std::byte{42}});
    return archive.serialize();
}

void addRuntime(WebPackage &package) {
    for (const auto name : web::kRuntimeFiles) {
        const std::byte placeholder{42};
        package.add(name, {&placeholder, 1});
    }
}

nlohmann::json readManifest(ZipWorkingSet &result) {
    const auto sidecar = result.read("nh_manifest.json");
    REQUIRE(sidecar);
    const auto contents = sidecar->span();
    return nlohmann::json::parse(reinterpret_cast<const char *>(contents.data()),
                                 reinterpret_cast<const char *>(contents.data() + contents.size()));
}
} // namespace

TEST_CASE("Publish chooses a starting event only within its recording", "[viewer][publish]") {
    ui::PublishDialog draft;
    draft.scale = 0.1;
    draft.published.source = "shared.json";
    draft.published.initialEvent = "run/4";
    draft.published.event_energy_scale = 0.001;
    draft.published.event_format = "phoenix";
    draft.source = ui::PublishSource::Published;
    auto selected = draft.selection();
    CHECK(selected.source.empty());
    CHECK(selected.initialEvent == "run/4");
    CHECK_FALSE(selected.event_index);
    CHECK(selected.event_energy_scale == 0.001);

    draft.keep_start = false;
    draft.published_index = 5;
    selected = draft.selection();
    CHECK(selected.initialEvent.empty());
    CHECK(selected.event_index == 5);
    draft.source = ui::PublishSource::File;
    draft.recording = "/private/sample.nhe";
    selected = draft.selection();
    CHECK(selected.source.empty());
    CHECK(selected.initialEvent.empty());
    CHECK(selected.event_index == 0);
    CHECK_FALSE(selected.event_energy_scale);
    CHECK(selected.event_format == "auto");
    draft.index = -1;
    CHECK_THROWS_AS((void)draft.selection(), std::runtime_error);

    draft.source = ui::PublishSource::Project;
    WebPackage package(project(), false, draft.selection(), std::nullopt);
    addRuntime(package);
    auto result = ZipWorkingSet::openFromBytes(package.finish());
    const auto manifest = readManifest(result);
    CHECK(manifest.at("lock") == false);
    CHECK(manifest.at("events") == nlohmann::json{{"worldScale", 0.1}});
    CHECK(result.listAtPrefix("").size() == std::size(web::kRuntimeFiles) + 2);
}

TEST_CASE("A locked publication downloads a separate read-only copy", "[viewer][publish]") {
    using Origin = ArchiveProjectFs::Provenance;
    const ArchiveProjectFs site(ZipWorkingSet::openFromBytes(project()), Origin::Remote);
    const ArchiveProjectFs local(ZipWorkingSet::openFromBytes(project()), Origin::Local);
    CHECK_FALSE(canDownloadPublishedCopy(site, true));
    CHECK_FALSE(canDownloadPublishedCopy(local, false));
    REQUIRE(canDownloadPublishedCopy(site, false));

    const auto original = site.serialize();
    const auto generation = site.generation();
    ui::PublishDialog draft;
    draft.locked_copy = true;
    draft.lock = false; // A URL can lock a site whose manifest defaults to editable.
    WebPackage package(original, draft.outputLocked(), draft.selection(), std::nullopt);
    addRuntime(package);
    auto result = ZipWorkingSet::openFromBytes(package.finish());
    const auto manifest = readManifest(result);
    CHECK(manifest.at("lock") == true);
    CHECK_FALSE(manifest.contains("events"));
    const auto copy = result.read(manifest.at("archive").get<std::string>());
    REQUIRE(copy);
    CHECK(std::ranges::equal(copy->span(), original));
    CHECK(site.generation() == generation);
    CHECK_FALSE(site.dirty());
    CHECK_FALSE(site.isBound());
}

TEST_CASE("Browser publication preserves its recording outside the project", "[viewer][publish]") {
    const auto data = detail::encodeEventExample(EventBuilder("run/3").finish());
    ui::PublishDialog draft;
    draft.source = ui::PublishSource::Published;
    draft.published.source = "original.nhe";
    draft.published.initialEvent = "run/3";
    draft.scale = 0.1;
    WebPackage package(project(), true, draft.selection(), true);
    addRuntime(package);
    CHECK_THROWS((void)package.finish());
    package.add("", data);
    auto result = ZipWorkingSet::openFromBytes(package.finish());
    const auto manifest = readManifest(result);
    CHECK(manifest.at("lock") == true);
    const auto &events = manifest.at("events");
    CHECK(events.at("initialEvent") == "run/3");
    CHECK(events.at("worldScale") == 0.1);
    const auto name = events.at("source").get<std::string>();
    CHECK(name.starts_with("events-"));
    CHECK(name.ends_with(".nhe"));
    const auto recording = result.read(name);
    REQUIRE(recording);
    CHECK(std::ranges::equal(recording->span(), data));
    const auto bytes = result.read(manifest.at("archive").get<std::string>());
    REQUIRE(bytes);
    auto detector = ZipWorkingSet::openFromBytes(bytes->span());
    CHECK(detector.listAtPrefix("").size() == 1);
    CHECK(detector.contains("detector.nhb"));
    CHECK_FALSE(result.contains("original.nhe"));
}

TEST_CASE("Browser publication validates JSON defaults before downloading", "[viewer][publish]") {
    constexpr std::string_view source = R"({"A":{"Hits":{"Si":[]}},"B":{"Hits":{"Si":[]}}})";
    const auto bytes = std::as_bytes(std::span{source});
    WebPackage bad({}, true, {.event_index = 2}, false);
    CHECK_THROWS(bad.add("", bytes));
    WebPackage package({}, true, {.event_index = 1}, false);
    package.add("", bytes);
    CHECK_THROWS((void)package.finish());
    addRuntime(package);
    auto result = ZipWorkingSet::openFromBytes(package.finish());
    const auto manifest = readManifest(result);
    CHECK_FALSE(manifest.contains("archive"));
    CHECK(manifest.at("events").at("initialIndex") == 1);
    CHECK(result.contains(manifest.at("events").at("source").get<std::string>()));
}

TEST_CASE("Publish keeps edited detector units ahead of session and site scale",
          "[viewer][publish]") {
    ui::PublishDialog draft;
    draft.source = ui::PublishSource::Published;
    draft.published.source = "events.nhe";
    draft.published.event_world_scale = 0.1;
    draft.setUnits(0.1f, std::nullopt);
    CHECK(draft.selection().event_world_scale == 0.1);
    draft.setUnits(1.f, 0.1f);
    CHECK(draft.selection().event_world_scale == 1.);
    CHECK(draft.session_units_override);
    draft.setUnits(std::nullopt, 0.1f);
    CHECK_FALSE(draft.selection().event_world_scale);
    CHECK(draft.session_units_override);
    draft.source = ui::PublishSource::Project;
    draft.setUnits(std::nullopt, std::nullopt);
    CHECK_FALSE(draft.selection().event_world_scale);
    CHECK_FALSE(draft.session_units_override);
}

TEST_CASE("Publish writes Phoenix MeV and site settings only for the selected source",
          "[viewer][publish]") {
    ui::PublishDialog draft;
    draft.source = ui::PublishSource::File;
    draft.recording = "local.JsOn";
    draft.json_reader = "phoenix";
    draft.energy_scale = 0.001;
    draft.lock = false;
    draft.title = "Detector display";
    draft.view_defaults = R"({"cameraYaw":18,"pbr":true})";
    WebPackage package(project(), draft.lock, draft.selection(), false, draft.title,
                       draft.view_defaults);
    constexpr std::string_view source = R"({"A":{"Hits":{"Si":[]}}})";
    package.add("", std::as_bytes(std::span{source}));
    addRuntime(package);
    auto result = ZipWorkingSet::openFromBytes(package.finish());
    const auto manifest = readManifest(result);
    CHECK(manifest.at("events").at("format") == "phoenix");
    CHECK(manifest.at("events").at("energyScale") == 0.001);
    CHECK(manifest.at("lock") == false);
    CHECK(manifest.at("title") == draft.title);
    CHECK(manifest.at("defaults") == nlohmann::json::parse(draft.view_defaults));
    draft.recording = "new.NHE";
    CHECK(draft.selection().event_format == "auto");
    CHECK_FALSE(draft.selection().event_energy_scale);
    draft.recording = "other.json";
    draft.recordingChanged();
    CHECK(draft.selection().event_format == "auto");
    CHECK_FALSE(draft.selection().event_energy_scale);
    draft.json_reader = "edm4hep";
    CHECK(draft.selection().event_format == "edm4hep");
    CHECK_FALSE(draft.selection().event_energy_scale);
}

TEST_CASE("Publish yields to pending prompts after an in-flight job", "[viewer][publish]") {
    ui::PublishDialog draft;
    CHECK_FALSE(draft.yieldsToPrompt(false));
    CHECK(draft.yieldsToPrompt(true));
    draft.busy = true;
    CHECK_FALSE(draft.yieldsToPrompt(true));
    draft.busy = false;
    CHECK(draft.yieldsToPrompt(true));
}
