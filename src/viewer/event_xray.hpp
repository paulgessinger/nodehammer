#pragma once

#include <viewer/config.hpp>
#include <viewer/event_render_data.hpp>

namespace nodehammer::viewer {

/// X-ray can narrow a batch to the selection, but never expand its visibility.
[[nodiscard]] constexpr EventVisibility occludedVisibility(EventXray mode,
                                                           EventVisibility visibility) {
    if (mode == EventXray::Off || visibility == EventVisibility::Hidden) {
        return EventVisibility::Hidden;
    }
    return mode == EventXray::Selected ? EventVisibility::Selected : visibility;
}

} // namespace nodehammer::viewer
