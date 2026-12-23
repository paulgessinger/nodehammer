#pragma once

#include <viewer/event_render_data.hpp>

#include <string>
#include <utility>
#include <vector>

namespace nodehammer::viewer {

using EventFields = std::vector<std::pair<std::string, std::string>>;

/// Describe the original event row, independent of drawing scale and cuts.
/// An absent event or out-of-range selection yields no fields.
[[nodiscard]] EventFields inspectEvent(const EventRenderData &data, EventSelection selection);

} // namespace nodehammer::viewer
