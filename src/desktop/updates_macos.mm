#import "updates_macos.h"

#import <Cocoa/Cocoa.h>
#import <Sparkle/Sparkle.h>

static NSString *const previewKey = @"NHIncludePreviewUpdates";

@interface NodehammerUpdates : NSObject <SPUUpdaterDelegate, NSMenuItemValidation> {
    SPUStandardUpdaterController *_controller;
}
@end

@implementation NodehammerUpdates

- (void)installInMenu:(NSMenu *)menu {
    NSMenuItem *check = [menu addItemWithTitle:@"Check for Updates…" action:nil keyEquivalent:@""];
    // Development and CI builds never construct an updater, even if the user
    // previously enabled automatic checks in an installed release.
    NSString *key = [[NSBundle mainBundle] objectForInfoDictionaryKey:@"SUPublicEDKey"];
    if (![key isKindOfClass:[NSString class]] ||
        [[[NSData alloc] initWithBase64EncodedString:key options:0] autorelease].length != 32) {
        check.enabled = NO;
        return;
    }

    _controller = [[SPUStandardUpdaterController alloc] initWithStartingUpdater:NO
                                                                updaterDelegate:self
                                                             userDriverDelegate:nil];
    check.target = _controller;
    check.action = @selector(checkForUpdates:);
    [menu addItemWithTitle:@"Automatically Check for Updates"
                    action:@selector(toggleAutomaticChecks:)
             keyEquivalent:@""]
        .target = self;
    [menu addItemWithTitle:@"Include Preview Updates"
                    action:@selector(togglePreviews:)
             keyEquivalent:@""]
        .target = self;

    // Let Sokol finish creating the viewer window before Sparkle can show UI.
    [[NSNotificationCenter defaultCenter] addObserver:self
                                             selector:@selector(didFinishLaunching:)
                                                 name:NSApplicationDidFinishLaunchingNotification
                                               object:NSApp];
}

- (void)didFinishLaunching:(NSNotification *)notification {
    [_controller startUpdater];
}

- (BOOL)validateMenuItem:(NSMenuItem *)item {
    BOOL enabled = item.action == @selector(toggleAutomaticChecks:)
                       ? _controller.updater.automaticallyChecksForUpdates
                       : [[NSUserDefaults standardUserDefaults] boolForKey:previewKey];
    item.state = enabled ? NSControlStateValueOn : NSControlStateValueOff;
    return YES;
}

- (void)toggleAutomaticChecks:(id)sender {
    SPUUpdater *updater = _controller.updater;
    updater.automaticallyChecksForUpdates = !updater.automaticallyChecksForUpdates;
}

- (void)togglePreviews:(id)sender {
    NSUserDefaults *defaults = [NSUserDefaults standardUserDefaults];
    [defaults setBool:![defaults boolForKey:previewKey] forKey:previewKey];
    [_controller.updater resetUpdateCycleAfterShortDelay];
}

- (NSSet<NSString *> *)allowedChannelsForUpdater:(SPUUpdater *)updater {
    return [[NSUserDefaults standardUserDefaults] boolForKey:previewKey]
               ? [NSSet setWithObject:@"preview"]
               : [NSSet set];
}

- (void)dealloc {
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    [_controller release];
    [super dealloc];
}

@end

namespace nodehammer::desktop {

void installUpdateMenu(NSMenu *menu) {
    // The enclosing main() autorelease pool spans the application run loop.
    NodehammerUpdates *updates = [[[NodehammerUpdates alloc] init] autorelease];
    [updates installInMenu:menu];
}

} // namespace nodehammer::desktop
