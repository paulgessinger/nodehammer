// Apple Objective-C++ flavour of sokol_impl.c. Same combined SOKOL_IMPL TU,
// compiled as Objective-C++ so sokol_app's AppKit and sokol_gfx's Metal
// backend can use Objective-C messaging.
#define SOKOL_IMPL
#include "sokol_app.h"
#include "sokol_gfx.h"
#include "sokol_glue.h"
#include "sokol_log.h"
#include "sokol_time.h"

#include "macos_capture.hpp"

namespace nodehammer::viewer::platform {

void watchScreenshotFrames() {
    // A window can report itself visible while its CADisplayLink never
    // fires. Even the init callback depends on the first frame, so arm
    // this on the main run loop before sapp_run. Only viewer shot uses it.
    __block uint64_t previousFrame = 0;
    auto checkFrames = ^(NSTimer *) {
      if (!sapp_isvalid()) {
          return;
      }
      const uint64_t current = sapp_frame_count();
      if (current == previousFrame && !_sapp_macos_mtl_is_obscured()) {
          // Use Sokol's existing offscreen frame driver, which also
          // bypasses swapchain acquisition. Visibility changes can
          // restart the display link, so keep watching until exit.
          _sapp_macos_mtl_stop_display_link();
          _sapp_macos_mtl_start_obscured_timer();
      }
      previousFrame = current;
    };
    [NSTimer scheduledTimerWithTimeInterval:0.5 repeats:YES block:checkFrames];
}

} // namespace nodehammer::viewer::platform
