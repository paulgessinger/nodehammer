#include "event/event_data.hpp"
#include <iostream>
#include <nodehammer/event_io.hpp>
#include <nodehammer/event_record.hpp>
#include <nodehammer/phoenix_json.hpp>
#include <stdexcept>
#include <string>

namespace {
using namespace nodehammer;
using namespace nodehammer::detail;
void check(bool valid, const char *reason) {
    if (!valid) {
        throw std::runtime_error(reason);
    }
}

constexpr auto sample = R"(<?xml version="1.0"?>
<!DOCTYPE Event SYSTEM "missing.dtd">
<Event runNumber="003" eventNumber="18446744073709551615" version="test">
<RVx count="1"><x>0</x><y>0</y><z>2</z><numTracks>1</numTracks>
<sgkey>Cosmics</sgkey><tracks>1</tracks></RVx>
<Track count="2" storeGateKey="Cosmics">
<numPolyline>2 1</numPolyline><polylineX multiple="1.5">1 2 3</polylineX>
<polylineY>0 0 0</polylineY><polylineZ>1e1 0 -3</polylineZ>
<pt>-8 9999</pt><d0>0.1 0</d0></Track>
<S3D count="1"><x>1</x><y>2</y><z>3</z></S3D>
<STC count="1"><x0>1</x0><y0>2</y0><z0>3</z0>
<x1>4</x1><y1>5</y1><z1>6</z1><id>9007199254740993</id></STC>
<RVx count="1"><x>0</x><y>0</y><z>2</z><numTracks>1</numTracks></RVx>
<TRT count="5"/></Event>)";

void testAssociations() {
    auto result = fromJiveXml(R"(<Event>
        <Track count="3"><pt>1 2 3</pt><numHits>4 1 0</numHits>
        <hits>7 8 0 -1 9</hits></Track>
        <Track count="2" storeGateKey="Bad"><pt>4 5</pt>
        <numHits>1 2</numHits><hits>8 9</hits></Track>
        <S3D count="4"><x>1 2 3 4</x><y>0 0 0 0</y><z>0 0 0 0</z>
        <id>7 8 7 9</id></S3D></Event>)");
    const auto &data = EventAccess::get(result.events.front());
    const auto &rows = data.tracks.at(0).rows;
    check(rows.at(0).hits.value().size() == 1 && rows.at(0).hits->front().row == 1,
          "only unambiguous hits");
    check(rows.at(1).hits.value().front().row == 3 && rows.at(2).hits.value().empty(),
          "ragged association offsets");
    const auto &bad = data.tracks.at(1).rows;
    check(!bad.at(0).hits && !bad.at(1).hits, "do not shift malformed links");
    int missing = 0;
    for (const auto &d : result.diags) {
        missing += d.code == "NH1403";
    }
    check(missing == 2, "association diagnostics");
}

