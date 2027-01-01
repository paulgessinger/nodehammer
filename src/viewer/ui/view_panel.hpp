#pragma once

#include "ui_context.hpp"

namespace nodehammer::viewer::ui {

/// Draw the contents of the caller's View or Cut popup.
void renderBasicView(const ViewerUiContext &ctx, const UiActions &actions);
void renderBasicCut(const ViewerUiContext &ctx, const UiActions &actions);

void renderViewPanel(bool *open, const ViewerUiContext &ctx, const UiActions &actions);

} // namespace nodehammer::viewer::ui
