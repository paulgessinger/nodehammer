#include "cli_test_support.hpp"

#include <detail/file_io.hpp>
#include <event/event_data.hpp>
#include <nodehammer/event_recording.hpp>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
#include <string>

namespace {
namespace fs = std::filesystem;
using namespace nodehammer;
using nhtest::runCaptured;

struct Files {
    const fs::path directory =
        fs::temp_directory_path() / ("nh_cli_events_" + std::to_string(nhtest::currentProcessId()));
    const std::string input = (directory / "source.json").string();
    const std::string recording = (directory / "events.nhe").string();
    const std::string step = (directory / "step.nhe").string();

    Files() { REQUIRE(fs::create_directory(directory)); }

    ~Files() {
        std::error_code ec;
        fs::remove_all(directory, ec);
    }
};

constexpr auto phoenix = R"({
    "z":{"runNumber":"007","eventNumber":18446744073709551615},
    "a":{"PlanarCaloCells":{"P":{"plane":[0,0,1,7],"cells":[{"energy":-1000,"pos":[1,2],"cellSize":0.5}]}}}
})";
} // namespace

TEST_CASE("events CLI packs JSON, lists identities and extracts the stored record",
          "[cli][event]") {
    const Files files;
    std::ofstream(files.input) << phoenix;
    const auto pack = runCaptured({"events", "pack", "-i", files.input, "-o", files.recording,
                                   "--event-energy-scale", "0.001"});
    INFO(pack.err);
    REQUIRE(pack.code == 0);
    CHECK((pack.out == files.recording + "\n" || pack.out == files.recording + "\r\n"));
    const EventRecording recording(files.recording);
    REQUIRE(recording.index().size() == 2);
    const auto scene = recording.read(1);
    CHECK(detail::EventAccess::get(scene).planarCaloCells.at(0).cells.at(0).energy == -1.);

    const auto list = runCaptured({"events", "list", "-i", files.recording});
    REQUIRE(list.code == 0);
    const auto index = nlohmann::json::parse(list.out);
    CHECK(index.at("schema") == 1);
    const auto &events = index.at("events");
    REQUIRE(events.size() == 2);
    CHECK(events.at(0).at("key") == "z");
    CHECK(events.at(0).at("runNumber") == "007");
    CHECK(events.at(0).at("eventNumber") == "18446744073709551615");
    CHECK(events.at(0).at("offset") == 0);
    CHECK(events.at(1).at("index") == 1);
    CHECK(events.at(1).at("key") == "a");
    CHECK(events.at(1).at("eventNumber").is_null());
    CHECK(events.at(1).at("offset") == recording.record(0).size());
    CHECK(events.at(1).at("length") == recording.record(1).size());

    const auto extract = runCaptured(
        {"events", "extract", "-i", files.recording, "--event-index", "1", "-o", files.step});
    REQUIRE(extract.code == 0);
    CHECK((extract.out == files.step + "\n" || extract.out == files.step + "\r\n"));
    CHECK(detail::file_io::readFile(files.step) == recording.record(1));
}

TEST_CASE("events CLI supports explicit readers and uncompressed records", "[cli][event]") {
    const Files files;
    std::ofstream(files.input) << R"({"untyped":{}})";
    CHECK(runCaptured({"events", "pack", "-i", files.input, "-o", files.recording})
              .mentions("NH1409"));
    CHECK_FALSE(fs::exists(files.recording));
    REQUIRE(runCaptured({"events", "pack", "-i", files.input, "-o", files.recording,
                         "--event-format", "phoenix", "--raw"})
                .code == 0);
    const EventRecording recording(files.recording);
    CHECK(recording.record(0) == encodeEventRecord(recording.read(0), false));
}

TEST_CASE("events CLI refuses mixed input, bad units and invalid ordinals", "[cli][event]") {
    const Files files;
    std::ofstream(files.input)
        << R"({"A":{"Hits":{"H":[]}},"B":{"C":{"collID":1,"collType":"C","collection":[]}}})";
    CHECK(runCaptured({"events", "pack", "-i", files.input, "-o", files.recording})
              .mentions("NH1410"));
    std::ofstream(files.input)
        << R"({"A":{"Tracks":{"collID":1,"collType":"edm4hep::TrackCollection","collection":[]}}})";
    for (const auto *factor : {"1", "0", "-1"}) {
        CHECK(runCaptured({"events", "pack", "-i", files.input, "-o", files.recording,
                           "--event-energy-scale", factor})
                  .code != 0);
        CHECK_FALSE(fs::exists(files.recording));
    }
    REQUIRE(runCaptured({"events", "pack", "-i", files.input, "-o", files.recording}).code == 0);
    for (const auto *ordinal : {"1", "-1", "1.5", "18446744073709551616"}) {
        CHECK(runCaptured({"events", "extract", "-i", files.recording, "-o", files.step,
                           "--event-index", ordinal})
                  .code != 0);
        CHECK_FALSE(fs::exists(files.step));
    }
}

