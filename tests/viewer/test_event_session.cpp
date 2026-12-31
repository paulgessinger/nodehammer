#include <viewer/event_session.hpp>

#include <catch2/catch_test_macros.hpp>

#include "detail/file_io.hpp"
#include "event/event_record_internal.hpp"
#include <filesystem>
#include <random>
#include <stdexcept>

using namespace nodehammer::viewer;

namespace {

EventSource hits() {
    return loadEvents(R"({"same":{"Hits":{"Pixel":[{"pos":[1,2,3]}]}}})", "phoenix");
}

constexpr auto upload = [](const EventRenderData &) {};

} // namespace

TEST_CASE("Including a live example retains hidden data without releasing the producer",
          "[event]") {
    EventSession session;
    auto step = std::make_shared<EventStep>("private-job", 1);
    REQUIRE(session.begin(step));
    REQUIRE(session.show({step, hits()}, {}, upload));
    session.presented();
    auto &view = session.view;
    REQUIRE(view.source.live);
    view.current.layers.at(0).visible = false;
    const auto snapshot = view.current.source;
    const auto nhe = nodehammer::detail::encodeEventExample(snapshot);
    CHECK(step->status() == StepStatus::Presented);
    CHECK(session.attached());
    const auto source = loadEvents({reinterpret_cast<const char *>(nhe.data()), nhe.size()}, "nhe");
    REQUIRE(source.recording);
    REQUIRE(source.size() == 1);
    CHECK_FALSE(source.live);
    CHECK(encodeEventRecord(source.read(0), false) == encodeEventRecord(snapshot, false));
    CHECK(prepareEvent(source.read(0), {}).instance_count > 0);
}

TEST_CASE("Event session ignores late reads after a seek, newer request or unload") {
    EventSession session;
    const auto old = session.request();
    const auto fresh = session.request();
    CHECK_FALSE(session.open(old, {}, 0, {}, upload));
    REQUIRE(session.open(fresh, demoEvents(), 0, {}, upload));
    CHECK_FALSE(session.open(fresh, {}, 0, {}, upload));
    const auto pending = session.request();
    session.select(1, {}, upload);
    CHECK_FALSE(session.open(pending, {}, 0, {}, upload));
    CHECK(session.view.current.source.key() == "demo/2");
    const auto detached = session.request();
    session.clear();
    CHECK_FALSE(session.open(detached, {}, 0, {}, upload));
    CHECK_FALSE(session.view.current.source.valid());
}

TEST_CASE(
    "Expiring a project or published file preserves a newer private read but cancels a seek") {
    for (const bool published : {false, true}) {
        CAPTURE(published);
        EventSession session;
        auto file = demoEvents();
        file.published = published;
        if (!published) {
            file.project_key = "events/example.nhe";
        }
        REQUIRE(session.open(session.request(), file, 0, {}, upload));
        auto pending = session.request();
        session.expireFile();
        CHECK_FALSE(session.view.current.source.valid());
        REQUIRE(session.open(pending, hits(), 0, {}, upload));
        CHECK(session.view.current.source.key() == "same");
        REQUIRE(session.open(session.request(), file, 0, {}, upload));
        const auto seek = session.request(1);
        session.expireFile();
        CHECK_FALSE(session.open(seek, file, 1, {}, upload));
    }
}

TEST_CASE("Only the first step of a live job should take panel focus") {
    for (bool monitor : {false, true}) {
        CAPTURE(monitor);
        EventSession session;
        auto first = std::make_shared<EventStep>("job", 1, monitor);
        CHECK_FALSE(session.continues(first));
        REQUIRE(session.begin(first));
        REQUIRE(session.show({first, hits()}, {}, upload));
        session.presented();
        if (!monitor) {
            REQUIRE(first->next());
        }
        auto second = std::make_shared<EventStep>("job", 2, monitor);
        CHECK(session.continues(second));
        CHECK_FALSE(session.continues(std::make_shared<EventStep>("other", 1, monitor)));
        session.end("job");
        CHECK(session.view.source.live);
        CHECK_FALSE(session.continues(second));
    }
}

