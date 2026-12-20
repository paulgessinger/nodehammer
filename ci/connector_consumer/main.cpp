#ifdef CONSUMER_MINIMAL_HEADERS
#if __has_include(<nodehammer/io.hpp>) || __has_include(<nodehammer/config.hpp>) || __has_include(<nodehammer/render_scene.hpp>)
#error "The connector source target exposed full-library headers"
#endif
#endif
#include <nodehammer/edm4hep_json.hpp>
#include <nodehammer/nhb.hpp>
#include <nodehammer/phoenix_json.hpp>
#include <nodehammer/version.hpp>

#include <iostream>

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

int main() {
    const auto edm = nodehammer::fromEdm4hepJson(R"({"Event 0":{"ECAL":{
        "collID":17,"collType":"edm4hep::CalorimeterHitCollection",
        "collection":[{"cellID":9007199254740993,"energy":1.5,"position":{"x":1,"y":2,"z":3}}]
    }}})");
    if (edm.events.at(0).caloCells.at(0).rows.at(0).cellId != "9007199254740993") {
        std::cerr << "EDM4hep cell ID lost precision\n";
        return 1;
    }
    nodehammer::EventScene event;
    event.key = "example";
    event.hits.push_back({"Pixels", {}});
    nodehammer::EventHit hit;
    hit.shape = nodehammer::EventPoint{1, 2, 3};
    const auto ref = event.hits.front().append(hit);
    const auto decoded = nodehammer::fromPhoenixJson(nodehammer::toPhoenixJson(event));
    if (decoded.events.size() != 1 || !nodehammer::resolve(decoded.events.front().hits, ref)) {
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
