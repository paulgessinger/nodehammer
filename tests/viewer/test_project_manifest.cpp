#include <viewer/project_manifest.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstring>
#include <span>
#include <string_view>
#include <vector>

using nodehammer::viewer::parseProjectManifest;

namespace {

std::vector<std::byte> asBytes(std::string_view s) {
    std::vector<std::byte> out(s.size());
    std::memcpy(out.data(), s.data(), s.size());
    return out;
}

} // namespace

TEST_CASE("parseProjectManifest reads [project] entry keys", "[viewer][project_manifest]") {
    auto toml = asBytes("[project]\nconfig = \"scene.toml\"\ngeometry = \"scene.nhb.zst\"\n"
                        "title = \"ODD\"\n\n[view]\ncamera = { fov = 45 }\n");
    auto m = parseProjectManifest(toml);
    REQUIRE(m.has_value());
    REQUIRE(m->config_key == "scene.toml");
    REQUIRE(m->geometry_key == "scene.nhb.zst");
}

TEST_CASE("parseProjectManifest requires both entry keys", "[viewer][project_manifest]") {
    // Config only → nullopt (caller falls back to recognition).
    REQUIRE_FALSE(
        parseProjectManifest(asBytes("[project]\nconfig = \"scene.toml\"\n")).has_value());
    // Geometry only → nullopt.
    REQUIRE_FALSE(
        parseProjectManifest(asBytes("[project]\ngeometry = \"scene.nhb.zst\"\n")).has_value());
    // No [project] section → nullopt.
    REQUIRE_FALSE(parseProjectManifest(asBytes("[view]\ncamera = {}\n")).has_value());
}

TEST_CASE("parseProjectManifest returns nullopt on malformed TOML", "[viewer][project_manifest]") {
    REQUIRE_FALSE(parseProjectManifest(asBytes("this = = not toml [[[\n")).has_value());
    REQUIRE_FALSE(parseProjectManifest(asBytes("")).has_value());
}

TEST_CASE("Project manifest round trips detector units and the default example",
          "[viewer][project_manifest]") {
    using namespace nodehammer::viewer;
    const ProjectManifest m{"scene.toml", "scene.nhb", 0.1f, "events/a'b.nhe", 14};
    const auto loaded = parseProjectManifest(asBytes(serializeProjectManifest(m)));
    REQUIRE(loaded);
    CHECK(loaded->world_scale == 0.1f);
    CHECK(loaded->event_source == m.event_source);
    CHECK(loaded->initial_index == 14);
    CHECK(loaded->event_error.empty());
    const auto minimal = parseProjectManifest(asBytes(serializeProjectManifest({"a", "b"})));
    REQUIRE(minimal);
    CHECK_FALSE(minimal->world_scale);
    CHECK(minimal->event_source.empty());
    CHECK(minimal->event_error.empty());
}

TEST_CASE("Malformed project event settings never invalidate detector roots",
          "[viewer][project_manifest]") {
    using namespace nodehammer::viewer;
    const std::string roots = "[project]\nconfig='a'\ngeometry='b'\n";
    for (const auto *bad : {"nan", "inf", "-1", "0", "'0.1'", "true", "1e100"}) {
        CAPTURE(bad);
        auto m = parseProjectManifest(asBytes(roots + "world_scale=" + bad));
        REQUIRE(m);
        CHECK_FALSE(m->world_scale);
        CHECK_FALSE(m->event_error.empty());
        CHECK(m->geometry_key == "b");
    }
    for (const auto *bad : {"", "/", "../a.nhe", "dir//a.nhe", "dir/./a.nhe", "/tmp/file",
                            "dir/../a.nhe", "C:\\recording.nhe", "https://example.org/run.nhe"}) {
        CAPTURE(bad);
        auto m = parseProjectManifest(asBytes(roots + "[events]\nsource='" + bad + "'"));
        REQUIRE(m);
        CHECK(m->event_source.empty());
        CHECK_FALSE(m->event_error.empty());
        CHECK(m->config_key == "a");
    }
    for (const auto *bad : {"-1", "1.5", "false", "'1'"}) {
        CAPTURE(bad);
        auto m =
            parseProjectManifest(asBytes(roots + "[events]\nsource='x'\ninitial_index=" + bad));
        REQUIRE(m);
        CHECK(m->event_source.empty());
        CHECK_FALSE(m->event_error.empty());
    }
}

TEST_CASE("Editing project defaults preserves view and extension metadata",
          "[viewer][project_manifest]") {
    using namespace nodehammer::viewer;
    const auto input =
        asBytes("[project]\nconfig='scene'\ngeometry='geo'\ntitle='Tracker'\n"
                "[view]\ncamera={distance=500} # preserve pose\n[events]\nx_extra = 42\n"
                "[other]\nflag = true\n");
    auto settings = parseProjectManifest(input).value();
    settings.event_source = "example.nhe";
    settings.world_scale = 1.f;
    auto updated = editProjectManifest(input, settings, ProjectSetting::DetectorScale);
    updated = editProjectManifest(asBytes(updated), settings, ProjectSetting::EventSource);
    auto reopened = parseProjectManifest(asBytes(updated));
    REQUIRE(reopened);
    CHECK(reopened->event_source == "example.nhe");
    CHECK(reopened->world_scale == 1.f);
    settings.event_source.clear();
    settings.world_scale.reset();
    updated = editProjectManifest(asBytes(updated), settings, ProjectSetting::EventSource);
    updated = editProjectManifest(asBytes(updated), settings, ProjectSetting::DetectorScale);
    reopened = parseProjectManifest(asBytes(updated));
    REQUIRE(reopened);
    CHECK_FALSE(reopened->world_scale);
    CHECK(reopened->event_source.empty());
    CHECK(reopened->event_error.empty());
    CHECK(updated.contains("Tracker"));
    CHECK(updated.contains("camera={distance=500} # preserve pose"));
    CHECK(updated.contains("x_extra = 42"));
    CHECK(updated.contains("flag = true"));
}

TEST_CASE("Project settings edits do not repair an unrelated malformed field",
          "[viewer][project_manifest]") {
    using namespace nodehammer::viewer;
    const std::string roots = "[project]\nconfig='a'\ngeometry='b'\n";
    const auto badIndex = asBytes(roots + "[events]\nsource='run.nhe'\ninitial_index=-2\n");
    auto m = parseProjectManifest(badIndex).value();
    REQUIRE_FALSE(m.event_error.empty());
    m.world_scale = 0.1f;
    const auto scaled = editProjectManifest(badIndex, m, ProjectSetting::DetectorScale);
    CHECK(scaled.contains("run.nhe"));
    CHECK(scaled.contains("-2"));
    const auto reopened = parseProjectManifest(asBytes(scaled)).value();
    CHECK(reopened.world_scale == 0.1f);
    CHECK_FALSE(reopened.event_error.empty());

    const auto badScale = asBytes(roots + "world_scale='bad units'\n");
    auto other = parseProjectManifest(badScale).value();
    other.event_source = "events/example.nhe";
    const auto included = editProjectManifest(badScale, other, ProjectSetting::EventSource);
    CHECK(included.contains("bad units"));
    auto checked = parseProjectManifest(asBytes(included)).value();
    CHECK(checked.event_source == other.event_source);
    CHECK_FALSE(checked.event_error.empty());
}