TEST_CASE("Finishing a job leaves its event visible and cannot detach the next job") {
    EventSession session;
    auto step = std::make_shared<EventStep>("first", 1);
    REQUIRE(session.begin(step));
    REQUIRE(session.show({step, hits()}, {}, upload));
    session.presented();
    session.end("first");
    REQUIRE(session.busy());
    REQUIRE(step->next());
    session.end("first");
    CHECK_FALSE(session.attached());
    CHECK(session.view.current.source.key() == "same");

    auto next = std::make_shared<EventStep>("second", 1);
    REQUIRE(session.begin(next));
    session.end("first");
    CHECK(session.busy());
    session.disconnect("Connection lost");
    CHECK(next->status() == StepStatus::Cancelled);
    CHECK_FALSE(session.attached());
    CHECK(session.connectionError() == "Connection lost");
    CHECK(session.view.current.source.key() == "same");
}

TEST_CASE("Event session preserves the resident event on upload failure") {
    EventSession session;
    REQUIRE(session.open(session.request(), demoEvents(), 2, {}, upload));
    auto &view = session.view;
    view.select(EventSelection{0, 0});
    const auto fields = view.fields;
    const auto fail = [](const EventRenderData &) { throw std::runtime_error("upload failed"); };
    CHECK_THROWS(session.open(session.request(), hits(), 0, {}, fail));
    CHECK_THROWS(session.select(0, {}, fail));
    auto step = std::make_shared<EventStep>("job", 1);
    REQUIRE(session.begin(step));
    CHECK_FALSE(session.show({step, hits()}, {}, fail));
    CHECK(step->status() == StepStatus::Failed);
    CHECK(step->error() == "upload failed");
    CHECK(view.current.source.key() == "demo/sensors");
    CHECK(view.index == 2);
    CHECK(view.current.selection == EventSelection{0, 0});
    CHECK(view.fields == fields);
    CHECK(view.current.source.detectorRevision().has_value());
}

TEST_CASE("Track state inspection follows row changes and successful event swaps") {
    EventSession session;
    REQUIRE(session.open(session.request(), demoEvents(), 0, {}, upload));
    auto &view = session.view;
    view.select(EventSelection{2, 0});
    REQUIRE(view.track_state);
    CHECK(view.track_state->index == 0);
    REQUIRE(view.track_state->count > 1);
    view.selectState(1);
    view.current.layers.at(2).visible = false;
    view.clearHiddenSelection();
    CHECK_FALSE(view.track_state);
    CHECK_FALSE(view.current.selection);
    view.current.layers.at(2).visible = true;
    view.select(EventSelection{2, 0});
    view.selectState(1);
    view.selectState(view.track_state->count);
    CHECK(view.track_state->index == 1);
    REQUIRE(view.track_state->hit);
    view.select(view.track_state->hit);
    CHECK_FALSE(view.track_state);
    view.select(EventSelection{2, 1});
    REQUIRE(view.track_state);
    CHECK(view.track_state->index == 0);
    view.selectState(1);
    const auto fail = [](const EventRenderData &) { throw std::runtime_error("upload failed"); };
    CHECK_THROWS(session.select(1, {}, fail));
    REQUIRE(view.track_state);
    CHECK(view.track_state->index == 1);
    session.select(1, {}, upload);
    CHECK_FALSE(view.track_state);
    view.select(EventSelection{2, 0});
    REQUIRE(view.track_state);
    CHECK(view.track_state->index == 0);
    view.selectState(1);
    auto step = std::make_shared<EventStep>("job", 1);
    REQUIRE(session.begin(step));
    REQUIRE(session.show({step, hits()}, {}, upload));
    CHECK_FALSE(view.track_state);
}

