#include <viewer/event_load_job.hpp>

#include <catch2/catch_test_macros.hpp>

#include "detail/file_io.hpp"

#include <filesystem>
#include <string>
#include <string_view>

namespace {
using namespace nodehammer;
using namespace nodehammer::viewer;

TEST_CASE("Browser event bytes open inline and survive the picker callback", "[event]") {
    EventLoadJob job;
    std::string bytes = R"({"first":{},"second":{}})";
    auto opened = job.start({.request = 1,
                             .input = std::string_view{bytes},
                             .format = "phoenix",
                             .project_key = "run.json"});
    bytes.clear();
    REQUIRE(opened);
    CHECK(opened->source.project_key == "run.json");
    REQUIRE(opened->source.size() == 2);
    CHECK(opened->source.read(1).key() == "second");
    CHECK_FALSE(job.pending());
    CHECK_FALSE(job.busy());
    CHECK_FALSE(job.poll());
    CHECK_FALSE(job.wait());
}

TEST_CASE("The browser can retry an ambiguous event format immediately", "[event]") {
    EventLoadJob job;
    constexpr std::string_view bytes = R"({"A":{"podioVersion":"1"},"B":{}})";
    CHECK_THROWS_AS(job.start({.request = 1, .input = bytes}), Error);
    job.cancel();
    const auto opened = job.start({.request = 2, .input = bytes, .format = "phoenix"});
    REQUIRE(opened);
    CHECK(opened->source.find("B") == 1);
}

TEST_CASE("The browser opens the selected project record and keeps seeks in memory", "[event]") {
    const auto path = std::filesystem::temp_directory_path() / "web-event-load.nhe";
    {
        EventRecordingWriter writer(path);
        const auto events = demoEvents();
        writer.append(events.events.at(0));
        writer.append(events.events.at(1));
        writer.finish();
    }
    const ByteBuffer member(detail::file_io::readFile(path));
    std::filesystem::remove(path);
    EventLoadJob job;
    auto opened = job.start({.request = 1, .input = member, .index = 1, .project_key = "run.nhe"});
    REQUIRE(opened);
    REQUIRE(opened->source.recording);
    CHECK(opened->source.project_key == "run.nhe");
    CHECK(opened->index == 1);
    CHECK(opened->source.read(opened->index).key() == "demo/2");
    CHECK_FALSE(job.needsWorkerSeek(opened->source));
    CHECK(opened->source.read(0).key() == "demo/1");
    CHECK_THROWS_AS(job.start({.request = 2, .input = member, .index = 2}), Error);
    CHECK_FALSE(job.pending());
}

} // namespace
