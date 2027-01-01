#pragma once

#import <Cocoa/Cocoa.h>

// The pinned Sokol implementation declares this delegate privately in
// sokol_app.h. Extend only that class and leave its launch and cleanup intact.
@interface _sapp_macos_app_delegate : NSObject <NSApplicationDelegate>
@end
