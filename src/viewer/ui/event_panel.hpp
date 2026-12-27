#pragma once
#include "ui_context.hpp"

namespace nodehammer::viewer::ui {

/// True while the producer controls navigation through the events.
bool renderLiveControls(const ViewerUiContext &ctx, const UiActions &actions);
void renderEventPanel(bool *open, const ViewerUiContext &ctx, const UiActions &actions);

} // namespace nodehammer::viewer::ui
