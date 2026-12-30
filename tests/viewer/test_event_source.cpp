#include <viewer/event_drop.hpp>
#include <viewer/event_file.hpp>
#include <viewer/event_render_data.hpp>
#include <viewer/event_source.hpp>

#include "event/event_data.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

using namespace nodehammer;
using namespace nodehammer::viewer;
using Catch::Approx;

#ifndef __EMSCRIPTEN__
TEST_CASE("A native mixed drop opens one project before its recording choices", "[event]") {
    std::vector<std::filesystem::path> paths{"one.nhe", "two.json", "DETECTOR.NHPROJ", "three.xml"};
    REQUIRE(orderProjectDrop(paths));
    CHECK(paths == std::vector<std::filesystem::path>{"DETECTOR.NHPROJ", "one.nhe", "two.json",
                                                      "three.xml"});
    CHECK(isProjectArchive(paths.front().string()));
    paths.push_back("other.nhproj");
    CHECK_FALSE(orderProjectDrop(paths));
    paths = {"scene.toml", "detector.nhb", "run.nhe"};
    CHECK(orderProjectDrop(paths));
    CHECK(paths.front() == "scene.toml");
}
#endif

TEST_CASE("Opening an archive in the same drop keeps the recording decision private", "[event]") {
    EventDrops files;
    int opened{};
    std::vector<std::uint32_t> additions;
    const auto add = [&](std::uint32_t project) { additions.push_back(project); };
    files.offer({"run.nhe", [&]() { ++opened; }, add});
    files.offer({"example.xml", [&]() { ++opened; }, add});
    REQUIRE(files.name() == "run.nhe");
    // The picker delivered an archive while the prompt for the old project
    // was on screen. A stale Add cannot target either project.
    files.addToProject(1, 2);
    CHECK(additions.empty());
    CHECK(opened == 0);
    REQUIRE_FALSE(files.empty());
    REQUIRE(files.name() == "run.nhe");
    files.openPrivately();
    CHECK(opened == 1);
    CHECK(additions.empty());
    REQUIRE(files.name() == "example.xml");
    files.addToProject(2, 2);
    CHECK(additions == std::vector<std::uint32_t>{2});
    CHECK(files.empty());
}

TEST_CASE("Cancelling an event drop releases the pending file without reading it", "[event]") {
    EventDrops files;
    auto file = std::make_shared<int>(0);
    auto held = std::weak_ptr{file};
    files.offer({"run.nhe", [file]() { FAIL("opened " << *file); },
                 [file](std::uint32_t) { FAIL("added " << *file); }});
    file.reset();
    CHECK_FALSE(held.expired());
    files.cancel();
    CHECK(held.expired());
    CHECK(files.empty());
}

TEST_CASE("Event drops include ambiguous inputs before a project can retain them", "[event]") {
    for (const auto &filename : {"run.nhe", "a/EXAMPLE.NHE", "data.Json", "collision.XML"}) {
        CHECK(possibleEventFile(filename));
    }
    for (const auto &filename : {"", "a.nhe.bak", "events.nhproj", "run.json/data.nhb", "toml"}) {
        CHECK_FALSE(possibleEventFile(filename));
    }
}

TEST_CASE("Event source detects EDM4hep envelopes before Phoenix group names") {
    const auto source = loadEvents(R"({
        "first":{},
        "versions":{"podioVersion":"1"},
        "B":{"Tracks":{"collection":[],"collType":"edm4hep::TrackCollection","collID":17}},
        "A":{"Other":{"collType":"vendor::Samples","collID":2,"collection":[42]}}
    })");
    REQUIRE(source.events.size() == 4);
    CHECK(source.events.at(0).key() == "first");
    CHECK(detail::EventAccess::get(source.events.at(1)).attributes.size() == 1);
    const auto &b = detail::EventAccess::get(source.events.at(2));
    REQUIRE(b.tracks.size() == 1);
    CHECK(b.tracks.front().name == "Tracks");
    CHECK(b.tracks.front().rows.empty());
    CHECK(b.sourceCollections.at(0).id == 17);
    CHECK(source.events.at(3).key() == "A");
    REQUIRE(source.diags.size() == 1);
    CHECK(source.diags.begin()->code == "NH1405");
}

TEST_CASE("Event source detects named empty Phoenix arrays and preserves leading metadata") {
    const auto source = loadEvents(R"({
        "first":{"event number":18446744073709551615,"vendor":{"a":[1,2]}},
        "second":{"Hits":{"collection":[]}},
        "third":{"eventNumber":"0005"}
    })");
    REQUIRE(source.events.size() == 3);
    CHECK(source.events.front().eventNumber() == "18446744073709551615");
    CHECK(detail::EventAccess::get(source.events.front()).attributes.size() == 1);
    CHECK(detail::EventAccess::get(source.events.at(1)).hits.at(0).name == "collection");
    CHECK(source.events.back().eventNumber() == "0005");
}