TEST_CASE("Event session releases only the installed step after presentation") {
    EventSession session;
    auto first = std::make_shared<EventStep>("job", 1);
    const auto pending = session.request();
    REQUIRE(session.begin(first));
    CHECK_FALSE(session.open(pending, {}, 0, {}, upload));
    session.presented(); // frame drawn while still decoding
    CHECK_FALSE(first->next());
    REQUIRE(session.show({first, hits()}, {}, upload));
    CHECK_FALSE(session.show({first, hits()}, {}, upload));
    CHECK_FALSE(first->next());
    session.presented();
    auto &view = session.view;
    REQUIRE(view.current.layers.size() == 1);
    view.show_detector = false;
    view.current.layers.front().visible = false;
    view.current.layers.front().energy_cut = 5.f;
    view.visible_outlines = 3;
    view.select(EventSelection{0, 0});
    REQUIRE(first->next());
    auto second = std::make_shared<EventStep>("job", 2);
    REQUIRE(session.begin(second));
    CHECK_FALSE(session.show({first, hits()}, {}, upload));
    REQUIRE(session.show({second, hits()}, {}, upload));
    CHECK_FALSE(view.current.selection);
    CHECK(view.fields.empty());
    CHECK(view.visible_outlines == 0);
    CHECK_FALSE(view.show_detector);
    CHECK_FALSE(view.current.layers.at(0).visible);
    CHECK(view.current.layers.at(0).energy_cut == 5.f);
    CHECK_FALSE(first->next());
    CHECK(second->status() == StepStatus::Loading);
    session.presented();
    CHECK(second->status() == StepStatus::Presented);
    session.clear();
    CHECK(second->status() == StepStatus::Cancelled);
}

TEST_CASE("Event session honours Stop during loading and supports inspect-only events") {
    EventSession session;
    auto stopped = std::make_shared<EventStep>("job", 1);
    REQUIRE(session.begin(stopped));
    REQUIRE(stopped->stop());
    CHECK_FALSE(session.show({stopped, hits()}, {}, upload));
    auto step = std::make_shared<EventStep>("another", 1);
    REQUIRE(session.begin(step));
    REQUIRE(
        session.show({step, loadEvents(R"({"rows":{"Muons":{"m":[]}}})", "phoenix")}, {}, upload));
    CHECK(session.view.current.instance_count == 0);
    session.presented();
    CHECK(step->next());
}

TEST_CASE("Event session honours Stop while the job prepares its next step") {
    EventSession session;
    auto first = std::make_shared<EventStep>("job", 1);
    REQUIRE(session.begin(first));
    REQUIRE(session.show({first, hits()}, {}, upload));
    session.presented();
    REQUIRE(first->next());
    CHECK(session.attached());
    CHECK_FALSE(session.open(session.request(), hits(), 0, {}, upload));
    session.stop(first);
    CHECK(session.stopping());
    CHECK_FALSE(session.attached());
    auto second = std::make_shared<EventStep>("job", 2);
    CHECK_FALSE(session.begin(second));
    CHECK(second->status() == StepStatus::Stop);
    CHECK(first->status() == StepStatus::Next);
    CHECK(session.open(session.request(), hits(), 0, {}, upload));
}

TEST_CASE("Event session refreshes cached instances if units change during preparation") {
    EventSession session;
    auto step = std::make_shared<EventStep>("job", 1);
    REQUIRE(session.begin(step));
    auto source = hits();
    auto data = prepareEvent(source.events.front(), {});
    REQUIRE(session.show({step, std::move(source), std::move(data), {}}, {.world_scale = 0.1f},
                         upload));
    CHECK(session.view.current.world_scale == 0.1f);
    CHECK(session.view.current.layers.at(0).batches.at(0).instances.at(0).transform[3].x == 0.1f);
}

TEST_CASE("A detector's automatic scale belongs to the displayed event") {
    EventSession session;
    REQUIRE(session.open(session.request(), hits(), 0, {}, upload));
    session.rebuild({.world_scale = 0.1f}, upload);
    CHECK(session.view.current.world_scale == 0.1f);
    session.clear();
    REQUIRE(session.open(session.request(), hits(), 0, {}, upload));
    CHECK(session.view.current.world_scale == 1.f);
    CHECK(session.view.current.layers.at(0).batches.at(0).instances.at(0).transform[3].x == 1.f);
}

