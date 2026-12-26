#include <viewer/event_step.hpp>

#include <catch2/catch_test_macros.hpp>

#include <limits>

using namespace nodehammer::viewer;

TEST_CASE("Event step advances exactly once after presentation") {
    EventStep step{"job", 1};
    CHECK(step.status() == StepStatus::Loading);
    CHECK_FALSE(step.next());
    REQUIRE(step.presented());
    CHECK(step.status() == StepStatus::Presented);
    CHECK_FALSE(step.presented());
    REQUIRE(step.next());
    CHECK_FALSE(step.next());
    CHECK_FALSE(step.stop());
    CHECK_FALSE(step.cancel());
    CHECK_FALSE(step.fail("late error"));
    CHECK(step.error().empty());
    CHECK(step.status() == StepStatus::Next);
}

TEST_CASE("Event step distinguishes stop, disconnect and failure") {
    EventStep step{"job", 2};
    SECTION("Stop during loading") {
        REQUIRE(step.stop());
        CHECK(step.status() == StepStatus::Stop);
    }
    SECTION("Disconnect after presentation") {
        REQUIRE(step.presented());
        REQUIRE(step.cancel());
        CHECK(step.status() == StepStatus::Cancelled);
    }
    SECTION("Upload failure") {
        REQUIRE(step.fail("upload failed"));
        CHECK_FALSE(step.fail("another error"));
        CHECK(step.status() == StepStatus::Failed);
        CHECK(step.error() == "upload failed");
    }
    CHECK_FALSE(step.presented());
    CHECK_FALSE(step.next());
}

TEST_CASE("Event producer admits one step and remembers the latest reply") {
    EventProducer producer;
    constexpr auto last = std::numeric_limits<std::uint64_t>::max();
    const auto first = producer.submit("job", last - 1);
    REQUIRE(first.admission == Admission::Accepted);
    REQUIRE(first.step);
    CHECK(producer.submit("job", last).admission == Admission::Busy);
    CHECK(producer.submit("other", last - 1).admission == Admission::Busy);
    const auto retry = producer.submit("job", last - 1);
    CHECK(retry.admission == Admission::Retry);
    CHECK(retry.step == first.step);
    REQUIRE(producer.accept(first.step));
    CHECK_FALSE(producer.accept(first.step));
    REQUIRE(first.step->presented());
    CHECK(producer.submit("job", last).admission == Admission::Busy);
    REQUIRE(first.step->next());
    const auto replay = producer.submit("job", last - 1);
    REQUIRE(replay.admission == Admission::Retry);
    REQUIRE(replay.step == first.step);
    CHECK(replay.step->status() == StepStatus::Next);
    CHECK(producer.submit("other", last).admission == Admission::WrongSession);

    const auto second = producer.submit("job", last);
    REQUIRE(second.admission == Admission::Accepted);
    CHECK(producer.submit("job", last - 1).admission == Admission::Stale);
    CHECK_FALSE(first.step->stop());
    CHECK_FALSE(producer.reject(first.step, "late failure"));
    REQUIRE(producer.accept(second.step));
    CHECK(second.step->status() == StepStatus::Loading);
}

TEST_CASE("Event producer rolls back invalid payloads without binding the wrong job") {
    EventProducer producer;
    const auto invalid = producer.submit("invalid", 1).step;
    REQUIRE(producer.reject(invalid, "malformed JSON"));
    CHECK(invalid->status() == StepStatus::Failed);
    CHECK(invalid->error() == "malformed JSON");

    const auto first = producer.submit("job", 1).step;
    REQUIRE(producer.accept(first));
    REQUIRE(first->presented());
    REQUIRE(first->next());
    const auto second = producer.submit("job", 2).step;
    REQUIRE(producer.reject(second, "no event"));
    CHECK(producer.submit("job", 1).step == first);
    const auto corrected = producer.submit("job", 2);
    REQUIRE(corrected.admission == Admission::Accepted);
    CHECK_FALSE(producer.accept(second));
    CHECK_FALSE(producer.reject(second, "late failure"));
    REQUIRE(producer.accept(corrected.step));
}

TEST_CASE("Event producer cannot undo Stop when a decode completes late") {
    EventProducer producer;
    const auto step = producer.submit("job", 1).step;
    REQUIRE(step);
    REQUIRE(step->stop());
    CHECK_FALSE(producer.accept(step));
    CHECK_FALSE(producer.reject(step, "late failure"));
    CHECK(producer.submit("job", 1).step == step);
    CHECK(step->status() == StepStatus::Stop);
    CHECK(producer.submit("job", 2).admission == Admission::Closed);
}

TEST_CASE("Event producer shutdown cancels outstanding work") {
    std::shared_ptr<EventStep> step;
    {
        EventProducer producer;
        step = producer.submit("job", 1).step;
        REQUIRE(step);
        SECTION("Explicit shutdown before decode") {
            producer.shutdown();
            CHECK_FALSE(producer.accept(step));
            CHECK(producer.submit("job", 2).admission == Admission::Closed);
        }
        SECTION("Listener destroyed during inspection") {
            REQUIRE(producer.accept(step));
            REQUIRE(step->presented());
        }
    }
    CHECK(step->status() == StepStatus::Cancelled);
}

TEST_CASE("Event producer remembers the final response after disconnect") {
    EventProducer producer;
    const auto first = producer.submit("job", 1);
    REQUIRE(producer.accept(first.step));
    REQUIRE(first.step->presented());
    SECTION("Stop") { REQUIRE(first.step->stop()); }
    SECTION("Next") { REQUIRE(first.step->next()); }
    producer.shutdown();
    const auto retry = producer.submit("job", 1);
    CHECK(retry.admission == Admission::Retry);
    CHECK(retry.step == first.step);
    CHECK(producer.submit("job", 2).admission == Admission::Closed);
}