TEST_CASE("Event source detects planar Phoenix cells independently of energy units") {
    constexpr auto json = R"({"A":{"PlanarCaloCells":{"P":{
        "plane":[0,0,1,7],"cells":[{"energy":1000,"pos":[1,2],"cellSize":0.5}]
    }}}})";
    const auto energy = [](const EventSource &s) {
        return detail::EventAccess::get(s.events.at(0)).planarCaloCells.at(0).cells.at(0).energy;
    };
    CHECK(energy(loadEvents(json)) == 1000.);
    CHECK(energy(loadEvents(json, "auto", 0.001)) == Approx(1.));
    constexpr auto edm = R"({"e":{"C":{"collID":1,"collType":"C","collection":[]}}})";
    CHECK_THROWS_AS((void)loadEvents(edm, "auto", 1.), Error);
    CHECK_THROWS_AS((void)loadEvents(edm, "auto", 0.001), Error);
}

TEST_CASE("Event source requests a format only when the evidence is inconclusive") {
    constexpr auto json = R"({"A":{"podioVersion":"1"},"B":{}})";
    const auto checkUnknown = [](std::string_view text) {
        try {
            (void)loadEvents(text);
            FAIL("Inconclusive format accepted");
        } catch (const Error &e) {
            CHECK(e.code() == "NH1409");
            CHECK(std::string_view(e.what()).find("--event-format phoenix") !=
                  std::string_view::npos);
            CHECK(std::string_view(e.what()).find("--event-format edm4hep") !=
                  std::string_view::npos);
        }
    };
    checkUnknown(json);
    checkUnknown(R"({"Event 1":{"Tracks":{},"sample":{"array":[]}}})");
    CHECK(loadEvents(json, "phoenix").events.size() == 2);
    CHECK(loadEvents(json, "edm4hep").events.size() == 2);
    std::string prefix = "{";
    for (int i = 0; i < 40; ++i) {
        prefix += "\"" + std::to_string(i) + "\":{},";
    }
    prefix += R"("last":{"Hits":{"H":[]}}})";
    checkUnknown(prefix);
    CHECK(loadEvents(prefix, "phoenix").events.size() == 41);
    checkUnknown(R"({"first":{"note":")" + std::string(1 << 20, 'a') +
                 R"("},"last":{"Hits":{"H":[]}}})");
}

TEST_CASE("Event source stops a single-event step at a second key") {
    CHECK_THROWS_AS((void)loadSingleEvent("{}", "phoenix"), Error);
    CHECK(loadSingleEvent(R"({"e":{}})", "phoenix").events.at(0).key() == "e");
    try {
        (void)loadSingleEvent(R"({"first":{},"second":)", "edm4hep");
        FAIL("Second key accepted");
    } catch (const Error &e) {
        CHECK(e.code() == "NH1410");
        CHECK(e.context() == "second");
        CHECK(std::string_view(e.what()) == "Expected a single event");
    }
}

TEST_CASE("Event source rejects conflicting signatures at the offending event") {
    const auto checkConflict = [](std::string_view json, std::string_view format) {
        try {
            (void)loadEvents(json, format);
            FAIL("Conflicting signatures accepted");
        } catch (const Error &e) {
            CHECK(e.code() == "NH1410");
            CHECK(e.context() == "bad/event");
        }
    };
    constexpr auto mixed = R"({
        "A":{"Tracks":{"T":[]}},
        "bad/event":{"C":{"collID":0,"collType":"C","collection":[]}}
    })";
    checkConflict(mixed, "auto");
    checkConflict(mixed, "phoenix");
    checkConflict(R"({"bad/event":{"C":{"collID":0,"collType":"C","collection":[]},
                                  "Hits":{"H":[]}}})",
                  "auto");
    checkConflict(R"({"A":{"C":{"collID":0,"collType":"C","collection":[]}},
                      "bad/event":{"Hits":{"H":[]}}})",
                  "edm4hep");
}

TEST_CASE("Event source lets explicit Phoenix retain envelope-like decorations") {
    constexpr auto json = R"({"e":{"Hits":{"H":[]},
        "jetInfo":{"collType":"calib","collection":"AntiKt4"}}})";
    const auto source = loadEvents(json, "phoenix");
    const auto &event = detail::EventAccess::get(source.events.at(0));
    REQUIRE(event.attributes.size() == 1);
    CHECK(event.attributes.front().first == "jetInfo");
    CHECK(event.hits.at(0).name == "H");
}

