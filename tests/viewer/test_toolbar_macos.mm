#import <viewer/toolbar_macos.h>

#include <catch2/catch_test_macros.hpp>

using namespace nodehammer::viewer::ui;

TEST_CASE("macOS toolbar leaves the scene full size and file commands in the menu bar") {
    @autoreleasepool {
        [NSApplication sharedApplication];
        NSMenu *previous = [[NSApp.mainMenu retain] autorelease];
        NSMenu *main = [[[NSMenu alloc] init] autorelease];
        [main addItemWithTitle:@"Nodehammer" action:nil keyEquivalent:@""].submenu =
            [[[NSMenu alloc] initWithTitle:@"Nodehammer"] autorelease];
        NSApp.mainMenu = main;
        @try {
            // Keep the window offscreen. AppKit can lay out the content and
            // dispatch menu selections without a display link or Metal device.
            NSWindow *window = [[[NSWindow alloc]
                initWithContentRect:NSMakeRect(0, 0, 800, 560)
                          styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskResizable
                            backing:NSBackingStoreBuffered
                              defer:NO] autorelease];
            NodehammerToolbar *toolbar =
                [[[NodehammerToolbar alloc] initWithWindow:window] autorelease];
            ViewerMenu items;
            items.open = {{MenuCommand::OpenFiles, "Open files..."}};
            items.save = {{MenuCommand::SaveArchive, "Save archive", false}};
            items.modes = {{MenuCommand::Explore, "Explore", true, true},
                           {MenuCommand::Workspace, "Workspace"}};
            toolbar->menu.update(items, false);
            [window.contentView.superview layoutSubtreeIfNeeded];
            CHECK(window.titlebarAppearsTransparent);
            CHECK((window.collectionBehavior & NSWindowCollectionBehaviorFullScreenPrimary) != 0);
            CHECK(NSHeight(window.contentView.bounds) == NSHeight(window.frame));
            CHECK(NSHeight(window.contentLayoutRect) < NSHeight(window.contentView.bounds));
            for (NSToolbarItem *item in window.toolbar.items) {
                CHECK_FALSE([item isKindOfClass:NSMenuToolbarItem.class]);
            }

            NSMenu *file = [main itemWithTitle:@"File"].submenu;
            REQUIRE(file != nil);
            const NSInteger open =
                [file indexOfItemWithTag:static_cast<NSInteger>(MenuCommand::OpenFiles)];
            const NSInteger save =
                [file indexOfItemWithTag:static_cast<NSInteger>(MenuCommand::SaveArchive)];
            REQUIRE(open >= 0);
            REQUIRE(save >= 0);
            CHECK([[file itemAtIndex:open].keyEquivalent isEqual:@"o"]);
            CHECK([[file itemAtIndex:save].keyEquivalent isEqual:@"s"]);
            CHECK_FALSE([file itemAtIndex:save].enabled);
            [file performActionForItemAtIndex:open];
            CHECK(toolbar->menu.pending == MenuCommand::OpenFiles);

            items.modes = {{MenuCommand::Present, "Present", true, true},
                           {MenuCommand::Explore, "Explore"}};
            items.save.front().enabled = true;
            toolbar->menu.update(items, false);
            CHECK_FALSE(window.toolbar.visible);
            CHECK_FALSE(window.titlebarAppearsTransparent);
            [file performActionForItemAtIndex:save];
            CHECK(toolbar->menu.pending == MenuCommand::SaveArchive);
            items.modes.front().checked = false;
            items.modes.back().checked = true;
            toolbar->menu.update(items, false);
            CHECK(window.toolbar.visible);
            CHECK(window.titlebarAppearsTransparent);
        } @finally {
            NSApp.mainMenu = previous;
        }
    }
}
