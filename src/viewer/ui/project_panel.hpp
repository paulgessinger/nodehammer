#pragma once

#include "ui_context.hpp"

namespace nodehammer::viewer::ui {

void renderBasicProject(const ViewerUiContext &ctx, const UiActions &actions);
void renderProjectPanel(bool *open, const ViewerUiContext &ctx, const UiActions &actions);

} // namespace nodehammer::viewer::ui
