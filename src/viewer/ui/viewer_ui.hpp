#pragma once

#include "ui_context.hpp"

namespace nodehammer::viewer::ui {

bool hasViewerDockspace();
void renderViewerUi(UiState &state, const ViewerUiContext &ctx, const UiActions &actions);
void renderCompactUi(UiState &state, const ViewerUiContext &ctx, const UiActions &actions);

} // namespace nodehammer::viewer::ui