void test() {
    testAssociations();
    for (auto fields : {"<sgkey>T</sgkey><numTracks>1 0</numTracks>",
                        "<sgkey>T T</sgkey><numTracks>1</numTracks>",
                        "<sgkey>T T</sgkey><numTracks>bad 0</numTracks>"}) {
        auto event =
            fromJiveXml(std::string{R"(<Event><RVx count="2">
          <x>1 2</x><y>3 4</y><z>5 6</z><tracks>0</tracks>)"} +
                        fields + R"(</RVx><S3D count="1"><x>0</x><y>0</y><z>1</z></S3D></Event>)");
        const auto &kept = EventAccess::get(event.events.at(0));
        const auto &vertices = kept.vertices.at(0).rows;
        check(vertices.size() == 2 && !vertices.at(0).tracks && !vertices.at(1).tracks &&
                  vertices.at(1).position.at(2) == 60 && kept.hits.at(0).rows.size() == 1,
              "bad links must not discard vertices or hits");
        check(event.diags.size() == 1 && event.diags.begin()->code == "NH1403",
              "bad links diagnostic");
    }
    auto trt = fromJiveXml(R"(<Event>
        <Track count="1"><pt>1</pt><numHits>3</numHits><hits>9 8 7</hits></Track>
        <TRT count="3"><phi>0 0 0</phi><rhoz>-281 280 61</rhoz>
        <sub>0 3 1</sub><driftR>0.15 0 0.15</driftR><id>7 8 9</id></TRT></Event>)");
    const auto replay = decodeEventRecord(encodeEventRecord(trt.events.front()));
    const auto &record = EventAccess::get(replay);
    const auto &circles = record.hits.at(0).rows;
    const auto &far = std::get<EventDriftCircle>(circles.at(0).shape);
    const auto &near = std::get<EventDriftCircle>(circles.at(1).shape);
    check(far.center == Vec3{700, 0, -2810} && far.axis == Vec3{1, 0, 0} && far.radius == 1.5,
          "far endcap wire");
    check(near.center == Vec3{810, 0, 2800} && near.radius == 0, "near endcap wire");
    const auto &barrel = record.hits.at(1).rows.at(0);
    const auto &wire = std::get<EventDriftCircle>(barrel.shape);
    check(wire.center == Vec3{610, 0, 0} && wire.axis == Vec3{0, 0, 1} && wire.radius == 1.5,
          "barrel wire");
    const auto &links = record.tracks.at(0).rows.at(0).hits.value();
    check(links.size() == 3 && resolve(record.hits, links.at(0)) == &barrel &&
              resolve(record.hits, links.at(1)) == &circles.at(1) &&
              resolve(record.hits, links.at(2)) == &circles.at(0),
          "NHE drift-circle links across projected collections");
    auto result = fromEventData(sample, "jivexml");
    check(result.events.size() == 1, "one event");
    auto &scene = result.events.front();
    check(scene.key() == "003/18446744073709551615", "identity");
    auto &data = EventAccess::get(scene);
    auto &rows = data.tracks.at(0).rows;
    check(rows.size() == 2 && rows.front().trajectory.size() == 2 &&
              rows.back().trajectory.size() == 1,
          "ragged paths");
    check(rows.front().trajectory.front().at(2) == 100 &&
              rows.back().trajectory.front().at(0) == 30,
          "units");
    check(rows.front().pt == 8 && rows.front().charge == -1 && rows.front().d0 == 1 &&
              !rows.back().pt,
          "parameters");
    check(std::get<EventPoint>(data.hits.at(0).rows.at(0).shape).at(1) == 20, "point");
    auto &strip = data.hits.at(1).rows.at(0);
    check(std::get<EventSegment>(strip.shape).end.at(2) == 60 &&
              strip.channelId == "9007199254740993",
          "strip");
    check(data.vertices.at(0).rows.at(0).tracks.value().at(0).rows.at(0) == 1,
          "forward track link");
    check(data.vertices.at(0).rows.at(0).position.at(2) == 20, "vertex");
    bool skipped = false;
    for (const auto &d : result.diags) {
        skipped |= d.code == "NH1415";
    }
    check(skipped, "unsupported collection");
    check(fromEventData(toPhoenixJson(scene), "phoenix").events.front().key() == scene.key(),
          "conversion");
    for (
        auto invalid :
        {"<Event>", "<xml/>", "<Event/><Event/>",
         R"(<Event><S3D count="1"><x>nan</x><y>1</y><z>1</z></S3D></Event>)",
         R"(<Event><Track count="1"><numPolyline>2</numPolyline><polylineX>1</polylineX></Track></Event>)",
         R"(<Event><S3D count="0"><x>1</x></S3D></Event>)",
         R"(<Event><Track count="-1"/></Event>)"}) {
        try {
            (void)fromJiveXml(invalid);
            check(false, "accepted invalid data");
        } catch (const Error &e) {
            check(e.code() == "NH1414", "diagnostic");
        }
    }
}
} // namespace
int main() {
    try {
        test();
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
