#include <viewer/event_track_path.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

using namespace nodehammer;
using namespace nodehammer::viewer;
using Catch::Approx;
using nodehammer::detail::EventTrack;

namespace {

// For |q| = 1 and pT = 1 GeV/c, a transverse radius of 1000 mm.
constexpr double field = 1. / 0.299792458;

EventTrack seed(Vec3 momentum, double charge = 1.) {
    EventTrack track;
    track.charge = charge;
    track.reference = TrackParameters{.momentum = momentum};
    return track;
}

} // namespace

TEST_CASE("Track path preserves supplied samples independently of the fit") {
    auto track = seed({1., 0., 0.});
    track.trajectory = {{1., 2., 3.}, {1., 2., 3.}, {4., 5., 6.}};
    auto &states = track.states.emplace();
    states.emplace_back().parameters = TrackParameters{};
    states.emplace_back().parameters = TrackParameters{.position = {2., 3., 4.}};
    const auto path = trackPath(track, field, 1000., 1000.);
    CHECK(path.kind == TrackPathKind::Supplied);
    CHECK(path.points == track.trajectory);
}

TEST_CASE("Track path interpolates global states in traversal order with fitted tangents") {
    auto track = seed({0., 0., 1.});
    const TrackParameters a{.position = {10., 0., 0.}, .momentum = Vec3{2., 2., 0.}};
    const TrackParameters b{.position = {110., 0., 0.}, .direction = Vec3{1., -1., 0.}};
    auto &states = track.states.emplace();
    states.emplace_back().parameters = a;
    states.emplace_back().parameters = TrackParameters{.position = a.position};
    states.emplace_back().flags = {.hole = true};
    states.emplace_back().parameters = b;
    const auto path = trackPath(track, field, 1000., 1000.);
    REQUIRE(path.kind == TrackPathKind::Interpolated);
    REQUIRE(path.points.size() > 2);
    CHECK(path.points.front() == a.position);
    CHECK(path.points.back() == b.position);
    const auto &p = path.points.at(1);
    CHECK(p[0] > a.position[0]);
    CHECK(p[1] / (p[0] - a.position[0]) > 0.75);
    CHECK(path.points.at(path.points.size() / 2)[1] == Approx(25. / std::sqrt(2.)).margin(0.1));
    CHECK(trackPath(track, 0., 1., 1.).points == path.points);

    std::ranges::reverse(states);
    const auto reverse = trackPath(track, field, 1000., 1000.);
    REQUIRE(reverse.points.size() == path.points.size());
    for (auto it = reverse.points.rbegin(), end = reverse.points.rend(); it != end; ++it) {
        const auto &forward =
            path.points.at(static_cast<std::size_t>(it - reverse.points.rbegin()));
        CHECK((*it)[0] == Approx(forward[0]));
        CHECK((*it)[1] == Approx(forward[1]));
    }
}

TEST_CASE("Track path handles missing tangents, repeated crossings and invalid positions") {
    EventTrack track;
    auto &states = track.states.emplace();
    const TrackParameters a{.position = {0., 10., 0.}};
    const TrackParameters b{.position = {50., 10., 0.}, .momentum = Vec3{}};
    const TrackParameters c{.position = {50., 20., 0.}};
    states.emplace_back().parameters = a;
    states.emplace_back().parameters = a;
    CHECK(trackPath(track, field, 100., 100.).kind == TrackPathKind::None);
    states.emplace_back().parameters = b;
    states.emplace_back().parameters = c;
    const auto path = trackPath(track, field, 100., 100.);
    CHECK(path.kind == TrackPathKind::Interpolated);
    const std::vector<Vec3> expected{a.position, b.position, c.position};
    CHECK(path.points == expected);
    states.at(2).parameters =
        TrackParameters{.position = {std::numeric_limits<double>::max(), 0., 0.}};
    CHECK(trackPath(track, field, 100., 100.).kind == TrackPathKind::None);
}

TEST_CASE("Track path bends an isolated seed to the first barrel or endcap crossing") {
    auto track = seed({1., 0., 0.});
    const auto path = trackPath(track, field, 1000., 1000.);
    REQUIRE(path.kind == TrackPathKind::Extrapolated);
    REQUIRE(path.points.size() > 2);
    CHECK(path.points.front() == Vec3{});
    CHECK(path.points.back()[0] == Approx(500. * std::sqrt(3.)));
    CHECK(path.points.back()[1] == Approx(-500.));
    for (const auto &p : path.points) {
        CHECK(std::hypot(p[0], p[1] + 1000.) == Approx(1000.));
    }
    const auto reversed = trackPath(track, -field, 1000., 1000.);
    REQUIRE_FALSE(reversed.points.empty());
    CHECK(reversed.points.back()[1] == Approx(500.));
    const auto end = trackPath(seed({1., 0., -1.}, -1.), field, 2000., 500. * std::numbers::pi);
    REQUIRE_FALSE(end.points.empty());
    CHECK(end.points.back()[0] == Approx(1000.));
    CHECK(end.points.back()[1] == Approx(1000.));
    CHECK(end.points.back()[2] == Approx(-500. * std::numbers::pi));
}

