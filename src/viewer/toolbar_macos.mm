#import "toolbar_macos.h"

#include <viewer/toolbar_mark.hpp>

#include <algorithm>

using nodehammer::viewer::ui::MenuCommand;
using nodehammer::viewer::ui::MenuItem;
using nodehammer::viewer::ui::ViewerMenu;

namespace {
NSString *const brandId = @"Nodehammer";
NSString *const privateId = @"Private event";
NSString *const modeId = @"Interface";

NSView *brandView(NSString *title) {
    NSData *data = [NSData dataWithBytes:toolbar_mark length:sizeof(toolbar_mark)];
    NSImage *mark = [[[NSImage alloc] initWithData:data] autorelease];
    mark.size = NSMakeSize(26, 26);
    NSImageView *icon = [NSImageView imageViewWithImage:mark];
    NSTextField *name = [NSTextField labelWithString:title];
    name.font = [NSFont boldSystemFontOfSize:13];
    name.lineBreakMode = NSLineBreakByTruncatingTail;
    [name.widthAnchor constraintLessThanOrEqualToConstant:250].active = YES;
    NSStackView *brand = [NSStackView stackViewWithViews:@[ icon, name ]];
    brand.alignment = NSLayoutAttributeCenterY;
    brand.spacing = 5;
    brand.edgeInsets = NSEdgeInsetsMake(0, 4, 0, 8);
    return brand;
}

NSMenu *addMainMenu(NSString *title) {
    NSMenu *submenu = [[[NSMenu alloc] initWithTitle:title] autorelease];
    [NSApp.mainMenu addItemWithTitle:title action:nil keyEquivalent:@""].submenu = submenu;
    return submenu;
}

NSString *shortcut(MenuCommand command) {
    switch (command) {
    case MenuCommand::OpenFiles:
        return @"o";
    case MenuCommand::SaveArchive:
        return @"s";
    default:
        return @"";
    }
}
} // namespace

@implementation NodehammerToolbar {
    NSToolbar *bar;
    NSWindow *hostWindow; // Owned by Sokol.
    NSMenu *fileMenu;
    NSMenu *viewMenu;
    ViewerMenu current;
    bool blocked;
}

- (instancetype)initWithWindow:(NSWindow *)window {
    self = [super init];
    if (self) {
        hostWindow = window;
        fileMenu = addMainMenu(@"File");
        viewMenu = addMainMenu(@"View");
        bar = [[NSToolbar alloc] initWithIdentifier:@"NodehammerViewer"];
        bar.delegate = self;
        bar.displayMode = NSToolbarDisplayModeIconOnly;
        bar.allowsUserCustomization = NO;
        // Let the scene reach the window edge. AppKit still owns the traffic
        // lights, window dragging and the glass around the toolbar controls.
        window.styleMask |= NSWindowStyleMaskFullSizeContentView;
        window.collectionBehavior |= NSWindowCollectionBehaviorFullScreenPrimary;
        window.titlebarAppearsTransparent = YES;
        window.titleVisibility = NSWindowTitleHidden;
        window.toolbarStyle = NSWindowToolbarStyleUnifiedCompact;
        window.toolbar = bar;
        menu.update = [self](const ViewerMenu &items, bool disabled) {
            [self updateItems:items blocked:disabled];
        };
    }
    return self;
}

- (void)dealloc {
    bar.delegate = nil;
    [bar release];
    [super dealloc];
}

- (NSArray<NSToolbarItemIdentifier> *)toolbarDefaultItemIdentifiers:(NSToolbar *)toolbar {
    return @[ brandId, NSToolbarFlexibleSpaceItemIdentifier, modeId ];
}

- (NSArray<NSToolbarItemIdentifier> *)toolbarAllowedItemIdentifiers:(NSToolbar *)toolbar {
    return @[ brandId, privateId, NSToolbarFlexibleSpaceItemIdentifier, modeId ];
}

- (NSToolbarItem *)toolbar:(NSToolbar *)toolbar
        itemForItemIdentifier:(NSToolbarItemIdentifier)identifier
    willBeInsertedIntoToolbar:(BOOL)flag {
    NSToolbarItem *item = [[[NSToolbarItem alloc] initWithItemIdentifier:identifier] autorelease];
    if ([identifier isEqual:brandId]) {
        // The CLI can supply a custom --title. Keep it in the same row.
        NSString *title = hostWindow.title;
        const bool custom =
            title.length && ![title isEqual:@"nodehammer viewer"] && ![title isEqual:brandId];
        item.view = brandView(custom ? title : brandId);
        item.bordered = NO;
        item.visibilityPriority = NSToolbarItemVisibilityPriorityLow;
    } else if ([identifier isEqual:privateId]) {
        NSTextField *label = [NSTextField labelWithString:privateId];
        label.textColor = NSColor.systemOrangeColor;
        item.view = label;
        item.bordered = NO;
    } else if ([identifier isEqual:modeId]) {
        NSSegmentedControl *modes =
            [NSSegmentedControl segmentedControlWithLabels:@[ @"Explore", @"Workspace" ]
                                              trackingMode:NSSegmentSwitchTrackingSelectOne
                                                    target:self
                                                    action:@selector(switchMode:)];
        modes.segmentStyle = NSSegmentStyleAutomatic;
        modes.accessibilityLabel = modeId;
        item.view = modes;
        item.visibilityPriority = NSToolbarItemVisibilityPriorityHigh;
    }
    item.label = identifier;
    item.autovalidates = NO;
    return item;
}

