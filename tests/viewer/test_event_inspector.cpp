#include <viewer/event_inspector.hpp>
#include <viewer/event_xray.hpp>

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

TEST_CASE("Missing ET reports its transverse magnitude and a defined azimuth only") {
    EventBuilder event{"missing"};
    auto met = event.missingEnergy("MET");
    met.add({.etx = 0., .ety = -50.});
    met.add({});
    const auto data = prepareEvent(event.finish());
    const auto fields = inspectEvent(data, {0, 0});
    CHECK(field(fields, "ET y") == "-50 GeV");
    CHECK(field(fields, "Missing ET") == "50 GeV");
    CHECK(field(fields, "Phi") == "-1.5708 rad");
    CHECK(field(fields, "Display") == "Transverse vector from the origin");
    CHECK(field(inspectEvent(data, {0, 1}), "Phi").empty());
    CHECK(field(inspectEvent(data, {0, 1}), "Display").empty());
}

TEST_CASE("Only particle rows with both angles get a direction marker description") {
    EventBuilder event{"directions"};
    auto muons = event.muons("M");
    muons.add({.eta = 0., .phi = 0.});
    muons.add({.eta = 0.});
    const auto data = prepareEvent(event.finish());
    CHECK(field(inspectEvent(data, {0, 0}), "Display") ==
          "Direction only, on the nominal detector surface");
    CHECK(field(inspectEvent(data, {0, 1}), "Display").empty());
}

TEST_CASE("Event X-ray never expands collection visibility") {
    using enum EventVisibility;
    CHECK(Config{}.event_xray == EventXray::Off);
    for (const auto visibility : {All, Selected, Hidden}) {
        CHECK(occludedVisibility(EventXray::Off, visibility) == Hidden);
        CHECK(occludedVisibility(EventXray::All, visibility) == visibility);
    }
    CHECK(occludedVisibility(EventXray::Selected, All) == Selected);
    CHECK(occludedVisibility(EventXray::Selected, Selected) == Selected);
    CHECK(occludedVisibility(EventXray::Selected, Hidden) == Hidden);
}

TEST_CASE("Selected X-ray follows track and cluster links without revealing unrelated rows") {
    EventBuilder event{"linked"};
    const auto hits = event.hits("Pixels");
    const auto first = hits.add({.position = Vec3{}});
    hits.add({.position = Vec3{1, 0, 0}});
    const auto last = hits.add({.position = Vec3{2, 0, 0}});
    const auto track = event.tracks("Fitted").add();
    track.addHit(first);
    track.addState({.flags = {.measurement = true}, .hit = first});
    track.addState({.flags = {.measurement = true}, .hit = last});
    const auto cells = event.caloCells("Cells");
    cells.add({.energy = 3., .position = Vec3{0, 1, 0}});
    const auto cell = cells.add({.energy = -2., .position = Vec3{0, 2, 0}});
    event.caloClusters("Clusters").add({.energy = 5.}).addCell(cell);
    auto data = prepareEvent(event.finish());
    const auto hitRows = [&](EventXray mode) {
        const auto &batch = data.layers.at(0).batches.at(0);
        const auto visibility = occludedVisibility(mode, data.batchStyle(0, batch).visibility);
        const auto selected = selectedEventRows(data, true);
        std::vector<std::size_t> rows;
        visitEventRanges(batch, 0, visibility, selected, [&](std::size_t start, std::size_t count) {
            for (std::size_t i = start; i < start + count; ++i) {
                rows.push_back(batch.instances.at(i).row);
            }
        });
        return rows;
    };
    CHECK(hitRows(EventXray::Selected).empty());
    data.selection = EventSelection{1, 0};
    CHECK(hitRows(EventXray::Off).empty());
    CHECK(hitRows(EventXray::Selected) == std::vector<std::size_t>{0, 2});
    CHECK(hitRows(EventXray::All) == std::vector<std::size_t>{0, 1, 2});
    data.style.hits = EventVisibility::Selected;
    CHECK(hitRows(EventXray::All) == std::vector<std::size_t>{0, 2});
    data.style.hits = EventVisibility::Hidden;
    CHECK(hitRows(EventXray::Selected).empty());
    data.style.hits = EventVisibility::All;
    data.style.hit_opacity = 0.f;
    CHECK(hitRows(EventXray::All).empty());
    data.selection = EventSelection{3, 0};
    CHECK(selectedEventRows(data) == EventRows{{3, 0}});
    CHECK(selectedEventRows(data, true) == EventRows{{2, 1}, {3, 0}});
}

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

TEST_CASE("Selected event ranges merge adjacent instances and skip unselected gaps") {
    EventBatch batch;
    for (const auto row : {0u, 1u, 1u, 2u, 4u, 5u, 8u, 9u}) {
        batch.instances.push_back({.row = row});
    }
    // Row 3 has no instance here. Row 5 is selected only on a different layer.
    const EventRows selected{{0, 0}, {1, 1}, {1, 2}, {1, 3}, {1, 4}, {1, 8}, {1, 9}, {2, 5}};
    using Range = std::pair<std::size_t, std::size_t>;
    std::vector<Range> ranges;
    visitEventRanges(
        batch, 1, EventVisibility::Selected, selected,
        [&](std::size_t first, std::size_t count) { ranges.emplace_back(first, count); });
    CHECK(ranges == std::vector<Range>{{1, 4}, {6, 2}});
}