TEST_CASE("Event source reports errors at the selected decoder's collection or row") {
    const auto checkError = [](std::string_view json, std::string_view format,
                               std::string_view code, std::string_view path) {
        CAPTURE(json, format);
        try {
            (void)loadEvents(json, format);
            FAIL("Malformed data accepted");
        } catch (const Error &e) {
            CHECK(e.code() == code);
            CHECK(e.context() == path);
        }
    };
    checkError(R"({"e":{"Tracks":{"collID":3}}})", "edm4hep", "NH1404", "e/Tracks");
    checkError(R"({"e":{"Tracks":{"collection":[],"collID":3,"collType":5}}})", "edm4hep", "NH1404",
               "e/Tracks");
    checkError(R"({"e":{"Tracks":{"collID":3,"collType":"T","collection":[],"isSubsetColl":3}}})",
               "auto", "NH1404", "e/Tracks");
    checkError(R"({"e":{"Hits":{"H":[{"type":3,"pos":[1,2,3]}]}}})", "auto", "NH1400",
               "e/Hits/H[0]");
    checkError(R"({"e":{"Hits":{"H":[{"pos":[0,0,0]},{"type":3,"pos":[1,2,3]}]}}})", "phoenix",
               "NH1400", "e/Hits/H[1]");
    checkError(R"({"first":{"Hits":{"H":[]}},"e":{"C":{"collID":1,"collType":"T"}}})", "auto",
               "NH1404", "e/C");
}

TEST_CASE("Event source reports malformed data without retrying another decoder") {
    for (
        const auto *json : {
            "{}",
            "{",
            "[]",
            R"({"bad":{},"bad":{}})",
            R"({"bad":{"Hits":{"H":"not rows"}}})",
            R"({"bad":{"PlanarCaloCells":{"P":{"plane":[0,0,1,7]}}}})",
            R"({"bad":{"Hits":{"H":[[1]]}}})",
            R"({"bad":{"Hits":{"H":[],"H":[]}}})",
            R"({"bad":{"T":{"collID":0,"collType":"","collection":[]}}})",
            R"({"bad":{"T":{"collID":0,"collType":"T","collection":{}}}})",
            R"({"bad":{"T":{"collID":-1,"collType":"T","collection":[]}}})",
            R"({"bad":{"C":{"collID":0,"collType":"edm4hep::TrackerHitCollection","collection":[{}]}}})",
        }) {
        CAPTURE(json);
        try {
            (void)loadEvents(json);
            FAIL("Malformed events accepted");
        } catch (const Error &e) {
            CHECK(e.code() != "NH1409");
        }
    }
}

TEST_CASE("Event source preserves Phoenix order, units and reader diagnostics") {
    const auto source = loadEvents(R"({
        "B":{"CaloCells":{"E":[{"energy":-2500,"phi":0,"eta":1}]}},
        "A":{"Hits":{"H":[{"pos":[1,2,3],"time":null}]}}
    })",
                                   "phoenix", 0.001);
    REQUIRE(source.events.size() == 2);
    CHECK(source.events.front().key() == "B");
    CHECK(source.events.back().key() == "A");
    const auto data = prepareEvent(source.events.front());
    CHECK(data.layers.at(0).batches.at(0).instances.at(0).energy == Approx(-2.5));
    REQUIRE(source.diags.size() == 1);
    CHECK(source.diags.items().at(0).code == "NH1408");
}

TEST_CASE("Event source reads EDM4hep positions without applying Phoenix scales") {
    const auto source = loadEvents(R"({"Event 1":{"ECAL":{
        "collID":17,"collType":"edm4hep::CalorimeterHitCollection",
        "collection":[{"energy":1.5,"position":{"x":10,"y":20,"z":30}}]
    }}})",
                                   "edm4hep");
    REQUIRE(source.events.size() == 1);
    CHECK(source.events.front().key() == "Event 1");
    const auto data = prepareEvent(source.events.front(), {.world_scale = 0.1f});
    const auto &cell = data.layers.at(0).batches.at(0).instances.at(0);
    CHECK(cell.energy == Approx(1.5));
    CHECK(cell.transform[3].z == Approx(3.));
}

