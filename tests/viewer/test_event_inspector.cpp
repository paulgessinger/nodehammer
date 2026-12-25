#include <viewer/event_inspector.hpp>

#include <nodehammer/edm4hep_json.hpp>
#include <nodehammer/event_builder.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <string_view>

using namespace nodehammer;
using namespace nodehammer::viewer;

namespace {
std::string field(const EventFields &fields, std::string_view name) {
    const auto it = std::ranges::find(fields, name, &EventFields::value_type::first);
    return it == fields.end() ? "" : it->second;
}
} // namespace

TEST_CASE("Event inspector uses source rows across collections and skipped instances") {
    EventBuilder event{"example"};
    event.hits("A").add({.position = Vec3{}});
    const auto hits = event.hits("B");
    hits.add({.element = DetectorElementKey{"P", 1}});
    const EventValue labels{EventValue::Array{EventValue{"a"}, EventValue{true}}};
    const EventValue vendor{EventAttributes{{"labels", labels}}};
    hits.add({.position = Vec3{10, 20, 30},
              .element = DetectorElementKey{"P", 18446744073709551615ULL},
              .channelId = "00042",
              .time = 0.,
              .attributes = {{"vendor", vendor}}});
    const auto data = prepareEvent(event.finish(), {.world_scale = 0.1f});
    const auto &instance = data.layers.at(1).batches.at(0).instances.at(0);
    REQUIRE(instance.row == 1);
    const auto fields = inspectEvent(data, {1, instance.row});
    CHECK(field(fields, "Element") == "P[18446744073709551615]");
    CHECK(field(fields, "Channel ID") == "00042");
    CHECK(field(fields, "Position") == "(10, 20, 30) mm");
    CHECK(field(fields, "Time") == "0 ns");
    CHECK(field(fields, "vendor") == "{labels=[a, true]}");
    CHECK(inspectEvent(data, {1, 2}).empty());
    CHECK(inspectEvent(data, {2, 0}).empty());
    CHECK(inspectEvent({}, {}).empty());
}

TEST_CASE("Event inspector keeps a direction-only state and linked hit") {
    EventBuilder event{"example"};
    const auto hit = event.hits("Pixels").add({.position = Vec3{}});
    const auto track = event.tracks("Tracks").add();
    track.addState(
        {.parameters = TrackParameters{.direction = Vec3{0, 3, 4}, .time = 2.5}, .hit = hit});
    event.vertices("Primary").add({}).addTrack(track);
    const auto data = prepareEvent(event.finish());
    const auto state = inspectTrackState(data, {1, 0}, 0);
    REQUIRE(state);
    CHECK(state->hit == EventSelection{0, 0});
    CHECK(field(state->fields, "Direction") == "(0, 0.6, 0.8)");
    CHECK(field(state->fields, "Momentum").empty());
    CHECK(field(state->fields, "Time") == "2.5 ns");
    CHECK(field(state->fields, "Hit") == "Pixels[0]");
    CHECK(field(inspectEvent(data, {2, 0}), "Track links") == "1");
}

