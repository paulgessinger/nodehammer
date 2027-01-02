#include <viewer/ui/cloud_chamber.hpp>
#include <viewer/ui/ui_context.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>

using nodehammer::viewer::ui::CloudChamber;

namespace {

bool sameFrame(const CloudChamber &a, const CloudChamber &b) {
    return std::ranges::equal(a.droplets(), b.droplets(), [](const auto &x, const auto &y) {
        return x.x == y.x && x.y == y.y && x.radius == y.radius && x.opacity == y.opacity &&
               x.color == y.color;
    });
}

} // namespace

TEST_CASE("CloudChamber starts populated and keeps the loader readable") {
    CloudChamber chamber(1600, 900);
    REQUIRE_FALSE(chamber.droplets().empty());
    CHECK(std::ranges::all_of(chamber.droplets(), [](const auto &d) {
        const bool center = std::hypot((d.x - 800) / 250, (d.y - 450) / 135) < .75f;
        return d.x >= 0 && d.x < 1600 && d.y >= 0 && d.y < 900 && d.color < 2 && d.radius > 0 &&
               d.opacity > 0 && d.opacity <= (center ? .022f : .55f);
    }));
}

TEST_CASE("CloudChamber evolves at a fixed rate and bounds catch-up after stalls") {
    CloudChamber fast(900, 600);
    auto slow = fast;
    auto paused = fast;
    for (int i = 0; i < 6; ++i) {
        fast.advance(1.f / 60.f);
    }
    CHECK_FALSE(sameFrame(fast, slow));
    slow.advance(.1f);
    paused.advance(12.f);
    CHECK(sameFrame(fast, slow));
    CHECK(sameFrame(fast, paused));
}

TEST_CASE("CloudChamber clicks shuffle all three particles and leave temporary tracks") {
    CloudChamber chamber(800, 600);
    for (int i = 0; i < 2; ++i) {
        const std::array kinds{chamber.click(400, 300), chamber.click(400, 300),
                               chamber.click(400, 300)};
        CHECK(std::ranges::count(kinds, CloudChamber::Kind::Alpha) == 1);
        CHECK(std::ranges::count(kinds, CloudChamber::Kind::Beta) == 1);
        CHECK(std::ranges::count(kinds, CloudChamber::Kind::Gamma) == 1);
    }
    chamber.advance(.1f);
    chamber.advance(.1f);
    for (int color : {1, 2}) {
        CHECK(std::ranges::any_of(chamber.droplets(), [color](const auto &d) {
            return d.color == color && d.opacity > .15f && std::hypot(d.x - 400, d.y - 300) < 60;
        }));
    }
    for (int i = 0; i < 100; ++i) {
        chamber.advance(.1f);
    }
    CHECK(std::ranges::none_of(chamber.droplets(), [](const auto &d) { return d.color == 2; }));
}

TEST_CASE("CloudChamber caps mist even under continuous clicks") {
    CloudChamber chamber(3840, 2160);
    for (int i = 0; i < 30; ++i) {
        for (int j = 0; j < 60; ++j) {
            chamber.click(1920, 1080);
        }
        chamber.advance(.1f);
        CHECK(chamber.droplets().size() <= 11000);
    }
}

TEST_CASE("Explore keeps progress notifications while Present shows progress in the chamber") {
    using namespace nodehammer::viewer::ui;
    UiState state;
    state.chamber.emplace(800, 600);
    CHECK_FALSE(state.showingPresentationLoader());
    state.setMode(DesktopMode::Kiosk);
    CHECK(state.showingPresentationLoader());
    state.chamber.reset();
    CHECK_FALSE(state.showingPresentationLoader());
}
