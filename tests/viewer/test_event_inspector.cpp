#include <viewer/event_inspector.hpp>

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
    const auto fields = inspectEvent(data, {1, 0});
    CHECK(field(fields, "State 0 direction") == "(0, 0.6, 0.8)");
    CHECK(field(fields, "State 0 momentum").empty());
    CHECK(field(fields, "State 0 time") == "2.5 ns");
    CHECK(field(fields, "State 0 hit") == "Pixels[0]");
    CHECK(field(inspectEvent(data, {2, 0}), "Track links") == "1");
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
