#include "launch.hpp"
#import "updates_macos.h"

#include <viewer/app.hpp>
#import <viewer/sokol_macos_delegate.h>

#include <sokol_app.h>

#include <exception>
#include <utility>

// Linked only into Nodehammer.app. Sokol installs the delegate before [NSApp run],
// so Finder can deliver documents before applicationDidFinishLaunching:.
@implementation _sapp_macos_app_delegate (NodehammerDocuments)

- (void)application:(NSApplication *)sender openURLs:(NSArray<NSURL *> *)urls {
    auto *app = nodehammer::viewer::App::instance();
    if (!app) {
        return;
    }
    std::vector<std::filesystem::path> files;
    for (NSURL *url in urls) {
        if ([url isFileURL]) {
            if (const char *path = [url fileSystemRepresentation]) {
                files.emplace_back(path);
            }
        }
    }
    app->queueOpenFiles(std::move(files));
    if (sapp_isvalid()) {
        NSWindow *window = (__bridge NSWindow *)sapp_macos_get_window();
        [sender unhide:nil];
        if ([window isMiniaturized]) {
            [window deminiaturize:nil];
        }
        [window makeKeyAndOrderFront:nil];
    }
}

- (void)nodehammerOpenFiles:(id)sender {
    if (auto *app = nodehammer::viewer::App::instance()) {
        app->openFilePicker();
    }
}

- (void)nodehammerAbout:(id)sender {
    NSString *revision = [[NSBundle mainBundle] objectForInfoDictionaryKey:@"NHSourceRevision"];
    if (!revision.length) {
        [NSApp orderFrontStandardAboutPanel:sender];
        return;
    }
    // AppKit already displays the marketing version and build number together.
    NSString *shortSHA = [revision substringToIndex:MIN(revision.length, 12u)];
    NSString *source = [NSString stringWithFormat:@"Commit %@", shortSHA];
    NSAttributedString *credits = [[[NSAttributedString alloc] initWithString:source] autorelease];
    [NSApp orderFrontStandardAboutPanelWithOptions:@{NSAboutPanelOptionCredits : credits}];
}

@end

namespace {

void installMenu() {
    NSMenu *bar = [[[NSMenu alloc] init] autorelease];
    auto addMenu = [bar](NSString *name) {
        NSMenuItem *item = [bar addItemWithTitle:name action:nil keyEquivalent:@""];
        NSMenu *menu = [[[NSMenu alloc] initWithTitle:name] autorelease];
        [item setSubmenu:menu];
        return menu;
    };
    NSMenu *app = addMenu(@"Nodehammer");
    [app addItemWithTitle:@"About Nodehammer" action:@selector(nodehammerAbout:) keyEquivalent:@""];
    nodehammer::desktop::installUpdateMenu(app);
    [app addItem:[NSMenuItem separatorItem]];
    [app addItemWithTitle:@"Hide Nodehammer" action:@selector(hide:) keyEquivalent:@"h"];
    [app addItemWithTitle:@"Show All" action:@selector(unhideAllApplications:) keyEquivalent:@""];
    [app addItem:[NSMenuItem separatorItem]];
    [app addItemWithTitle:@"Quit Nodehammer" action:@selector(terminate:) keyEquivalent:@"q"];
    NSMenu *file = addMenu(@"File");
    [file addItemWithTitle:@"Open…" action:@selector(nodehammerOpenFiles:) keyEquivalent:@"o"];
    [file addItemWithTitle:@"Close Window" action:@selector(performClose:) keyEquivalent:@"w"];
    [NSApp setMainMenu:bar];
}

} // namespace

int main() {
    @autoreleasepool {
        [NSApplication sharedApplication];
        installMenu();
        try {
            return nodehammer::desktop::run();
        } catch (const std::exception &error) {
            NSAlert *alert = [[[NSAlert alloc] init] autorelease];
            alert.messageText = @"Nodehammer could not start";
            alert.informativeText = [NSString stringWithUTF8String:error.what()];
            [alert runModal];
            return 1;
        }
    }
}