TEST_CASE("Monitoring pins inspection across a pending delivery and resumes the same step") {
    EventSession session;
    auto first = std::make_shared<EventStep>("monitor", 1, true);
    REQUIRE(session.begin(first));
    REQUIRE(session.show({first, hits()}, {}, upload));
    CHECK(first->status() == StepStatus::Loading);
    session.presented();
    CHECK(first->status() == StepStatus::Next);
    session.pause(true);
    auto second = std::make_shared<EventStep>("monitor", 2, true);
    REQUIRE(session.begin(second));
    auto source = hits();
    source.events.at(0) = demoEvents().events.at(1);
    CHECK_FALSE(session.show({second, std::move(source)}, {}, upload));
    CHECK(session.view.current.source.key() == "same");
    CHECK_FALSE(session.resumePending());
    session.pause(false);
    auto pending = session.resumePending();
    REQUIRE(pending);
    REQUIRE(session.show(std::move(*pending), {}, upload));
    CHECK(session.view.current.source.key() == "demo/2");
    session.pause(true);
    session.presented();
    CHECK(second->status() == StepStatus::Presented);
    session.pause(false);
    CHECK(second->status() == StepStatus::Next);
    session.end("monitor");
    CHECK_FALSE(session.attached());
}

TEST_CASE("A display-unit change keeps an asynchronous seek valid") {
    EventSession session;
    REQUIRE(session.open(session.request(), hits(), 0, {}, upload));
    const auto request = session.request();
    session.select(0, {.world_scale = 0.1f}, upload);
    CHECK(session.current(request));
    REQUIRE(session.open(request, demoEvents(), 1, {.world_scale = 0.1f}, upload));
    CHECK(session.view.current.source.key() == "demo/2");
}

TEST_CASE("Stop and disconnect both discard a paused monitor delivery") {
    for (bool stop : {true, false}) {
        CAPTURE(stop);
        EventSession session;
        auto first = std::make_shared<EventStep>("monitor", 1, true);
        REQUIRE(session.begin(first));
        REQUIRE(session.show({first, hits()}, {}, upload));
        session.presented();
        session.pause(true);
        auto next = std::make_shared<EventStep>("monitor", 2, true);
        REQUIRE(session.begin(next));
        CHECK_FALSE(session.show({next, hits()}, {}, upload));
        if (stop) {
            session.stop(next);
        } else {
            session.disconnect("disconnected");
        }
        session.pause(false);
        CHECK_FALSE(session.resumePending());
        CHECK_FALSE(session.attached());
        CHECK(session.view.current.source.key() == "same");
        CHECK(next->status() == (stop ? StepStatus::Stop : StepStatus::Cancelled));
    }
}

TEST_CASE(
    "Indexed viewer navigation skips unrelated damaged records and retains the old selection") {
    namespace fs = std::filesystem;
    using namespace nodehammer;
    const auto path = fs::temp_directory_path() /
                      ("nh_viewer_" + std::to_string(std::random_device{}()) + ".nhe");
    struct Cleanup {
        const fs::path &path;
        ~Cleanup() {
            std::error_code ec;
            fs::remove(path, ec);
        }
    } cleanup{path};

    const auto events = demoEvents();
    {
        EventRecordingWriter writer(path);
        writer.append(events.events.at(0));
        writer.append(events.events.at(1));
        writer.append(events.events.at(1));
        writer.finish();
    }
    auto bytes = detail::file_io::readFile(path);
    auto memory = loadEvents({reinterpret_cast<const char *>(bytes.data()), bytes.size()});
    REQUIRE(memory.recording);
    REQUIRE(memory.size() == 3);
    CHECK(memory.find("demo/1") == 0);
    CHECK_THROWS_AS(memory.find("demo/2"), Error);
    CHECK(memory.find("demo/2", 2) == 2);
    CHECK_THROWS_AS(memory.find("demo/2", 3), Error);
    CHECK_THROWS_AS(openEventPath(path, "nhe", 0.001), Error);

    // A seek must not depend on the first record's length or checksum.
    bytes.at(8) ^= std::byte{1};
    detail::file_io::writeFile(path, bytes);
    EventSession session;
    auto disk = openEventPath(path);
    REQUIRE(disk.recording);
    REQUIRE(session.open(session.request(), std::move(disk), 2, {}, upload));
    CHECK(session.view.source.events.empty());
    CHECK_THROWS_AS(session.select(0, {}, upload), Error);
    CHECK(session.view.current.source.key() == "demo/2");
    CHECK(session.view.index == 2);
    CHECK(memory.read(0).key() == "demo/1");
    session.clear();
    auto record = memory.recording->record(0);
    detail::file_io::writeFile(path, record);
    const auto single = openEventPath(path);
    REQUIRE(single.size() == 1);
    CHECK(single.read(0).key() == "demo/1");
}

