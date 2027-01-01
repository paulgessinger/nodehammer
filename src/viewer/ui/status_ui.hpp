#pragma once

#include "ui_context.hpp"

namespace nodehammer::viewer::ui {

void renderProjectStatus(const ViewerUiContext &ctx);
void renderLoadingScreen(UiState &state, const ViewerUiContext &ctx);
void renderStatusWindow(bool *open, const ViewerUiContext &ctx, const UiActions &actions);

} // namespace nodehammer::viewer::ui
