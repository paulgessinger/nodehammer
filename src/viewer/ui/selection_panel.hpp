#pragma once

#include "ui_context.hpp"

namespace nodehammer::viewer::ui {

/// Right edge of the unobstructed scene in screen coordinates.
void renderSelectionPanel(UiState &state, const ViewerUiContext &ctx, const UiActions &actions,
                          float scene_right);

} // namespace nodehammer::viewer::ui
