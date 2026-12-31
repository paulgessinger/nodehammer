#pragma once

// Re-export the Font Awesome ICON_FA_* macros for viewer UI code.
#include <IconsFontAwesome7.h>

namespace nodehammer::viewer::ui::icon_font {

/// Merge the Font Awesome glyphs once per base font, outside a frame.
void mergeIntoLastFont();

} // namespace nodehammer::viewer::ui::icon_font
