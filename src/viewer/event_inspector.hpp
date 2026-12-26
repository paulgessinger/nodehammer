#pragma once

#include <viewer/event_render_data.hpp>

#include <algorithm>
#include <cstddef>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace nodehammer::viewer {

/// Selectable in the inspector, independently of selection-only drawing.
[[nodiscard]] bool eventRowVisible(const EventRenderData &data, EventSelection selection);

using EventRows = std::set<std::pair<std::size_t, std::size_t>>;
/// Selected row and its resolved hit/cell links, including state-level links.
[[nodiscard]] EventRows selectedEventRows(const EventRenderData &data, bool outlines = false);

/// Instances are appended in source row order within each shape. Restrict
/// selection-only draws and picks to those slices of the immutable buffer.
template <typename Visit>
void visitEventRanges(const EventBatch &batch, std::size_t layer, EventVisibility visibility,
                      const EventRows &selected, Visit visit) {
    if (visibility == EventVisibility::All) {
        visit(std::size_t{0}, batch.instances.size());
    } else if (visibility == EventVisibility::Selected) {
        auto it = selected.lower_bound({layer, 0});
        for (; it != selected.end() && it->first == layer; ++it) {
            const auto range =
                std::ranges::equal_range(batch.instances, it->second, {}, &EventInstance::row);
            if (!range.empty()) {
                visit(static_cast<std::size_t>(range.begin() - batch.instances.begin()),
                      range.size());
            }
        }
    }
}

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
