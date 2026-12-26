#include <viewer/event_session.hpp>
#include <viewer/viewer_connection.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <future>
#include <utility>

using namespace nodehammer::viewer;
using namespace std::chrono_literals;

TEST_CASE("Stop between events frees the viewer even if the previous producer has died") {
    EventProducer producer;
    EventSession session;
    auto first = producer.submit("first", 1).step;
    REQUIRE(session.begin(first));
    REQUIRE(producer.accept(first));
    CHECK_FALSE(first->stopAfterNext());
    REQUIRE(first->presented());
    REQUIRE(first->next());
    session.stop(first);
    REQUIRE(first->stopRequested());
    SECTION("Old job returns first") {
        CHECK(producer.submit("first", 2).admission == Admission::Stopped);
    }
    SECTION("Replacement arrives first") {
        CHECK(producer.submit("second", 1).admission == Admission::Accepted);
        CHECK(producer.submit("first", 2).admission == Admission::Stopped);
    }
    CHECK(producer.submit("first", 1).step == first);
    CHECK(first->status() == StepStatus::Next);
    CHECK(producer.end("first", 1) == EndResult::Retry);
}

TEST_CASE("Event producer hands the viewer to a new job after the terminal action") {
    EventProducer producer;
    const auto first = producer.submit("first", 1).step;
    REQUIRE(first);
    CHECK(producer.end("first", 1) == EndResult::Conflict);
    SECTION("Stop during decode") { REQUIRE(first->stop()); }
    SECTION("Cancellation while inspecting") {
        REQUIRE(producer.accept(first));
        REQUIRE(first->presented());
        REQUIRE(first->cancel());
    }
    SECTION("Viewer disconnected before first frame") {
        producer.disconnect();
        CHECK(first->status() == StepStatus::Cancelled);
    }
    SECTION("Display failed after presentation") {
        REQUIRE(producer.accept(first));
        REQUIRE(first->presented());
        REQUIRE(first->fail("lost display"));
        CHECK_FALSE(first->rejected());
    }
    SECTION("Explicit end after Next") {
        REQUIRE(producer.accept(first));
        REQUIRE(first->presented());
        CHECK(producer.end("first", 1) == EndResult::Conflict);
        REQUIRE(first->next());
        CHECK(producer.end("first", 2) == EndResult::Conflict);
        CHECK(producer.end("other", 1) == EndResult::Conflict);
        CHECK(producer.submit("second", 1).admission == Admission::WrongSession);
        CHECK(producer.end("first", 1) == EndResult::Ended);
        CHECK(producer.end("first", 1) == EndResult::Retry);
    }
    const auto second = producer.submit("second", 1);
    REQUIRE(second.admission == Admission::Accepted);
    CHECK_FALSE(producer.accept(first));
    REQUIRE(producer.accept(second.step));
    CHECK(producer.submit("first", 1).step == first);
    CHECK(producer.submit("first", 2).admission == Admission::Closed);
    CHECK(second.step->status() == StepStatus::Loading);
    REQUIRE(second.step->stop());
    CHECK(producer.submit("third", 1).admission == Admission::Accepted);
    CHECK(producer.submit("first", 1).admission == Admission::Closed);
}

TEST_CASE("Event producer end cannot overtake the next reservation") {
    EventProducer producer;
    const auto first = producer.submit("job", 1).step;
    REQUIRE(producer.accept(first));
    REQUIRE(first->presented());
    REQUIRE(first->next());
    const auto second = producer.submit("job", 2).step;
    REQUIRE(second);
    CHECK(producer.end("job", 1) == EndResult::Conflict);
    CHECK(producer.end("job", 2) == EndResult::Conflict);
    CHECK(second->status() == StepStatus::Loading);
    REQUIRE(producer.reject(second, "bad data"));
    CHECK(second->rejected());
    CHECK(producer.end("job", 1) == EndResult::Ended);
}