TEST_CASE("Event inspector formats one requested state beyond the original preview") {
    EventBuilder event{"example"};
    event.hits("Pixels").add({.position = Vec3{}});
    const auto strips = event.hits("Strips");
    strips.add({.position = Vec3{}});
    const auto hit = strips.add({.position = Vec3{1, 2, 3}});
    const auto tracks = event.tracks("Tracks");
    const auto track = tracks.add();
    track.addState({.flags = {.measurement = true, .material = true}});
    for (int i = 0; i < 50; ++i) {
        track.addState({.flags = {.hole = true, .material = true}});
    }
    track.addState({.parameters = TrackParameters{.position = {2, 3, 4}, .momentum = Vec3{3, 4, 0}},
                    .flags = {.outlier = true},
                    .location = StateLocation::LastHit,
                    .hit = hit,
                    .element = DetectorElementKey{"sensor", 18446744073709551615ULL},
                    .attributes = {{"chi2", EventValue{2.25}}, {"fit", EventValue{"smoothed"}}}});
    tracks.add();
    const auto data = prepareEvent(event.finish(), {.world_scale = 0.1f});
    const EventSelection selected{2, 0};
    const auto fields = inspectEvent(data, selected);
    CHECK(field(fields, "States") == "52");
    CHECK(fields.size() == 2);
    const auto first = inspectTrackState(data, selected, 0);
    REQUIRE(first);
    CHECK(field(first->fields, "Flags") == "measurement, material");
    const auto hole = inspectTrackState(data, selected, 50);
    REQUIRE(hole);
    CHECK(field(hole->fields, "Flags") == "hole, material");
    CHECK_FALSE(hole->hit);
    CHECK(field(hole->fields, "Position").empty());
    const auto last = inspectTrackState(data, selected, 51);
    REQUIRE(last);
    CHECK(last->index == 51);
    CHECK(last->count == 52);
    CHECK(last->hit == EventSelection{1, 1});
    CHECK(field(last->fields, "Flags") == "outlier");
    CHECK(field(last->fields, "Location") == "Last hit");
    CHECK(field(last->fields, "Hit") == "Strips[1]");
    CHECK(field(last->fields, "Element") == "sensor[18446744073709551615]");
    CHECK(field(last->fields, "Position") == "(2, 3, 4) mm");
    CHECK(field(last->fields, "Momentum") == "(3, 4, 0) GeV/c");
    CHECK(field(last->fields, "chi2") == "2.25");
    CHECK(field(last->fields, "fit") == "smoothed");
    CHECK_FALSE(inspectTrackState(data, selected, 52));
    CHECK_FALSE(inspectTrackState(data, {0, 0}, 0));
    CHECK_FALSE(inspectTrackState(data, {2, 1}, 0));
    CHECK_FALSE(inspectTrackState(data, {2, 2}, 0));
    CHECK_FALSE(inspectTrackState({}, {}, 0));
}

TEST_CASE("Event inspector distinguishes an EDM4hep helix pivot from a fitted position") {
    const auto events = fromEdm4hepJson(R"({"e":{
        "T":{"collType":"edm4hep::TrackCollection","collID":3,"collection":[
            {"trackStates":[{"D0":2,"omega":-0.5,"location":4,"referencePoint":{"x":1,"y":2,"z":3},
                             "time":0,"covMatrix":[4,0,5]}]}]}
    }})");
    const auto state = inspectTrackState(prepareEvent(events.events.at(0)), {0, 0}, 0);
    REQUIRE(state);
    CHECK(field(state->fields, "Position").empty());
    CHECK(field(state->fields, "Flags").empty());
    CHECK(field(state->fields, "Reference point") == "(1, 2, 3) mm");
    CHECK(field(state->fields, "Location") == "Calorimeter");
    CHECK(field(state->fields, "d0") == "2 mm");
    CHECK(field(state->fields, "Omega") == "-0.5 1/mm");
    CHECK(field(state->fields, "Time") == "0 ns");
    CHECK(field(state->fields, "covMatrix") == "[4, 0, 5]");
}

TEST_CASE("Event inspector preserves signed cell energy and weighted cluster membership") {
    EventBuilder event{"example"};
    auto cells = event.caloCells("ECal");
    const auto cluster = event.caloClusters("Showers").add({.energy = 3., .position = Vec3{}});
    cluster.addCell(cells.add({.energy = -1.5, .position = Vec3{}, .time = 0.}), 0.);
    cluster.addCell(cells.add({.energy = 4., .position = Vec3{}}));
    const auto data = prepareEvent(event.finish());
    CHECK(field(inspectEvent(data, {0, 0}), "Energy") == "-1.5 GeV");
    const auto fields = inspectEvent(data, {1, 0});
    CHECK(field(fields, "Energy") == "3 GeV");
    CHECK(field(fields, "Cells") == "2");
    CHECK(field(fields, "Cell 0") == "ECal[0] (weight 0)");
    CHECK(field(fields, "Cell 1") == "ECal[1]");
}