- (void)selectCommand:(NSMenuItem *)sender {
    menu.pending = static_cast<MenuCommand>(sender.tag);
}

- (void)switchMode:(NSSegmentedControl *)sender {
    menu.pending = static_cast<MenuCommand>([sender tagForSegment:sender.selectedSegment]);
}

- (void)appendItems:(const std::vector<MenuItem> &)items to:(NSMenu *)target {
    target.autoenablesItems = NO;
    for (const auto &entry : items) {
        if (!entry.label) {
            [target addItem:[NSMenuItem separatorItem]];
            continue;
        }
        NSString *label = [NSString stringWithUTF8String:entry.label];
        NSMenuItem *item = [target
            addItemWithTitle:[label stringByReplacingOccurrencesOfString:@"..." withString:@"…"]
                      action:@selector(selectCommand:)
               keyEquivalent:shortcut(entry.command)];
        item.target = self;
        item.tag = static_cast<NSInteger>(entry.command);
        item.enabled = entry.enabled && !blocked;
        item.state = entry.checked ? NSControlStateValueOn : NSControlStateValueOff;
    }
}

- (void)updateItems:(const ViewerMenu &)items blocked:(bool)disabled {
    // Fullscreen already auto-hides the toolbar. Changing its height while
    // tucked away can leave part of it onscreen when leaving Present.
    const bool presenting = std::ranges::any_of(items.modes, [](const auto &entry) {
        return entry.command == MenuCommand::Present && entry.checked;
    });
    const bool showToolbar = !presenting || (hostWindow.styleMask & NSWindowStyleMaskFullScreen);
    if (bar.visible != showToolbar) {
        // Windowed Present needs a draggable title bar when the tools are hidden.
        hostWindow.titlebarAppearsTransparent = showToolbar;
        bar.visible = showToolbar;
    }

    if (current == items && blocked == disabled) {
        return;
    }
    const bool privacyChanged = current.private_event != items.private_event;
    current = items;
    blocked = disabled;

    [fileMenu removeAllItems];
    [self appendItems:items.open to:fileMenu];
    [fileMenu addItem:[NSMenuItem separatorItem]];
    [self appendItems:items.save to:fileMenu];
    [fileMenu addItem:[NSMenuItem separatorItem]];
    [fileMenu addItemWithTitle:@"Close Window" action:@selector(performClose:) keyEquivalent:@"w"];

    [viewMenu removeAllItems];
    [self appendItems:items.modes to:viewMenu];
    if (!items.view.empty()) {
        [viewMenu addItem:[NSMenuItem separatorItem]];
        [self appendItems:items.view to:viewMenu];
    }

    if (privacyChanged) {
        if (items.private_event) {
            [bar insertItemWithItemIdentifier:privateId atIndex:1];
        } else {
            [bar removeItemAtIndex:1];
        }
    }
    for (NSToolbarItem *item in bar.items) {
        if ([item.itemIdentifier isEqual:modeId]) {
            NSSegmentedControl *modes = (NSSegmentedControl *)item.view;
            modes.segmentCount = static_cast<NSInteger>(items.modes.size());
            NSInteger index = 0;
            for (const auto &entry : items.modes) {
                [modes setLabel:[NSString stringWithUTF8String:entry.label] forSegment:index];
                [modes setTag:static_cast<NSInteger>(entry.command) forSegment:index];
                if (entry.checked) {
                    modes.selectedSegment = index;
                }
                ++index;
            }
            modes.enabled = !blocked;
            [modes sizeToFit];
            NSMenuItem *overflow = [[[NSMenuItem alloc] initWithTitle:modeId
                                                               action:nil
                                                        keyEquivalent:@""] autorelease];
            overflow.submenu = [[[NSMenu alloc] initWithTitle:modeId] autorelease];
            [self appendItems:items.modes to:overflow.submenu];
            item.menuFormRepresentation = overflow;
        }
    }
}

@end
