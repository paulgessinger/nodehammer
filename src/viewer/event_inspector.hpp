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
/// Include linked hits and cells for outlines and selected X-ray. Otherwise
/// follow only the links needed to apply the selected-hit visibility filter.
[[nodiscard]] EventRows selectedEventRows(const EventRenderData &data, bool include_links = false);

/// Instances are appended in source row order within each shape. Restrict
/// selection-only draws and picks to those slices of the immutable buffer.
template <typename Visit>
void visitEventRanges(const EventBatch &batch, std::size_t layer, EventVisibility visibility,
                      const EventRows &selected, Visit visit) {
    if (visibility == EventVisibility::All) {
        visit(std::size_t{0}, batch.instances.size());
    } else if (visibility == EventVisibility::Selected) {
        // A cluster may link thousands of consecutive cells. Split a draw only
        // when an unselected instance separates two runs in this shape's buffer.
        auto next = batch.instances.begin();
        auto first = next;
        const auto flush = [&] {
            if (first != next) {
                visit(static_cast<std::size_t>(first - batch.instances.begin()),
                      static_cast<std::size_t>(next - first));
            }
        };
        auto it = selected.lower_bound({layer, 0});
        for (; it != selected.end() && it->first == layer && next != batch.instances.end(); ++it) {
            if (next->row < it->second) {
                flush();
                next = std::ranges::lower_bound(next, batch.instances.end(), it->second, {},
                                                &EventInstance::row);
                first = next;
            }
            while (next != batch.instances.end() && next->row == it->second) {
                ++next;
            }
        }
        flush();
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