TEST_CASE("Track path bounds looping seeds and handles delayed barrel exits") {
    auto track = seed({-0.18, 0., 0.});
    const auto loop = trackPath(track, field, 1000., 1000.);
    REQUIRE(loop.points.size() > 2);
    CHECK(loop.points.size() <= 257);
    CHECK(loop.points.back()[0] == Approx(0.).margin(1.e-9));
    CHECK(loop.points.back()[1] == Approx(0.).margin(1.e-9));
    std::get<TrackParameters>(track.reference).position = {900., 0., 0.};
    const auto exit = trackPath(track, field, 1000., 1000.);
    REQUIRE_FALSE(exit.points.empty());
    const auto &p = exit.points.back();
    CHECK(p[0] > 900.); // after half a turn
    CHECK(std::hypot(p[0], p[1]) == Approx(1000.));
}

TEST_CASE("Track path keeps straight rays straight and never guesses a momentum or pivot") {
    const auto neutral = trackPath(seed({1., 0., 0.}, 0.), field, 1000., 1000.);
    REQUIRE(neutral.points.size() == 2);
    CHECK(neutral.points.back()[0] == Approx(1000.));
    const auto axial = trackPath(seed({0., 0., -1.}), field, 1000., 1000.);
    REQUIRE(axial.points.size() == 2);
    CHECK(axial.points.back()[2] == Approx(-1000.));

    EventTrack track;
    track.charge = 1.;
    track.pt = 3.;
    track.reference = nodehammer::detail::PhoenixTrackParameters{};
    CHECK(trackPath(track, field, 1000., 1000.).kind == TrackPathKind::None);
    track.reference = TrackParameters{.position = {30., 0., 0.}, .direction = Vec3{-1., 0., 0.}};
    CHECK(trackPath(track, field, 1000., 1000.).kind == TrackPathKind::None);
    const auto straight = trackPath(track, 0., 1000., 1000.);
    REQUIRE(straight.points.size() == 2);
    CHECK(straight.points.back()[0] == Approx(-1000.));
    auto &states = track.states.emplace();
    states.emplace_back().parameters = TrackParameters{.momentum = Vec3{1., 0., 0.}};
    CHECK(trackPath(track, field, 1000., 1000.).kind == TrackPathKind::None);
    track.reference = std::monostate{};
    CHECK(trackPath(track, field, 1000., 1000.).kind == TrackPathKind::Extrapolated);
    states.front().location = StateLocation::LastHit;
    CHECK(trackPath(track, field, 1000., 1000.).kind == TrackPathKind::None);
}

TEST_CASE("Track path shares a tangent even across a gap in a curl") {
    EventTrack track;
    auto &states = track.states.emplace();
    for (double degrees : {0., 200., 240.}) {
        const double a = degrees * std::numbers::pi / 180.;
        states.emplace_back().parameters =
            TrackParameters{.position = {100. * std::cos(a), 100. * std::sin(a), 0.},
                            .direction = Vec3{-std::sin(a), std::cos(a), 0.}};
    }
    const auto middle = std::get<TrackParameters>(states.at(1).parameters);
    for (int pass = 0; pass < 2; ++pass) {
        const auto path = trackPath(track, field, 1000., 1000.);
        const auto it = std::ranges::find(path.points, middle.position);
        REQUIRE(it != path.points.end());
        REQUIRE(it != path.points.begin());
        REQUIRE(std::next(it) != path.points.end());
        const auto along = [&](const Vec3 &p) {
            return (p[0] - middle.position[0]) * middle.direction->at(0) +
                   (p[1] - middle.position[1]) * middle.direction->at(1);
        };
        CHECK(along(*std::prev(it)) * along(*std::next(it)) < 0.);
        std::ranges::reverse(states);
    }
}

TEST_CASE("Measurement links alone do not displace a global initial estimate") {
    auto track = seed({1., 0., 0.});
    auto &states = track.states.emplace();
    states.emplace_back().flags = {.measurement = true};
    states.emplace_back().flags = {.hole = true};
    CHECK(trackPath(track, field, 1000., 1000.).kind == TrackPathKind::Extrapolated);
    states.emplace_back().parameters = nodehammer::detail::HelixParameters{};
    CHECK(trackPath(track, field, 1000., 1000.).kind == TrackPathKind::None);
}

TEST_CASE("Display interpolation prefers accepted measurement estimates and can show all states") {
    EventTrack track;
    auto &states = track.states.emplace();
    const auto append = [&](const Vec3 &position, StateFlags flags) {
        auto &state = states.emplace_back();
        state.parameters = TrackParameters{.position = position, .direction = Vec3{1., 0., 0.}};
        state.flags = flags;
    };
    append({0., 0., 0.}, {.measurement = true, .material = true});
    append({20., 80., 0.}, {.material = true});
    append({30., 10., 0.}, {.hole = true});
    append({40., 20., 0.}, {.measurement = true, .outlier = true});
    // A single accepted measurement cannot define the curve.
    CHECK(trackPath(track, field, 1000., 1000.).kind == TrackPathKind::Interpolated);
    append({60., 0., 0.}, {.measurement = true});
    const auto preferred = trackPath(track, field, 1000., 1000.);
    CHECK(preferred.kind == TrackPathKind::Measurements);
    const std::vector<Vec3> expected{{0., 0., 0.}, {60., 0., 0.}};
    CHECK(preferred.points == expected);
    const auto all = trackPath(track, field, 1000., 1000., true);
    CHECK(all.kind == TrackPathKind::Interpolated);
    for (const auto &state : states) {
        const auto &p = std::get<TrackParameters>(state.parameters).position;
        CHECK(std::ranges::find(all.points, p) != all.points.end());
    }
}
