#include "cli_test_support.hpp"

#include <detail/file_io.hpp>
#include <event/event_data.hpp>
#include <nodehammer/event_recording.hpp>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
#include <string>
#include <variant>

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

TEST_CASE("events CLI packs JiveXML files in argument order, including repeated keys",
          "[cli][event]") {
    const Files files;
    const auto second = (files.directory / "another.xml").string();
    // Detection follows content even with a UTF-8 BOM, whitespace and a .json suffix.
    std::ofstream(files.input) << "\xef\xbb\xbf \n\t" << R"(<Event runNumber="007" eventNumber="90">
        <S3D count="1"><x>1</x><y>2</y><z>3</z></S3D>
    </Event>)";
    std::ofstream(second) << R"(<Event runNumber="007" eventNumber="2"><Unsupported/></Event>)";
    const auto pack = runCaptured({"events", "pack", "-i", files.input, "--input", second, "-i",
                                   files.input, "-o", files.recording});
    INFO(pack.err);
    REQUIRE(pack.code == 0);
    CHECK(pack.mentions("NH1415"));
    CHECK(pack.mentions(second));
    const EventRecording recording(files.recording);
    REQUIRE(recording.index().size() == 3);
    CHECK(recording.index().at(0).runNumber == "007");
    CHECK(recording.index().at(0).eventNumber == "90");
    CHECK(recording.index().at(1).key == "007/2");
    CHECK(recording.index().at(2).key == "007/90");
    const auto scene = recording.read(0);
    const auto &hit = detail::EventAccess::get(scene).hits.at(0).rows.at(0);
    CHECK(std::get<detail::EventPoint>(hit.shape).at(2) == 30.);
}

TEST_CASE("events CLI preserves JiveXML TRT circles and track associations", "[cli][event]") {
    const Files files;
    std::ofstream(files.input) << R"(<Event runNumber="1" eventNumber="20">
        <Track count="1"><pt>4</pt><numHits>1</numHits><hits>42</hits></Track>
        <TRT count="1"><phi>0</phi><rhoz>-281</rhoz><sub>0</sub>
        <driftR>0.15</driftR><id>42</id></TRT>
    </Event>)";
    const auto pack = runCaptured({"events", "pack", "-i", files.input, "-o", files.recording,
                                   "--event-format", "jivexml", "--raw"});
    INFO(pack.err);
    REQUIRE(pack.code == 0);
    const EventRecording recording(files.recording);
    const auto scene = recording.read(0);
    const auto &event = detail::EventAccess::get(scene);
    const auto &circle = std::get<EventDriftCircle>(event.hits.at(0).rows.at(0).shape);
    CHECK(circle.center.at(2) == -2810.);
    CHECK(circle.radius == 1.5);
    CHECK(circle.axis.at(0) == 1.);
    const auto &link = event.tracks.at(0).rows.at(0).hits.value().at(0);
    CHECK(detail::resolve(event.hits, link) == &event.hits.at(0).rows.at(0));
    CHECK(recording.record(0) == encodeEventRecord(scene, false));
}

TEST_CASE("events CLI detects each input independently and never publishes a partial recording",
          "[cli][event]") {
    const Files files;
    const auto xml = (files.directory / "event.xml").string();
    std::ofstream(files.input) << phoenix;
    std::ofstream(xml) << R"(<Event runNumber="3" eventNumber="7"/>)";
    SECTION("JiveXML and JSON in one recording") {
        const auto pack = runCaptured({"events", "pack", "-i", files.input, "-i", xml, "-o",
                                       files.recording, "--event-format", "auto"});
        INFO(pack.err);
        REQUIRE(pack.code == 0);
        const EventRecording recording(files.recording);
        REQUIRE(recording.index().size() == 3);
        CHECK(recording.index().at(0).key == "z");
        CHECK(recording.index().at(1).key == "a");
        CHECK(recording.index().at(2).key == "3/7");
    }
    SECTION("Invalid second file") {
        for (const auto *invalid : {"<Event>", "<geometry/>", "<Event/><Event/>"}) {
            std::ofstream(xml) << invalid;
            const auto pack = runCaptured(
                {"events", "pack", "-i", files.input, "-i", xml, "-o", files.recording});
            CHECK(pack.code != 0);
            CHECK(pack.mentions("NH1414"));
            CHECK(pack.mentions(xml));
            CHECK_FALSE(fs::exists(files.recording));
        }
        for (const auto &entry : fs::directory_iterator(files.directory)) {
            CHECK(entry.is_regular_file());
        }
    }
    SECTION("An invalid identity fails at encode time and identifies the second input") {
        const auto bad = (files.directory / "bad.json").string();
        std::ofstream(bad) << R"({"":{"Hits":{"H":[]}}})";
        const auto pack =
            runCaptured({"events", "pack", "-i", files.input, "-i", bad, "-o", files.recording});
        CHECK(pack.code != 0);
        CHECK(pack.mentions("NH1411"));
        CHECK(pack.mentions(bad));
        CHECK_FALSE(fs::exists(files.recording));
    }
    SECTION("Energy overrides require Phoenix for every input") {
        for (const auto *scale : {"1", "0.001"}) {
            CHECK(runCaptured({"events", "pack", "-i", xml, "-o", files.recording, "--event-format",
                               "jivexml", "--event-energy-scale", scale})
                      .code != 0);
            CHECK(runCaptured({"events", "pack", "-i", files.input, "-i", xml, "-o",
                               files.recording, "--event-energy-scale", scale})
                      .code != 0);
            CHECK_FALSE(fs::exists(files.recording));
        }
    }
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