TEST_CASE("Stop survives a rejected blocking step without losing the last Next") {
    EventProducer producer;
    EventSession session;
    const auto first = producer.submit("job", 1).step;
    REQUIRE(session.begin(first));
    REQUIRE(producer.accept(first));
    REQUIRE(first->presented());
    REQUIRE(first->next());

    const auto bad = producer.submit("job", 2).step;
    REQUIRE(session.begin(bad));
    REQUIRE(producer.reject(bad, "bad JSON"));
    CHECK(session.attached());
    CHECK(producer.submit("other", 1).admission == Admission::WrongSession);
    CHECK(producer.submit("job", 1).step == first);
    SECTION("Stop while waiting for a corrected event") {
        session.stop(bad);
        CHECK_FALSE(session.attached());
        CHECK(bad->stopRequested());
        CHECK(bad->error() == "bad JSON");
        CHECK(producer.submit("job", 2).admission == Admission::Stopped);
        CHECK(producer.submit("job", 1).step == first);
    }
    SECTION("Stop races a corrected submission that has not reached the viewer") {
        const auto retry = producer.submit("job", 2);
        REQUIRE(retry.admission == Admission::Accepted);
        session.stop(bad);
        CHECK_FALSE(session.begin(retry.step));
        CHECK(retry.step->status() == StepStatus::Stop);
    }
    SECTION("A corrected retry replaces the rejected attempt") {
        const auto retry = producer.submit("job", 2);
        REQUIRE(retry.admission == Admission::Accepted);
        REQUIRE(session.begin(retry.step));
        session.stop(bad);
        CHECK_FALSE(session.stopping());
        REQUIRE(producer.accept(retry.step));
        REQUIRE(retry.step->fail("upload failed"));
        CHECK_FALSE(session.attached());
    }
    SECTION("Producer ends normally at the last Next") {
        CHECK(producer.end("job", 1) == EndResult::Ended);
        session.end("job");
        CHECK_FALSE(session.attached());
        CHECK_FALSE(session.step());
    }
    CHECK(first->status() == StepStatus::Next);
    CHECK(producer.submit("other", 1).admission == Admission::Accepted);
}

TEST_CASE("Event producer waits through inspection and stops during the next decode") {
    ViewerConnection connection;
    EventSession session;
    EventProducer producer;
    std::array<std::promise<void>, 3> queued;
    std::promise<void> finish_decode;

    // Two revisions with the same physics event key. Pause decoding the third
    // to exercise Stop before ShowEvent. Every wait is bounded on test failure.
    auto job = std::async(std::launch::async, [&] {
        for (std::size_t i = 0; i < queued.size(); ++i) {
            const auto [admission, step] = producer.submit("reco", i + 1);
            if (admission != Admission::Accepted) {
                return StepStatus::Failed;
            }
            connection.submit(commands::BeginEvent{step});
            if (i + 1 == queued.size()) {
                queued.back().set_value();
                if (finish_decode.get_future().wait_for(5s) != std::future_status::ready) {
                    return StepStatus::Failed;
                }
            }
            auto source = loadEvents(R"({"Event 1":{"Hits":{"H":[{"pos":[1,2,3]}]}}})", "phoenix");
            if (!producer.accept(step)) {
                return step->status();
            }
            connection.submit(commands::ShowEvent{step, std::move(source)});
            if (i + 1 < queued.size()) {
                queued.at(i).set_value();
            }
            const auto result = step->waitFor(5s);
            if (result != StepStatus::Next) {
                return result;
            }
        }
        return StepStatus::Next;
    });

    for (std::size_t i = 0; i < queued.size(); ++i) {
        REQUIRE(queued.at(i).get_future().wait_for(5s) == std::future_status::ready);
        auto batch = connection.takeCommands();
        REQUIRE_FALSE(batch.empty());
        const auto step = std::get<commands::BeginEvent>(batch.front()).step;
        REQUIRE(session.begin(step));
        CHECK(step->session == "reco");
        CHECK(step->sequence == i + 1);
        CHECK_FALSE(step->next());
        if (i + 1 == queued.size()) {
            REQUIRE(batch.size() == 1);
            REQUIRE(step->stop());
            finish_decode.set_value();
            break;
        }
        REQUIRE(batch.size() == 2);
        auto &show = std::get<commands::ShowEvent>(batch.back());
        REQUIRE(session.show(std::move(show), {}, [](const auto &) {}));
        CHECK(session.view.current.source.key() == "Event 1");
        CHECK_FALSE(step->next());
        session.presented();
        session.view.select(EventSelection{0, 0});
        CHECK(step->waitFor(0ms) == StepStatus::Presented);
        CHECK(job.wait_for(0ms) == std::future_status::timeout);
        CHECK(connection.takeCommands().empty());
        REQUIRE(step->next());
        CHECK_FALSE(step->next());
    }
    REQUIRE(job.wait_for(5s) == std::future_status::ready);
    CHECK(job.get() == StepStatus::Stop);
    CHECK(connection.takeCommands().empty());
}
