#include <viewer/event_track_path.hpp>

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <optional>

namespace nodehammer::viewer {
namespace {

using Point = glm::dvec3;
constexpr double kTolerance = 0.1; // mm

Point point(const Vec3 &p) { return {p[0], p[1], p[2]}; }

double norm(Point p) { return std::hypot(p.x, p.y, p.z); }

std::optional<Point> tangent(const TrackParameters &state) {
    const auto &v = state.momentum ? state.momentum : state.direction;
    if (v) {
        const Point p = point(*v);
        const double length = norm(p);
        if (length > 0. && std::isfinite(length)) {
            return p / length;
        }
    }
    return std::nullopt;
}

// For n equal intervals the linear interpolation error is at most
// max |P''(t)| / (8 n^2), t in [0,1]. Bound the expansion of sparse input.
int subdivisions(double acceleration, int limit) {
    const double n = std::ceil(std::sqrt(acceleration / (8. * kTolerance)));
    return static_cast<int>(std::clamp(n, 1., static_cast<double>(limit)));
}

void interpolate(std::vector<Vec3> &points, const TrackParameters &a, const TrackParameters &b,
                 double sign) {
    const Point start = point(a.position);
    const Point chord = point(b.position) - start;
    const double length = norm(chord);
    // Chord-length Hermite derivatives. A missing tangent follows the chord.
    const auto correction = [&](const TrackParameters &state) -> Point {
        if (const auto t = tangent(state)) {
            return *t * (sign * length) - chord;
        }
        return Point{0.};
    };
    const Point u = correction(a), v = correction(b);
    // The second derivative is linear. Bounding both endpoints also catches
    // S-shaped segments whose midpoint lies exactly on the chord.
    const int count = subdivisions(2. * std::max(norm(2. * u + v), norm(u + 2. * v)), 32);
    for (int i = 1; i < count; ++i) {
        const double t = static_cast<double>(i) / count;
        const Point p = start + t * chord + t * (1. - t) * ((1. - t) * u - t * v);
        points.push_back({p.x, p.y, p.z});
    }
    points.push_back(b.position);
}

// First intersection with the barrel, measured along the 3D helix. In the
// transverse plane substitute h = 2 tan(omega s/2) / omega into |p(s)|^2 = R^2.
// The resulting quadratic a h^2 + 2 b h + c = 0 avoids subtracting two very
// large radii for nearly straight tracks. atan2 keeps exits past half a turn.
double barrelExit(Point p, Point u, double omega, double radius) {
    const double c = p.x * p.x + p.y * p.y - radius * radius;
    const double b = p.x * u.x + p.y * u.y;
    const double a = u.x * u.x + u.y * u.y + omega * (p.y * u.x - p.x * u.y + omega * c / 4.);
    const double disc = b * b - a * c;
    if (disc < 0.) {
        return 2. * std::numbers::pi / std::abs(omega); // contained orbit, show one turn
    }
    const double root = std::sqrt(disc);
    const double denom = b < 0. ? -a * c / (root - b) : root + b;
    if (omega == 0.) {
        return denom > 0. ? -c / denom : std::numeric_limits<double>::infinity();
    }
    return 2. * std::atan2(-c * std::abs(omega) / 2., denom) / std::abs(omega);
}

TrackPath extrapolate(const TrackParameters &seed, std::optional<double> charge, double field_z,
                      double radius, double endcap_z) {
    const Point start = point(seed.position);
    const auto direction = tangent(seed);
    if (!direction || !(std::hypot(start.x, start.y) < radius && std::abs(start.z) < endcap_z) ||
        !(radius < 1.e18 && endcap_z < 1.e18) || !std::isfinite(field_z)) {
        return {};
    }
    const Point u = *direction;
    double omega = 0.;
    if (field_z != 0. && (u.x != 0. || u.y != 0.)) {
        if (!charge || (*charge != 0. && !seed.momentum)) {
            return {};
        }
        if (*charge != 0.) {
            // d(phi)/ds in rad/mm for GeV/c. A positive charge moving along
            // +x bends toward -y in a positive axial field.
            omega = -0.000299792458 * *charge * field_z / norm(point(*seed.momentum));
        }
    }
    double distance = barrelExit(start, u, omega, radius);
    if (u.z != 0.) {
        const double end = std::copysign(endcap_z, u.z);
        distance = std::min(distance, (end - start.z) / u.z);
    }
    const double angle = omega * distance;
    if (!(distance > 0.) || !std::isfinite(angle)) {
        return {};
    }
    const double acceleration = std::abs(angle) * distance * std::hypot(u.x, u.y);
    const int count = std::max(subdivisions(acceleration, 256),
                               static_cast<int>(std::ceil(std::abs(angle) / 0.2)));
    TrackPath path{TrackPathKind::Extrapolated, {seed.position}};
    for (int i = 1; i <= count; ++i) {
        const double s = distance * (static_cast<double>(i) / count);
        // Midpoint direction times chord length, stable down to zero bend.
        const double half = omega * s / 2.;
        const double chord = half == 0. ? s : s * std::sin(half) / half;
        const double x = chord * std::cos(half), y = chord * std::sin(half);
        path.points.push_back(
            {start.x + x * u.x - y * u.y, start.y + x * u.y + y * u.x, start.z + s * u.z});
    }
    return path;
}

} // namespace

TrackPath trackPath(const detail::EventTrack &track, double field_z, double barrel_radius,
                    double endcap_z, bool all_states) {
    if (track.trajectory.size() >= 2) {
        return {TrackPathKind::Supplied, track.trajectory};
    }
    const auto *seed = std::get_if<TrackParameters>(&track.reference);
    if (track.states && !track.states->empty()) {
        // Fit estimates on passive material surfaces need not lie on the
        // measured arc. Prefer fitted positions on accepted measurements,
        // never the raw hit coordinates. Retain all states for inspection.
        const TrackParameters *first_measurement = nullptr;
        bool measurements = false;
        if (!all_states) {
            for (const auto &state : *track.states) {
                if (state.flags.measurement && !state.flags.outlier && !state.flags.hole) {
                    if (const auto *p = std::get_if<TrackParameters>(&state.parameters)) {
                        if (first_measurement && first_measurement->position != p->position) {
                            measurements = true;
                            break;
                        }
                        first_measurement = p;
                    }
                }
            }
        }
        std::vector<const TrackParameters *> positions;
        bool local_estimate = false;
        for (const auto &state : *track.states) {
            if (measurements &&
                (!state.flags.measurement || state.flags.outlier || state.flags.hole)) {
                continue;
            }
            const auto *p = std::get_if<TrackParameters>(&state.parameters);
            if (!p) {
                local_estimate |= std::holds_alternative<detail::HelixParameters>(state.parameters);
                continue; // An element link or a local pivot has no global position.
            }
            if (!(norm(point(p->position)) < 1.e18)) {
                return {}; // Outside the renderer's domain. Do not bridge invalid data.
            }
            if (!positions.empty() && positions.back()->position == p->position) {
                if (!tangent(*positions.back())) {
                    positions.back() = p;
                }
            } else {
                positions.push_back(p);
            }
        }
        if (positions.size() >= 2) {
            // State traversal may oppose the momentum. Choose its orientation
            // once so a large gap in a curl cannot flip a shared tangent.
            double alignment = 0.;
            for (std::size_t i = 1; i < positions.size(); ++i) {
                const auto &a = *positions[i - 1];
                const auto &b = *positions[i];
                const auto chord = point(b.position) - point(a.position);
                alignment += glm::dot(chord, tangent(a).value_or(Point{0.}) +
                                                 tangent(b).value_or(Point{0.}));
            }
            const double sign = alignment < 0. ? -1. : 1.;
            TrackPath path{measurements ? TrackPathKind::Measurements : TrackPathKind::Interpolated,
                           {positions.front()->position}};
            for (std::size_t i = 1; i < positions.size(); ++i) {
                interpolate(path.points, *positions[i - 1], *positions[i], sign);
            }
            return path;
        }
        if (local_estimate) {
            return {};
        }
        // Measurement links without estimates leave an initial reference
        // usable. A lone last-hit estimate is not an initial parameter.
        if (!positions.empty()) {
            if (seed || track.states->size() != 1 ||
                track.states->front().location == StateLocation::LastHit ||
                track.states->front().location == StateLocation::Calorimeter) {
                return {};
            }
            seed = positions.front();
        }
    }
    if (!seed || !track.trajectory.empty()) {
        return {};
    }
    return extrapolate(*seed, track.charge, field_z, barrel_radius, endcap_z);
}

} // namespace nodehammer::viewer
