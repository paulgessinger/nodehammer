#pragma once

// Re-exports the FA7 ICON_FA_* macros so any UI translation unit can include
// just this header to use icon glyphs — no need to know about the vendored
// third_party/fontawesome7/ path.
#include <IconsFontAwesome7.h>

namespace nodehammer::viewer::ui::icon_font {

/// Merge the vendored Font Awesome glyphs once per base font, outside a frame.
void mergeIntoLastFont();

} // namespace nodehammer::viewer::ui::icon_font
