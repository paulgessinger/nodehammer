#include "event/event_data.hpp"
#include <nodehammer/phoenix_json.hpp>

#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
using namespace nodehammer;
using namespace nodehammer::detail;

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
    "CaloCells":{"cells":[{"energy":-500,"phi":0,"eta":1,"cellID":"0001"},
                          {"energy":0,"phi":0,"eta":2,"cellID":"unknown"},
                          {"energy":1,"phi":0,"eta":3,"cellID":"18446744073709551615"}]},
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
    check(result.events.size() == 2 && result.events.back().key() == "a/event", "event order");
    const auto &e = EventAccess::get(result.events.front());
    check(result.events.front().key() == "z/event" &&
              result.events.front().eventNumber() == "18446744073709551615" &&
              result.events.front().runNumber() == "00017",
          "header");
    check(e.hits.size() == 5 && e.hits.back().rows.empty(), "empty collection");
    check(std::get<EventPoint>(e.hits.front().rows.at(1).shape)[0] == 40, "point order");
    const auto &line = e.hits.at(1).rows.front();
    check(std::get<EventSegment>(line.shape).end[1] == 50 &&
              line.channelId.number() == 9007199254740993ULL && line.time == 2000,
          "line");
    check(std::get<EventBox>(e.hits.at(2).rows.front().shape).dimensions[2] == 30, "box");
    check(e.hits.at(3).rows.front().circular, "circular point");
    const auto &tracks = e.tracks.front().rows;
    check(tracks.front().dca == 20 && e.jets.front().rows.front().originX == 50,
          "track and jet length conversion");
    check(tracks.front().trajectory.size() == 2 && tracks.front().pt == 8, "sampled track");
    const auto &p = std::get<PhoenixTrackParameters>(tracks.at(1).reference);
    check(tracks.at(1).trajectory.empty() && p.qOverP == 1 && p.z0 == -20 && p.phi == 0,
          "source dparams");
    check(e.tracks.back().rows.front().trajectory.size() == 1 &&
              std::get<PhoenixTrackParameters>(e.tracks.back().rows.front().reference).qOverP == 0,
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
    const auto &cells = e.caloCells.front().rows;
    check(cells.front().energy == -0.5, "signed energy");
    const auto *padded = cells.front().cellId.text();
    const auto *label = cells.at(1).cellId.text();
    check(padded && *padded == "0001" && label && *label == "unknown" &&
              cells.at(2).cellId.number() == 18446744073709551615ULL,
          "textual and numeric cell IDs");
    const auto &plane = e.planarCaloCells.front();
    check(plane.normal[2] == -1 && plane.distance == 70 && plane.cells.front().cellSize == 5 &&
              plane.cells.front().cellId.number() == 9007199254740995ULL,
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
              encoded.find(R"("cellID":"18446744073709551615")") != std::string::npos &&
              encoded.find(R"("cellID":"9007199254740995")") != std::string::npos &&
              encoded.find(R"("channelID":"9007199254740993")") != std::string::npos,
          "quoted IDs");
    check(encoded.find(R"("labels":[true,null,"ok",-1,18446744073709551615])") !=
                  std::string::npos &&
              encoded.find(R"("color":"red")") != std::string::npos &&
              encoded.find(R"("label":"back")") != std::string::npos,
          "decorations");
    verify(fromPhoenixJson(encoded, result.units));
    verify(fromPhoenixJson(toPhoenixJson(result.events)));
    auto copy = result.events.front();
    check(toPhoenixJson(copy) == toPhoenixJson(result.events.front()), "shared event");
}

