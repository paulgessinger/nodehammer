#pragma once
#include "ui_context.hpp"

namespace nodehammer::viewer::ui {
void renderHierarchy(UiState &state, const ViewerUiContext &ctx, const UiActions &actions);
void renderGeometryPanel(UiState &state, const ViewerUiContext &ctx, const UiActions &actions);
} // namespace nodehammer::viewer::ui
