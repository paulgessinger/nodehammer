#ifdef CONSUMER_MINIMAL_HEADERS
#if __has_include(<nodehammer/io.hpp>) || __has_include(<nodehammer/config.hpp>) || __has_include(<nodehammer/render_scene.hpp>)
#error "The connector source target exposed full-library headers"
#endif
#endif
#include <nodehammer/edm4hep_json.hpp>
#include <nodehammer/event_builder.hpp>
#include <nodehammer/event_io.hpp>
#include <nodehammer/event_recording.hpp>
#include <nodehammer/nhb.hpp>
#include <nodehammer/phoenix_json.hpp>
#include <nodehammer/version.hpp>

#include <array>
#include <filesystem>
#include <iostream>
#include <random>

#ifdef CONSUMER_WITH_TGEO
#include <TGeoManager.h>
#include <TGeoMaterial.h>
#include <TGeoMedium.h>
#include <TGeoVolume.h>
#include <nodehammer/tgeo.hpp>
#endif

#ifdef CONSUMER_WITH_GEOMODEL
bool checkGeoModel();
#endif

namespace {
bool checkRecording(const nodehammer::EventScene &first, const nodehammer::EventScene &second) {
    namespace fs = std::filesystem;
    const auto dir =
        fs::temp_directory_path() / ("nh-consumer-" + std::to_string(std::random_device{}()));
    if (!fs::create_directory(dir)) {
        return false;
    }
    struct Cleanup {
        const fs::path &directory;
        ~Cleanup() {
            std::error_code ec;
            fs::remove_all(directory, ec);
        }
    } cleanup{dir};
    const auto path = dir / "events.nhe";
    nodehammer::EventRecordingWriter writer(path);
    writer.append(first);
    writer.append(second);
    writer.finish();
    const nodehammer::EventRecording recording(path);
    return recording.index().size() == 2 && recording.index().back().eventNumber == "007" &&
           nodehammer::toPhoenixJson(recording.read(1)) == nodehammer::toPhoenixJson(second) &&
           recording.read(0).key() == first.key();
}
} // namespace

int main() {
    const auto jive =
        nodehammer::fromEventData(R"(<Event runNumber="10" eventNumber="20"/>)", "jivexml");
    if (nodehammer::eventReadFormats().empty() || jive.events.at(0).key() != "10/20") {
        std::cerr << "Event registry failed\n";
        return 1;
    }
    const auto edm = nodehammer::fromEdm4hepJson(R"({"Event 0":{"ECAL":{
        "collID":17,"collType":"edm4hep::CalorimeterHitCollection",
        "collection":[{"cellID":9007199254740993,"energy":1.5,"position":{"x":1,"y":2,"z":3}}]
    }}})");
    if (edm.events.at(0).key() != "Event 0" || edm.events.at(0).runNumber()) {
        std::cerr << "EDM4hep import failed\n";
        return 1;
    }
    nodehammer::EventBuilder event{"example", {.eventNumber = "007"}};
    event.hits("Pixels").add(
        {.position = nodehammer::Vec3{1, 2, 3}, .channelId = "9007199254740993"});
    auto track = event.tracks("Fitted").add({.charge = 1});
    const std::array<nodehammer::Vec3, 2> path{{{1, 2, 3}, {4, 5, 6}}};
    track.setTrajectory(path);
    event.vertices("Primary").add({.position = {1, 2, 3}}).addTrack(track);
    const auto scene = event.finish();
    if (!checkRecording(edm.events.front(), scene)) {
        std::cerr << "NHE recording round trip failed\n";
        return 1;
    }
    const auto json = nodehammer::toPhoenixJson(scene);
    const auto decoded = nodehammer::fromPhoenixJson(json);
    if (decoded.events.size() != 1 || decoded.events.front().eventNumber() != "007" ||
        json.find("9007199254740993") == std::string::npos ||
        nodehammer::toPhoenixJson(decoded.events) != json) {
        std::cerr << "Phoenix event round trip failed\n";
        return 1;
    }
    if (nodehammer::version() != nodehammer::VERSION) {
        std::cerr << "version mismatch: headers=" << nodehammer::VERSION
                  << ", library=" << nodehammer::version() << '\n';
        return 1;
    }
#ifdef CONSUMER_WITH_GEOMODEL
    if (!checkGeoModel()) {
        std::cerr << "GeoModel live conversion or NHB round trip failed\n";
        return 1;
    }
#endif
#ifdef CONSUMER_WITH_TGEO
    TGeoManager manager("consumer", "existing experiment geometry");
    auto *material = new TGeoMaterial("vacuum", 0, 0, 0);
    auto *medium = new TGeoMedium("vacuum", 1, material);
    auto *world = manager.MakeBox("world", medium, 100, 100, 100);
    manager.SetTopVolume(world);
    manager.CloseGeometry();
    const auto result = nodehammer::fromTGeo(manager);
    return result.diags.hasErrors() || result.scene.nodeCount() != 1 ||
                   nodehammer::toNhb(result.scene).empty()
               ? 1
               : 0;
#else
    try {
        (void)nodehammer::toNhb(nodehammer::SemanticScene{});
    } catch (const nodehammer::Error &) {
        return 0;
    }
    std::cerr << "toNhb accepted an invalid SemanticScene instead of throwing Error\n";
    return 1;
#endif
}
