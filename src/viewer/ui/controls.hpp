#pragma once

#include <imgui.h>

#include <span>

namespace nodehammer::viewer::ui {

void applyViewerStyle();
void heading(const char *label);
bool segmented(const char *id, int &selected, std::span<const char *const> labels);
bool toggle(const char *label, bool &value);
bool primaryButton(const char *label, ImVec2 size = {});
bool slider(const char *label, float &value, float min, float max, const char *format);

} // namespace nodehammer::viewer::ui
