#include <viewer/event_session.hpp>

#include <catch2/catch_test_macros.hpp>

#include <stdexcept>

using namespace nodehammer::viewer;

namespace {

EventSource hits() {
    return loadEvents(R"({"same":{"Hits":{"Pixel":[{"pos":[1,2,3]}]}}})", "phoenix");
}

constexpr auto upload = [](const EventRenderData &) {};

} // namespace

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
    CHECK(view.source.detector);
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
    CHECK(session.view.current.layers.at(0).batches.at(0).instances.at(0).transform[3].x == 0.1f);
}
