#pragma once
#include "ui_context.hpp"

namespace nodehammer::viewer::ui {

/// True while the producer controls navigation through the events.
bool renderLiveControls(const ViewerUiContext &ctx, const UiActions &actions);
void renderEventOrigin(const ViewerUiContext &ctx, const UiActions &actions);
void renderCollisionControls(const ViewerUiContext &ctx, const UiActions &actions, bool live);
/// Inline navigation and collision playback for a loaded, non-live source.
void renderEventTransport(const ViewerUiContext &ctx, const UiActions &actions);
void renderBasicEvents(const ViewerUiContext &ctx, const UiActions &actions);
void renderEventPanel(bool *open, const ViewerUiContext &ctx, const UiActions &actions);

} // namespace nodehammer::viewer::ui