TEST_CASE("Event source displays JiveXML points in detector units") {
    const auto source = loadEvents(R"(<Event runNumber="3" eventNumber="7">
        <S3D count="1"><x>1</x><y>2</y><z>3</z></S3D><TRT count="1"/>
    </Event>)",
                                   "jivexml");
    REQUIRE(source.events.size() == 1);
    CHECK(source.events.front().key() == "3/7");
    CHECK(loadEvents("  <Event runNumber='3' eventNumber='7'/>").events.at(0).key() == "3/7");
    CHECK(source.diags.items().at(0).code == "NH1415");
    const auto data = prepareEvent(source.events.front(), {.world_scale = 0.1f});
    const auto &point = data.layers.at(0).batches.at(0).instances.at(0);
    CHECK(point.transform[3].z == Approx(3.));
}

TEST_CASE("Event source rejects unusable maps and incompatible options") {
    CHECK_THROWS_AS((void)loadEvents("{}", "phoenix"), Error);
    CHECK_THROWS_AS((void)loadEvents("{}", "edm4hep"), Error);
    CHECK_THROWS_AS((void)loadEvents(R"({"e":{}})", "unknown"), Error);
    CHECK_THROWS_AS((void)loadEvents(R"({"e":{}})", "phoenix", 0.), Error);
    CHECK_THROWS_AS((void)loadEvents(R"({"e":{}})", "edm4hep", 0.001), Error);
}

TEST_CASE("Event source demo carries distinct drawable events and linked measurements") {
    const auto source = demoEvents();
    REQUIRE(source.events.size() == 3);
    CHECK(source.events.front().key() == "demo/1");
    CHECK(source.events.at(1).key() == "demo/2");
    CHECK(source.events.back().key() == "demo/sensors");
    for (const auto &scene : std::span{source.events}.first(2)) {
        const auto data = prepareEvent(scene, {.world_scale = 0.1f});
        REQUIRE_FALSE(data.layers.empty());
        for (const auto &layer : data.layers) {
            CAPTURE(layer.name);
            CHECK(layer.rows > 0);
            CHECK(layer.drawable_rows == layer.rows);
        }
        const auto &event = nodehammer::detail::EventAccess::get(scene);
        const auto &track = event.tracks.at(0).rows.at(0);
        REQUIRE(track.states.has_value());
        REQUIRE(track.states->size() == 10);
        const auto &state = track.states->front();
        REQUIRE(state.hit.has_value());
        const auto *hit = resolve(event.hits, *state.hit);
        REQUIRE(hit != nullptr);
        const auto &params = std::get<TrackParameters>(state.parameters);
        CHECK(params.direction.has_value());
        CHECK_FALSE(params.momentum.has_value());
        CHECK(params.position == std::get<Vec3>(hit->shape));
        CHECK(std::hypot(params.position[0], params.position[1]) == Approx(34.));
        const auto &cluster = event.caloClusters.at(0).rows.at(0);
        REQUIRE(cluster.hits.has_value());
        REQUIRE_FALSE(cluster.hits->empty());
        REQUIRE(cluster.weights.size() == cluster.hits->size());
        CHECK(cluster.weights.front() == 0.5);
        CHECK(resolve(event.caloCells, cluster.hits->front()) != nullptr);
    }
}

TEST_CASE("Event source retains a signed cell until its layer or energy is filtered out") {
    EventView view;
    view.source = loadEvents(R"({"evt":{"CaloCells":{"C":[{"energy":-2500,"phi":0,"eta":1}]}}})",
                             "phoenix", 0.001);
    view.current = view.prepare(0, {});
    auto &cells = view.current.layers.at(0);
    view.select(EventSelection{0, 0});
    cells.energy_cut = 2.5f;
    view.clearHiddenSelection();
    REQUIRE(view.current.selection);
    REQUIRE_FALSE(view.fields.empty());
    CHECK(view.fields.front().second == "-2.5 GeV");
    cells.energy_cut = 2.6f;
    view.clearHiddenSelection();
    CHECK_FALSE(view.current.selection);
    CHECK(view.fields.empty());

    cells.energy_cut = 0.f;
    view.select(EventSelection{0, 0});
    cells.visible = false;
    view.clearHiddenSelection();
    CHECK_FALSE(view.current.selection);
    CHECK(view.fields.empty());
}

TEST_CASE("Event source keeps layer settings across gaps without mixing collection kinds") {
    EventView view;
    view.source = loadEvents(R"({
        "one":{"CaloCells":{"C":[{"energy":1,"eta":0,"phi":0}]}},
        "two":{"Hits":{"C":[[1,2,3]]}}
    })",
                             "phoenix");
    view.current = view.prepare(0, {});
    view.current.layers.at(0).visible = false;
    view.current.layers.at(0).energy_cut = 1.5f;
    view.current = view.prepare(1, {});
    CHECK(view.current.layers.at(0).visible);
    view.current = view.prepare(0, {});
    CHECK_FALSE(view.current.layers.at(0).visible);
    CHECK(view.current.layers.at(0).energy_cut == 1.5f);
}