TEST_CASE("A failed reader choice cancels the previous browser seek") {
    EventSession session;
    REQUIRE(session.open(session.request(), demoEvents(), 0, {}, upload));
    const auto seek = session.request();
    session.view.loading_index = 1;
    const auto choice = session.request();
    CHECK_THROWS(loadEvents("{", "phoenix"));
    CHECK(session.current(choice));
    CHECK_FALSE(session.current(seek));
    CHECK_FALSE(session.view.loading_index);
    CHECK(session.view.current.source.key() == "demo/1");
}

TEST_CASE("A live step invalidates a pending browser seek even if it never displays") {
    EventSession session;
    REQUIRE(session.open(session.request(), demoEvents(), 0, {}, upload));
    const auto request = session.request();
    session.view.loading_index = 1;
    auto step = std::make_shared<EventStep>("job", 1);
    REQUIRE(session.begin(step));
    session.stop(step);
    CHECK_FALSE(session.current(request));
    CHECK_FALSE(session.view.loading_index);
    CHECK(session.view.index == 0);
    CHECK(session.view.current.source.key() == "demo/1");
}

TEST_CASE("A rejected monitor sample keeps Stop available before another sample arrives") {
    EventSession session;
    REQUIRE(session.open(session.request(), hits(), 0, {}, upload));
    auto bad = std::make_shared<EventStep>("monitor", 1, true);
    REQUIRE(bad->fail("malformed"));
    REQUIRE(session.begin(bad));
    CHECK(session.attached());
    CHECK(session.view.current.source.key() == "same");
    session.stop(bad);
    CHECK(bad->stopRequested());
    CHECK_FALSE(session.attached());
    CHECK_FALSE(session.begin(std::make_shared<EventStep>("monitor", 2, true)));
    session.end("monitor");
    CHECK_FALSE(session.step());
}

TEST_CASE("Event presentation survives rebuilds, navigation and predecoded live steps") {
    EventSession session;
    REQUIRE(session.open(session.request(), demoEvents(), 0, {}, upload));
    auto &view = session.view;
    auto &style = view.current.style;
    style.hits = EventVisibility::Selected;
    style.isolate_track = true;
    style.track_color = TrackColor::Momentum;
    style.min_hit_pixels = 5.f;
    view.select(EventSelection{2, 0});
    view.selectState(3);
    const auto pending = session.request();
    const EventDisplayOptions options{
        .field_z = -1.f,
        .all_states = true,
        .calo = {.quantity = CaloQuantity::TransverseEnergy, .max_length = 500.f}};
    const auto fail = [](const EventRenderData &) { throw std::runtime_error("upload failed"); };
    CHECK_THROWS(session.rebuild(options, fail));
    CHECK(view.current.field_z == 2.f);
    CHECK(view.current.calo == CaloStyle{});
    session.rebuild(options, upload);
    CHECK(session.current(pending));
    CHECK(view.current.field_z == -1.f);
    CHECK(view.current.all_states);
    CHECK(view.current.calo == options.calo);
    CHECK(view.current.selection == EventSelection{2, 0});
    REQUIRE(view.track_state);
    CHECK(view.track_state->index == 3);
    session.select(1, options, upload);
    CHECK_FALSE(view.current.selection);
    CHECK(view.current.calo == options.calo);
    CHECK(view.current.style.isolate_track);
    auto step = std::make_shared<EventStep>("job", 1);
    REQUIRE(session.begin(step));
    auto source = hits();
    // The producer prepared its event before the last UI adjustment.
    auto stale = options;
    stale.calo = {};
    REQUIRE(
        session.show({step, source, prepareEvent(source.read(0), stale), stale}, options, upload));
    CHECK(view.current.calo == options.calo);
    CHECK(view.current.style.track_color == TrackColor::Momentum);
    CHECK(view.current.style.min_hit_pixels == 5.f);
    CHECK(view.current.style.hits == EventVisibility::Selected);
    session.rebuild({}, upload);
    CHECK(step->status() == StepStatus::Loading);
    session.presented();
    CHECK(step->status() == StepStatus::Presented);
}

