#pragma once

#include "ui/menu_bar.hpp"

#import <Cocoa/Cocoa.h>

@interface NodehammerToolbar : NSObject <NSToolbarDelegate> {
  @public
    nodehammer::viewer::ui::NativeMenu menu;
}
- (instancetype)initWithWindow:(NSWindow *)window;
@end
