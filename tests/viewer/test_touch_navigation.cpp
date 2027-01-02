#include <viewer/touch_navigation.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>

using namespace nodehammer::viewer;
using namespace std::chrono_literals;

TEST_CASE("Touch navigation distinguishes local double taps from slow or distant taps") {
    TouchNavigation touch;
    auto now = TouchNavigation::Clock::time_point{};
    const auto tap = [&](glm::vec2 point, bool expect_double) {
        touch.begin(std::array{point}, now);
        now += 60ms;
        const auto result = touch.end({}, point, now);
        REQUIRE(result);
        CHECK(result->position == point);
        CHECK(result->double_tap == expect_double);
    };

    tap({10, 10}, false);
    tap({15, 20}, true);
    tap({10, 10}, false);
    tap({100, 100}, false);
    now += 500ms;
    tap({100, 100}, false);
    touch.cancel();
    tap({100, 100}, false);
}

TEST_CASE("Touch navigation rejects picks after orbit, long presses and cancellation") {
    TouchNavigation touch;
    const auto now = TouchNavigation::Clock::time_point{};
    const std::array start{glm::vec2{10, 10}};
    touch.begin(start, now);
    CHECK(touch.move(std::array{glm::vec2{12, 14}}).orbit == glm::vec2(0));
    CHECK(touch.move(std::array{glm::vec2{30, 10}}).orbit == glm::vec2(20, 0));
    CHECK(touch.move(std::array{glm::vec2{32, 11}}).orbit == glm::vec2(2, 1));
    CHECK(touch.move(start).orbit == glm::vec2(-22, -1));
    CHECK_FALSE(touch.end({}, start.front(), now + 100ms));

    touch.begin(start, now);
    CHECK_FALSE(touch.end({}, {50, 50}, now + 50ms));
    touch.begin(start, now);
    CHECK_FALSE(touch.end({}, start.front(), now + 1s));
    touch.begin(start, now);
    touch.cancel();
    CHECK(touch.move(std::array{glm::vec2{40, 10}}).orbit == glm::vec2(0));
    CHECK_FALSE(touch.end({}, start.front(), now + 10ms));
}

TEST_CASE("Touch navigation combines pinch and pan without orbit or selection") {
    TouchNavigation touch;
    const std::array one{glm::vec2{10, 10}};
    touch.begin(one);
    touch.begin(std::array{one.front(), glm::vec2{50, 10}});
    // Double the separation, move the midpoint and reverse contact order.
    const auto pinch = touch.move(std::array{glm::vec2{80, 5}, glm::vec2{0, 5}});
    CHECK(pinch.pan == glm::vec2(10, -5));
    CHECK(pinch.zoom == 0.5f);
    CHECK(pinch.orbit == glm::vec2(0));
    const auto pan = touch.move(std::array{glm::vec2{10, 10}, glm::vec2{90, 10}});
    CHECK(pan.pan == glm::vec2(10, 5));
    CHECK(pan.zoom == 1.f);
    CHECK_FALSE(touch.end(one, {90, 10}));
    CHECK(touch.move(one).orbit == glm::vec2(0));
    CHECK_FALSE(touch.end({}, one.front()));
}

TEST_CASE("Cancelling a scene gesture drops late pinch events and resets tap history") {
    TouchNavigation touch;
    const auto now = TouchNavigation::Clock::time_point{};
    const std::array one{glm::vec2{10, 10}};
    touch.begin(one, now);
    REQUIRE(touch.end({}, one.front(), now + 10ms));

    touch.begin(std::array{one.front(), glm::vec2{30, 10}}, now + 20ms);
    touch.cancel();
    // A focus change can cancel navigation before the fingers lift.
    const auto motion = touch.move(std::array{one.front(), glm::vec2{50, 10}});
    CHECK(motion.pan == glm::vec2(0));
    CHECK(motion.zoom == 1.f);
    CHECK_FALSE(touch.end(one, {50, 10}, now + 30ms));
    CHECK_FALSE(touch.end({}, one.front(), now + 40ms));

    touch.begin(one, now + 50ms);
    const auto tap = touch.end({}, one.front(), now + 60ms);
    REQUIRE(tap);
    CHECK_FALSE(tap->double_tap);
}

TEST_CASE("Touch navigation rebases around extra or coincident fingers") {
    TouchNavigation touch;
    const std::array pair{glm::vec2{10, 10}, glm::vec2{10, 10}};
    const std::array three{pair.front(), pair.back(), glm::vec2{20, 20}};
    touch.begin(pair);
    const std::array spread{glm::vec2{50, 50}, glm::vec2{70, 50}};
    CHECK(touch.move(spread).zoom == 1.f);
    CHECK(touch.move(pair).zoom == 1.f);
    touch.begin(three);
    const auto ignored = touch.move(three);
    CHECK(ignored.orbit == glm::vec2(0));
    CHECK(ignored.pan == glm::vec2(0));
    CHECK(ignored.zoom == 1.f);
    CHECK_FALSE(touch.end(spread, {20, 20}));
    CHECK(touch.move(spread).pan == glm::vec2(0));
    CHECK_FALSE(touch.end({}, spread.front()));
}