TEST_CASE("Event source switches retain layer preferences but clear selection") {
    EventView view;
    view.source = loadEvents(R"({
        "one":{"Hits":{"H":[[1,2,3]]},"CaloCells":{"C":[{"energy":1,"eta":0,"phi":0}]}},
        "two":{"CaloCells":{"C":[{"energy":2,"eta":0,"phi":0}]}}
    })",
                             "phoenix");
    view.current = view.prepare(0, {});
    auto &cells = view.current.layers.at(1);
    cells.visible = false;
    cells.color = {1.f, 0.f, 0.f};
    cells.energy_cut = 0.5f;
    view.select(EventSelection{1, 0});
    REQUIRE_FALSE(view.fields.empty());
    const auto next = view.prepare(1, {.world_scale = 0.1f});
    REQUIRE(next.layers.size() == 1);
    CHECK_FALSE(next.selection.has_value());
    CHECK_FALSE(next.layers.front().visible);
    CHECK(next.layers.front().color == cells.color);
    CHECK(next.layers.front().energy_cut == 0.5f);
    const auto &tower = next.layers.front().batches.at(0).instances.at(0).transform;
    CHECK((tower[3] - 0.5f * tower[2]).x == Approx(180.));
    CHECK(view.current.selection.has_value());
    CHECK(view.current.source.key() == "one");
    view.select(std::nullopt);
    CHECK_FALSE(view.current.selection.has_value());
    CHECK(view.fields.empty());
}

TEST_CASE("Event tree labels identify source rows independent of display geometry or cuts") {
    EventBuilder event{"tree"};
    event.hits("H").add({.element = DetectorElementKey{"pixel", 9007199254740993ULL}});
    auto cells = event.caloCells("C");
    cells.add({.cellId = "unknown"});
    cells.add({.energy = -2.5, .position = Vec3{0., 1., 2.}});
    const auto data = prepareEvent(event.finish(), {.cell_cut = 4.f});
    CHECK(eventRowLabel(data, {0, 0}) == "[0]  Element 9007199254740993");
    CHECK(eventRowLabel(data, {1, 1}) == "[1]  -2.5 GeV");
    CHECK(eventRowLabel(data, {1, 2}).empty());
    CHECK(eventRowLabel(data, {2, 0}).empty());
    CHECK(eventRowLabel({}, {0, 0}).empty());
}

TEST_CASE("Event tree keeps source rows inspectable when no geometry can be drawn") {
    EventBuilder event{"source"};
    event.caloContributions("C").add({.energy = 5.});
    event.missingEnergy("MET").add({});
    event.muons("M").add({.pt = 3.});
    event.electrons("E").add({.energy = 4.});
    event.photons("P").add({.energy = 5.});
    event.reconstructedParticles("R").add({.pdg = 211});
    event.mcParticles("T").add({.pdg = 1000020040});
    EventView view;
    view.current = prepareEvent(event.finish());
    REQUIRE(view.current.layers.size() == 7);
    CHECK(view.current.instance_count == 0);
    for (std::size_t i = 0; i < view.current.layers.size(); ++i) {
        const auto &layer = view.current.layers[i];
        CAPTURE(layer.name);
        CHECK(layer.inspect_only);
        CHECK(layer.batches.empty());
        REQUIRE(layer.rows == 1);
        CHECK_FALSE(eventRowLabel(view.current, {i, 0}).empty());
        view.select(EventSelection{i, 0});
        view.clearHiddenSelection();
        REQUIRE_FALSE(view.fields.empty());
    }
    CHECK(view.fields.front().second == "1000020040");
}

TEST_CASE("An inspect-only event keeps the hidden style for the next drawable collection") {
    EventView view;
    view.source = loadEvents(R"({"one":{"Muons":{"M":[{"eta":0,"phi":0}]}},
                                 "two":{"Muons":{"M":[{"pt":3}]}}})",
                             "phoenix");
    view.current = view.prepare(0, {});
    REQUIRE_FALSE(view.current.layers.at(0).inspect_only);
    view.current.layers.at(0).visible = false;
    CHECK_FALSE(eventRowVisible(view.current, {0, 0}));
    view.current = view.prepare(1, {});
    REQUIRE(view.current.layers.at(0).inspect_only);
    CHECK(eventRowVisible(view.current, {0, 0}));
    view.current = view.prepare(0, {});
    CHECK_FALSE(view.current.layers.at(0).visible);
}