TEST_CASE("events CLI recovers a complete prefix and never replaces an existing file",
          "[cli][event]") {
    const Files files;
    std::ofstream(files.input) << phoenix;
    REQUIRE(runCaptured({"events", "pack", "-i", files.input, "-o", files.recording}).code == 0);
    const auto first = EventRecording(files.recording).record(0);
    fs::resize_file(files.recording, first.size() + eventRecordHeaderSize);
    const auto original = detail::file_io::readFile(files.recording);
    CHECK(runCaptured({"events", "list", "-i", files.recording}).code != 0);
    const auto report = runCaptured({"events", "recover", "-i", files.recording, "-o", files.step});
    REQUIRE(report.code == 0);
    CHECK((report.out == files.step + "\n" || report.out == files.step + "\r\n"));
    CHECK(report.err.find("offset " + std::to_string(first.size())) != std::string::npos);
    CHECK(report.err.find("incomplete payload") != std::string::npos);
    CHECK(report.err.find("hide later events") != std::string::npos);
    CHECK(report.err.find("discarded " + std::to_string(eventRecordHeaderSize) + " bytes") !=
          std::string::npos);
    const EventRecording recovered(files.step);
    REQUIRE(recovered.index().size() == 1);
    CHECK(recovered.record(0) == first);
    CHECK(runCaptured({"events", "pack", "-i", files.input, "-o", files.recording}).code != 0);
    CHECK(runCaptured(
              {"events", "extract", "-i", files.step, "--event-index", "0", "-o", files.recording})
              .code != 0);
    CHECK(runCaptured({"events", "recover", "-i", files.recording, "-o", files.recording}).code !=
          0);
    CHECK(detail::file_io::readFile(files.recording) == original);
}

TEST_CASE("events CLI identifies a partial header, the old index or the end of records",
          "[cli][event]") {
    const Files files;
    std::ofstream(files.input) << phoenix;
    REQUIRE(runCaptured({"events", "pack", "-i", files.input, "-o", files.recording}).code == 0);
    const auto index = EventRecording(files.recording).index();
    const auto end = index.back().offset + index.back().length;
    SECTION("Old index") {
        const auto report =
            runCaptured({"events", "recover", "-i", files.recording, "-o", files.step});
        REQUIRE(report.code == 0);
        CHECK(report.err.find("start of index") != std::string::npos);
        CHECK(EventRecording(files.step).index().size() == 2);
    }
    SECTION("End of file") {
        fs::resize_file(files.recording, end);
        const auto report =
            runCaptured({"events", "recover", "-i", files.recording, "-o", files.step});
        REQUIRE(report.code == 0);
        CHECK(report.err.find("end of file") != std::string::npos);
        CHECK(report.err.find("discarded 0 bytes") != std::string::npos);
        CHECK(EventRecording(files.step).index().size() == 2);
    }
    SECTION("Partial header") {
        fs::resize_file(files.recording, index.front().length + 3);
        const auto report =
            runCaptured({"events", "recover", "-i", files.recording, "-o", files.step});
        REQUIRE(report.code == 0);
        CHECK(report.err.find("incomplete header") != std::string::npos);
        CHECK(report.err.find("discarded 3 bytes") != std::string::npos);
        CHECK(EventRecording(files.step).index().size() == 1);
    }
    SECTION("No complete event") {
        fs::resize_file(files.recording, 4);
        const auto report =
            runCaptured({"events", "recover", "-i", files.recording, "-o", files.step});
        REQUIRE(report.code != 0);
        CHECK(report.mentions("NH1413"));
        CHECK_FALSE(fs::exists(files.step));
    }
}

TEST_CASE("events CLI leaves no output on corrupt records", "[cli][event]") {
    const Files files;
    std::ofstream(files.input) << phoenix;
    REQUIRE(runCaptured({"events", "pack", "-i", files.input, "-o", files.recording}).code == 0);
    const auto last = EventRecording(files.recording).index().at(1);
    auto corrupt = detail::file_io::readFile(files.recording);
    corrupt.at(last.offset + last.length - 1) ^= std::byte{1};
    detail::file_io::writeFile(files.recording, corrupt);
    CHECK(runCaptured(
              {"events", "extract", "-i", files.recording, "--event-index", "1", "-o", files.step})
              .code != 0);
    CHECK_FALSE(fs::exists(files.step));
    CHECK(runCaptured({"events", "recover", "-i", files.recording, "-o", files.step}).code != 0);
    CHECK_FALSE(fs::exists(files.step));
    for (const auto &entry : fs::directory_iterator(files.directory)) {
        CHECK(entry.is_regular_file());
    }
}