TEST_CASE("Collision playback runs on render time and leaves a clean last frame") {
    EventAnimation animation;
    const glm::vec3 min(-3.f, -1.f, 0.f), max(1.f, 4.f, 0.f);
    CHECK_FALSE(animation.playing());
    animation.play(true);
    CHECK(animation.frame(40., min, max).progress == 0.f);
    const auto frame = animation.frame(40. + EventAnimation::duration / 2., min, max);
    CHECK(frame.progress == 0.5f);
    CHECK(frame.inverse_radius == 0.2f);
    glm::mat4 vp{1.f};
    vp[3] = {0.5f, -0.25f, 0.f, 1.f};
    vp[2].x = 0.5f;
    const auto beam = frame.project(vp, 2.f).beam;
    CHECK(beam == glm::vec4(0.5f, -0.25f, 1.f, 0.f));
    vp[2].x = 0.f;
    const auto end_on = frame.project(vp, 2.f);
    CHECK(end_on.beam == glm::vec4(0.5f, -0.25f, 0.f, 0.f));
    CHECK(end_on.progress == frame.progress);
    vp[3].w = -1.f;
    CHECK(frame.project(vp, 2.f).progress < 0.f);
    CHECK(animation.frame(45., min, max).inverse_radius == 0.f);
    CHECK_FALSE(animation.playing());
    animation.play(true);
    CHECK(animation.frame(60., {}, {}).inverse_radius == 0.f);
    CHECK_FALSE(animation.playing());
}

TEST_CASE("Collision playback follows successful navigation only") {
    EventSession session;
    REQUIRE(session.open(session.request(), demoEvents(), 0, {}, upload));
    CHECK_FALSE(session.animation.playing());
    session.animation.autoplay = true;
    session.select(1, {}, upload);
    REQUIRE(session.animation.playing());
    session.animation.play(false);
    session.select(1, {.world_scale = 0.1f}, upload);
    CHECK_FALSE(session.animation.playing());
    session.select(0, {}, upload);
    REQUIRE(session.animation.playing());
    session.clear();
    CHECK_FALSE(session.animation.playing());
}

TEST_CASE("Hide unlit affects only active sweeps and survives Skip") {
    EventAnimation animation;
    const glm::vec3 extent{5.f};
    animation.play(true);
    CHECK_FALSE(animation.frame(0., -extent, extent).hide_unlit);
    animation.hide_unlit = true;
    CHECK(animation.frame(1., -extent, extent).hide_unlit);
    animation.play(false);
    CHECK_FALSE(animation.frame(1.1, -extent, extent).hide_unlit);
    animation.play(true);
    CHECK(animation.frame(5., -extent, extent).hide_unlit);
    CHECK_FALSE(animation.frame(8., -extent, extent).hide_unlit);
    CHECK(animation.hide_unlit);
}

TEST_CASE("Cycling holds the completed event, wraps by ordinal and waits for each seek") {
    EventSession session;
    auto source = hits();
    source.events.push_back(source.events.front());
    REQUIRE(session.open(session.request(), source, 1, {}, upload));
    REQUIRE(session.canCycle());
    auto &animation = session.animation;
    animation.cycle();
    const auto &data = session.view.current;
    REQUIRE(animation.frame(0., data.min, data.max).inverse_radius > 0.f);
    CHECK_FALSE(session.cycleTarget(2.));
    CHECK(animation.frame(EventAnimation::duration, data.min, data.max).inverse_radius == 0.f);
    CHECK_FALSE(animation.playing());
    CHECK_FALSE(session.cycleTarget(EventAnimation::duration + EventAnimation::hold - 0.01));
    const auto target = session.cycleTarget(EventAnimation::duration + EventAnimation::hold);
    REQUIRE(target == 0);
    CHECK_FALSE(session.cycleTarget(20.));
    const auto request = session.request(target);
    CHECK_FALSE(session.canCycle());
    CHECK_FALSE(session.cycleTarget(30.));
    REQUIRE(session.open(request, source, *target, {}, upload));
    CHECK_FALSE(animation.autoplay);
    REQUIRE(animation.playing());
    CHECK(animation.frame(50., data.min, data.max).progress == 0.f);
    animation.frame(53., data.min, data.max);
    REQUIRE(session.cycleTarget(55.) == 1);
    session.select(1, {}, upload);
    CHECK(animation.playing());
    animation.play(false);
    CHECK_FALSE(animation.cycling());
    CHECK_FALSE(session.cycleTarget(100.));
}

