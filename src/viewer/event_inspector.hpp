#pragma once

#include <viewer/event_render_data.hpp>

#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace nodehammer::viewer {

/// Layer visibility and energy cut, independent of available geometry.
[[nodiscard]] bool eventRowVisible(const EventRenderData &data, EventSelection selection);

using EventFields = std::vector<std::pair<std::string, std::string>>;

/// One line for a visible tree row, without formatting links or attributes.
[[nodiscard]] std::string eventRowLabel(const EventRenderData &data, EventSelection selection);

/// Describe the original event row, independent of drawing scale and cuts.
/// An absent event or out-of-range selection yields no fields.
[[nodiscard]] EventFields inspectEvent(const EventRenderData &data, EventSelection selection);

struct TrackStateInspection {
    std::size_t index{}, count{};
    EventFields fields;
    std::optional<EventSelection> hit;
};

/// Format just one zero-based state. Missing states and non-track rows have no inspection.
[[nodiscard]] std::optional<TrackStateInspection>
inspectTrackState(const EventRenderData &data, EventSelection selection, std::size_t index);

} // namespace nodehammer::viewer
