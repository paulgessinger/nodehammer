#pragma once

#include <viewer/event_render_data.hpp>
#include <viewer/scene_visibility.hpp>

namespace nodehammer::viewer {

struct Camera;
struct Config;

/// Return the source row of the nearest visible event surface at a click.
/// Pixel and viewport use the same units, with (0, 0) at the top left.
/// This intentionally picks through detector geometry. Intersections use
/// the analytic shapes, independent of the renderer's tessellation density.
[[nodiscard]] std::optional<EventSelection> pickEvent(const EventRenderData &event,
                                                      const Camera &camera, const Config &cfg,
                                                      glm::vec2 pixel, glm::vec2 viewport);

/// World bounds for framing the selected row, before screen-space enlargement
/// and clipping. A track can span many segments and a separate marker batch.
[[nodiscard]] std::optional<MeshBounds> eventSelectionBounds(const EventRenderData &event);

} // namespace nodehammer::viewer