void decorations() {
    const auto collision = [](auto populate) {
        EventBuilder event{"event"};
        populate(event);
        rejects("NH1401", [&] { (void)toPhoenixJson(event.finish(), {1, 0.001, 1}); });
    };
    collision([](auto &event) {
        auto track = event.tracks("T").add();
        track.setTrajectory(std::array<Vec3, 2>{});
        track.setAttribute("pT", EventValue{2500.});
    });
    collision(
        [](auto &event) { event.vertices("V").add({.attributes = {{"x", EventValue{2.}}}}); });
    collision([](auto &event) {
        event.caloCells("C").add(
            {.direction = {.phi = 0, .eta = 0}, .attributes = {{"theta", EventValue{1.}}}});
    });
    collision([](auto &event) {
        event.muons("M").add({.attributes = {{"LinkedTracks", EventValue{EventValue::Array{}}}}});
    });
    for (const auto *key : {"Tracks", "runNumber", "event number"}) {
        collision([&](auto &event) { event.setAttributes({{key, EventValue{1.}}}); });
    }
    EventBuilder event{"allowed"};
    auto track = event.tracks("T").add();
    track.setTrajectory(std::array<Vec3, 2>{});
    track.setAttribute("type", EventValue{"Muon"});
    track.setAttribute("vendor", EventValue{EventAttributes{{"pT", EventValue{2500.}}}});
    const auto json = toPhoenixJson(event.finish());
    check(toPhoenixJson(fromPhoenixJson(json).events) == json, "nested and unrelated keys");
}

void nullMeasurements() {
    const auto result = fromPhoenixJson(R"({
        "e":{"Tracks":{"T":[{"pos":[[1,2,3],[4,5,6]],"chi2":null,"d0":0}]}},
        "next":{}
    })");
    const auto &track = EventAccess::get(result.events.front()).tracks.front().rows.front();
    check(result.events.size() == 2 && !track.chi2 && track.d0 == 0 && track.attributes.empty() &&
              result.diags.size() == 1 && result.diags.begin()->code == "NH1408" &&
              toPhoenixJson(result.events).find("chi2") == std::string::npos,
          "null optional number");
}

void invalidInputs() {
    for (
        const auto *text :
        {"{", "[]", "false", R"({"e":{},"e":{}})", R"({"e":{"Hits":{"h":[[1,2]]}}})",
         R"({"e":{"Tracks":{"x":[],"x":[]}}})", R"({"e":{"run number":18446744073709551616}})",
         R"({"e":{"event number":0,"eventNumber":1}})",
         R"({"e":{"Vertices":{"V":[{"pos":[1,2,3],"x":0}]}}})",
         R"({"e":{"PlanarCaloCells":{"P":{"plane":[0,0,0,1],"cells":[]}}}})",
         R"({"e":{"Jets":{"J":[{"phi":null,"eta":0}]}}})", R"({"e":{"Tracks":{"t":[{}]}}})",
         R"({"e":{"eventNumber":1.25}})", R"({"e":{"Hits":{"h":[{"type":"Line","pos":[1,2,3]}]}}})",
         R"({"e":{"Vertices":{"v":[{"pos":[0,1,2],"linkedTrackCollection":"A","linkedTracks":[-1]}]}}})",
         R"({"e":{"Muons":{"m":[{"LinkedTracks":["bad:1.5"]}]}}})"}) {
        rejects("NH1400", [&] { (void)fromPhoenixJson(text); });
    }
    rejects("NH1400", [] { (void)fromPhoenixJson("{}", {0, 1, 1}); });
    auto result = fromPhoenixJson(fixture);
    result.events.back() = result.events.front();
    rejects("NH1401", [&] { (void)toPhoenixJson(result.events); });
    rejects("NH1401", [] { (void)toPhoenixJson(EventScene{}); });
    const auto rejectsHit = [](HitInput input) {
        EventBuilder builder("event");
        builder.hits("test").add(std::move(input));
        rejects("NH1401", [&] { (void)toPhoenixJson(builder.finish()); });
    };
    rejectsHit({.position = Vec3{}, .attributes = {{"pos", EventValue{nullptr}}}});
    rejectsHit({.position = Vec3{},
                .attributes = {{"bad", EventValue{std::numeric_limits<double>::infinity()}}}});
    rejectsHit({.position = Vec3{}, .attributes = {{"type", EventValue{"Pixel"}}}});
    rejectsHit({.position = Vec3{}, .attributes = {{"type", EventValue{"CircularPoint"}}}});
    rejectsHit({.element = DetectorElementKey{"pixel", 0}});
}
} // namespace

int main() {
    try {
        roundTrip();
        decorations();
        nullMeasurements();
        invalidInputs();
    } catch (const nodehammer::Error &e) {
        std::cerr << e.code() << " at " << e.context() << ": " << e.what() << '\n';
        return 1;
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
