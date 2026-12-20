#include <nodehammer/phoenix_json.hpp>

#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
using namespace nodehammer;

constexpr std::string_view fixture = R"({
  "z/event": {
    "event number":18446744073709551615, "runNumber":"00017",
    "vendor":{"labels":[true,null,"ok",-1,18446744073709551615]},
    "Vertices":{"primary":[
      {"x":0,"y":1,"z":2,"linkedTrackCollection":["T:1","T2"],"linkedTracks":[[1,0],[]]},
      {"pos":[0,0,0],"linkedTrackCollection":"T:1","linkedTracks":[]},
      {"pos":[0,0,0]}
    ]},
    "Muons":{"M":[{"LinkedTracks":["T:1:1","omitted:3"],"LinkedClusters":[]}]},
    "Electrons":{"E":[{"LinkedClusters":["tower:0"],"pt":2500}]},
    "Photons":{"P":[{"energy":500,"eta":0.1,"phi":1.2}]},
    "Tracks":{
      "T:1":[{"pos":[[0,0,0],[1,2,3]],"pT":8000,"linewidth":2,"dca":2},
             {"dparams":[1,-2,0,1,0.001],"charge":1,"mom":1000}],
      "T2":[{"pos":[[3,4,5]],"dparams":[0,0,0,0,0]}]
    },
    "Hits":{
      "pixel":[[1,2,3],[4,5,6]],
      "strips":[{"type":"Line","pos":[1,2,3,4,5,6],"channelID":9007199254740993,"time":2},
                {"pos":[4,5,6,1,2,3]}],
      "boxes":[{"type":"Box","pos":[0,0,0,1,2,3],"id":18446744073709551615}],
      "dots":[{"type":"CircularPoint","pos":[1,2,3],"color":"red","size":5}],
      "empty":[]
    },
    "CaloClusters":{"tower":[{"energy":1234,"phi":1,"eta":2,"theta":0,"side":3,"radius":4,"opacity":0.7}]},
    "CaloCells":{"cells":[{"energy":-500,"phi":0,"eta":1,"cellID":"0001"}]},
    "PlanarCaloCells":{"endcap":{"plane":[0,0,-1,7],"label":"back",
      "cells":[{"pos":[1,2],"cellSize":0.5,"energy":1000,"cellID":9007199254740995}]}},
    "IrregularCaloCells":{"barrel":[{"layer":3,"color":[0,128,255],"opacity":1,
      "vtx":[0,0,0,1,0,0,1,1,0,0,1,0,0,0,1,1,0,1,1,1,1,0,1,1]}]},
    "Jets":{"J":[{"eta":1,"phi":2,"et":1200,"origin_X":5}]},
    "MissingEnergy":{"MET":[{"etx":-1000,"ety":500}]}
  },
  "a/event":{"Hits":{"pixel":[[9,8,7]]}}
})";

