#pragma once

#include <event/event_data.hpp>

#include <vector>

namespace nodehammer::viewer {

enum class TrackPathKind { None, Supplied, Interpolated, Measurements, Extrapolated };

struct TrackPath {
    TrackPathKind kind{};
    std::vector<Vec3> points;
};

/// Curves and markers share one policy. Some producers omit state flags entirely.
[[nodiscard]] bool measurementStatesOnly(const detail::EventTrack &track, bool all_states);

[[nodiscard]] constexpr bool acceptedMeasurement(StateFlags flags) {
    return flags.measurement && !flags.outlier && !flags.hole;
}

/// Display samples only. The uniform axial field (tesla) and nominal envelope
/// (mm) apply exclusively to tracks with just one global initial estimate.
[[nodiscard]] TrackPath trackPath(const detail::EventTrack &track, double field_z,
                                  double barrel_radius, double endcap_z, bool all_states = false);

} // namespace nodehammer::viewer