TEST_CASE("Hidden windows freeze cycling through sweeps, holds and pending seeks") {
    EventAnimation animation;
    const glm::vec3 extent{5.f};
    animation.cycle();
    animation.frame(1., -extent, extent);
    animation.pauseCycle(true, 2.);
    animation.pauseCycle(true, 3.);
    CHECK_FALSE(animation.playing());
    CHECK(animation.frame(8., -extent, extent).inverse_radius == 0.f);
    CHECK_FALSE(animation.advance(8.));
    animation.pauseCycle(false, 12.);
    REQUIRE(animation.playing());
    CHECK(animation.frame(12.2, -extent, extent).progress == 0.5f);

    animation.frame(14., -extent, extent);
    animation.pauseCycle(true, 14.5);
    CHECK_FALSE(animation.advance(20.));
    animation.pauseCycle(false, 24.5);
    CHECK_FALSE(animation.advance(25.));
    REQUIRE(animation.advance(25.3));

    // A read already submitted can complete while the window is minimized.
    animation.pauseCycle(true, 26.);
    animation.installed(true);
    CHECK_FALSE(animation.playing());
    CHECK_FALSE(animation.advance(30.));
    animation.pauseCycle(false, 35.);
    REQUIRE(animation.playing());
    CHECK(animation.frame(35., -extent, extent).progress == 0.f);

    // A live step taking over must discard the suspended file clock.
    animation.pauseCycle(true, 36.);
    animation.play(false);
    animation.autoplay = true;
    animation.installed(true);
    CHECK_FALSE(animation.cycling());
    CHECK(animation.playing());
}

TEST_CASE("Cycling gives an empty event a bounded hold and cancels stale navigation") {
    EventSession session;
    REQUIRE(session.open(session.request(), hits(), 0, {}, upload));
    CHECK_FALSE(session.canCycle());
    auto source = loadEvents(
        R"({"empty":{"Hits":{"H":[]}},"next":{"Hits":{"H":[{"pos":[1,2,3]}]}}})", "phoenix");
    REQUIRE(session.open(session.request(), source, 0, {}, upload));
    REQUIRE(session.canCycle());
    session.animation.autoplay = true;
    session.animation.cycle();
    const auto &data = session.view.current;
    CHECK_FALSE(data.instance_count);
    CHECK(session.animation.frame(0., data.min, data.max).inverse_radius == 0.f);
    CHECK_FALSE(session.cycleTarget(0.5));
    const auto next = session.cycleTarget(EventAnimation::hold);
    REQUIRE(next == 1);
    const auto pending = session.request(next);
    SECTION("Stopping during a seek keeps the displayed event") {
        session.request();
        CHECK_FALSE(session.view.loading_index);
    }
    SECTION("A blocking producer takes control without advancing") {
        auto step = std::make_shared<EventStep>("live", 1);
        REQUIRE(session.begin(step));
        CHECK_FALSE(session.canCycle());
        CHECK(step->status() == StepStatus::Loading);
    }
    CHECK_FALSE(session.open(pending, source, 1, {}, upload));
    CHECK_FALSE(session.animation.cycling());
    CHECK(session.animation.autoplay);
    CHECK(session.view.index == 0);
}

TEST_CASE("Collision playback never gates live acknowledgement or restarts for monitoring") {
    for (bool monitor : {false, true}) {
        EventSession session;
        session.animation.autoplay = true;
        auto step = std::make_shared<EventStep>("job", 1, monitor);
        REQUIRE(session.begin(step));
        REQUIRE(session.show({step, hits()}, {}, upload));
        CHECK(session.animation.playing() == !monitor);
        CHECK(step->status() == StepStatus::Loading);
        session.presented();
        if (!monitor) {
            REQUIRE(step->status() == StepStatus::Presented);
            REQUIRE(step->next());
        }
        CHECK(step->status() == StepStatus::Next);
        auto next = std::make_shared<EventStep>("job", 2, monitor);
        session.animation.autoplay = false;
        REQUIRE(session.begin(next));
        REQUIRE(session.show({next, hits()}, {}, upload));
        CHECK_FALSE(session.animation.playing());
        session.stop(next);
        CHECK(next->status() == StepStatus::Stop);
    }
}