void check(bool condition, const char *message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

template <class F> void rejects(std::string_view code, F action) {
    try {
        action();
    } catch (const Error &e) {
        check(e.code() == code, "wrong error code");
        return;
    }
    throw std::runtime_error("invalid event accepted");
}

void verify(const PhoenixResult &result) {
    check(result.events.size() == 2 && result.events.back().key == "a/event", "event order");
    const auto &e = result.events.front();
    check(e.key == "z/event" && e.eventNumber == "18446744073709551615" && e.runNumber == "00017",
          "header");
    check(e.hits.size() == 5 && e.hits.back().rows.empty(), "empty collection");
    check(std::get<EventPoint>(e.hits.front().rows.at(1).shape)[0] == 40, "point order");
    const auto &line = e.hits.at(1).rows.front();
    check(std::get<EventSegment>(line.shape).end[1] == 50 && line.channelId == "9007199254740993" &&
              line.time == 2000,
          "line");
    check(std::get<EventBox>(e.hits.at(2).rows.front().shape).dimensions[2] == 30, "box");
    check(e.hits.at(3).rows.front().circular, "circular point");
    const auto &tracks = e.tracks.front().rows;
    check(tracks.front().dca == 20 && e.jets.front().rows.front().originX == 50,
          "track and jet length conversion");
    check(tracks.front().samples.size() == 2 && tracks.front().pt == 8, "sampled track");
    const auto &p = tracks.at(1).perigee.value();
    check(tracks.at(1).samples.empty() && p.qOverP == 1 && p.z0 == -20 && p.phi == 0, "perigee");
    check(e.tracks.back().rows.front().samples.size() == 1 &&
              e.tracks.back().rows.front().perigee->qOverP == 0,
          "both track representations");
    const auto &vertices = e.vertices.front().rows;
    check(vertices.front().position[2] == 20 && vertices.front().tracks->size() == 2 &&
              vertices.front().tracks->front().rows.front() == 1 &&
              vertices.front().tracks->back().rows.empty(),
          "vertex groups");
    check(vertices.at(1).tracks->front().rows.empty() && !vertices.back().tracks,
          "absent vs empty");
    const auto &m = e.muons.front().rows.front();
    check(resolve(e.tracks, m.tracks->front()) == &tracks.at(1) &&
              !resolve(e.tracks, m.tracks->back()) && m.clusters->empty(),
          "compound links");
    check(result.diags.size() == 3 && result.diags.items().back().code == "NH1403" &&
              !result.diags.hasErrors(),
          "unresolved link and short track diagnostics");
    const auto &c = e.caloClusters.front().rows.front();
    check(c.direction.theta == 0 && c.direction.eta == 2 && c.display.radius == 40 &&
              c.energy == 1.234,
          "cluster");
    check(e.caloCells.front().rows.front().energy == -0.5, "signed energy");
    const auto &plane = e.planarCaloCells.front();
    check(plane.normal[2] == -1 && plane.distance == 70 && plane.cells.front().cellSize == 5 &&
              plane.cells.front().cellId == "9007199254740995",
          "plane");
    check(e.irregularCaloCells.front().rows.front().corners.back()[2] == 10, "corners");
    check(e.jets.front().rows.front().et == 1.2 && e.missingEnergy.front().rows.front().etx == -1,
          "jet and MET");
    check(e.electrons.front().rows.front().pt == 2.5 &&
              e.photons.front().rows.front().energy == 0.5,
          "particles");
}

void roundTrip() {
    auto result = fromPhoenixJson(fixture, {10, 0.001, 1000});
    verify(result);
    auto encoded = toPhoenixJson(result.events, result.units);
    check(encoded.find(R"("id":"18446744073709551615")") != std::string::npos &&
              encoded.find(R"("channelID":"9007199254740993")") != std::string::npos,
          "quoted IDs");
    check(encoded.find(R"("labels":[true,null,"ok",-1,18446744073709551615])") !=
                  std::string::npos &&
              encoded.find(R"("color":"red")") != std::string::npos &&
              encoded.find(R"("label":"back")") != std::string::npos,
          "decorations");
    verify(fromPhoenixJson(encoded, result.units));
    verify(fromPhoenixJson(toPhoenixJson(result.events)));
    auto &event = result.events.front();
    event.tracks.front().rows.front().samples.front()[0] = 42;
    auto edited = fromPhoenixJson(toPhoenixJson(event));
    check(edited.events.front().tracks.front().rows.front().samples.front()[0] == 42,
          "edited payload");
}

void constructEvent() {
    EventScene event;
    event.key = "detector/\"test\"";
    EventCollection<EventTrack> tracks{"Fitted", {}};
    EventTrack track;
    track.samples = {{1, 2, 3}, {4, 5, 6}};
    track.attributes.emplace_back("color", EventValue{"red"});
    EventVertex vertex;
    const auto link = tracks.append(track);
    vertex.addTrack(link);
    vertex.addTrack(tracks.append(track));
    event.tracks.push_back(std::move(tracks));
    event.vertices.push_back({"Primary", {vertex}});
    const auto result = fromPhoenixJson(toPhoenixJson(event));
    const auto &scene = result.events.front();
    const auto &group = scene.vertices.front().rows.front().tracks->front();
    check(scene.key == event.key && group.collection == "Fitted" &&
              group.rows == std::vector<std::size_t>{0, 1},
          "SDK construction");
    const auto *restored = resolve(scene.tracks, link);
    check(restored && std::get<std::string>(restored->attributes.front().second.value) == "red",
          "typed reference after append and round trip");
}

void invalidInputs() {
    for (
        const auto *text :
        {"{", "[]", "false", R"({"e":{},"e":{}})", R"({"e":{"Hits":{"h":[[1,2]]}}})",
         R"({"e":{"Tracks":{"x":[],"x":[]}}})", R"({"e":{"run number":18446744073709551616}})",
         R"({"e":{"Tracks":{"t":[{}]}}})", R"({"e":{"eventNumber":1.25}})",
         R"({"e":{"Hits":{"h":[{"type":"Line","pos":[1,2,3]}]}}})",
         R"({"e":{"Vertices":{"v":[{"pos":[0,1,2],"linkedTrackCollection":"A","linkedTracks":[-1]}]}}})",
         R"({"e":{"Muons":{"m":[{"LinkedTracks":["bad:1.5"]}]}}})"}) {
        rejects("NH1400", [&] { (void)fromPhoenixJson(text); });
    }
    rejects("NH1400", [] { (void)fromPhoenixJson("{}", {0, 1, 1}); });
    auto result = fromPhoenixJson(fixture);
    auto &e = result.events.front();
    result.events.back().key = e.key;
    rejects("NH1401", [&] { (void)toPhoenixJson(result.events); });
    e.hits.back().name = e.hits.front().name;
    rejects("NH1401", [&] { (void)toPhoenixJson(e); });
    e.hits.back().name = "empty";
    auto &hit = e.hits.front().rows.front();
    hit.attributes.emplace_back("pos", EventValue{nullptr});
    rejects("NH1401", [&] { (void)toPhoenixJson(e); });
    hit.attributes.clear();
    hit.shape = EventPoint{0, 1, std::numeric_limits<double>::infinity()};
    rejects("NH1401", [&] { (void)toPhoenixJson(e); });
    hit.shape = std::monostate{};
    hit.element = DetectorElementKey{"pixel", 0};
    rejects("NH1401", [&] { (void)toPhoenixJson(e); });
}
} // namespace

int main() {
    try {
        constructEvent();
        roundTrip();
        invalidInputs();
    } catch (const nodehammer::Error &e) {
        std::cerr << e.code() << " at " << e.context() << ": " << e.what() << '\n';
        return 1;
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
