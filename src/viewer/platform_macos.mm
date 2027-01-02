#include <viewer/platform.hpp>

#include "platform_native_common.hpp"
#import "sokol_macos_delegate.h"
#import "toolbar_macos.h"

#include <viewer/app.hpp>

#include <imgui.h>
#include <sokol_app.h>

#import <Cocoa/Cocoa.h>
#import <objc/message.h>
#import <objc/runtime.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace nodehammer::viewer::platform {
float macDpiScale();
DragHoverState macDragStateFor(id<NSDraggingInfo> sender, bool active);
void macPushMagnification(Platform::Impl &impl, NSMagnificationGestureRecognizer *recognizer,
                          CGFloat &last_magnification);
} // namespace nodehammer::viewer::platform

@implementation _sapp_macos_app_delegate (NodehammerQuit)

- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)sender {
    if (!sapp_isvalid()) {
        return NSTerminateNow;
    }

    // Dock Quit and terminate: bypass window close. Ask Sokol's normal veto
    // point directly so we don't recursively close the last window here.
    // It emits QUIT_REQUESTED unless the viewer already approved the quit.
    NSWindow *window = (__bridge NSWindow *)sapp_macos_get_window();
    id<NSWindowDelegate> delegate = [window delegate];
    if (![delegate respondsToSelector:@selector(windowShouldClose:)] ||
        [delegate windowShouldClose:window]) {
        return NSTerminateNow;
    }

    // The prompt needs the frame loop. A later Save or Discard calls
    // sapp_quit(), which closes the window and allows termination to proceed.
    [sender unhide:nil];
    if ([window isMiniaturized]) {
        [window deminiaturize:nil];
    }
    [window makeKeyAndOrderFront:nil];
    return NSTerminateCancel;
}

@end

@interface NodehammerMacWindowBridge : NSObject {
  @public
    nodehammer::viewer::platform::Platform::Impl *impl;
    Class original_class;
    Class subclass;
    NSView *view;
    NSMagnificationGestureRecognizer *recognizer;
    BOOL drag_active;
    CGFloat last_magnification;
}
- (instancetype)initWithImpl:(nodehammer::viewer::platform::Platform::Impl *)impl;
- (void)attachToView:(NSView *)view trackDrag:(BOOL)track_drag trackGestures:(BOOL)track_gestures;
- (void)detach;
- (void)magnify:(NSMagnificationGestureRecognizer *)recognizer;
- (void)updateDrag:(id<NSDraggingInfo>)sender active:(BOOL)active;
- (void)clearDrag;
- (void)windowDidChangeOcclusionState:(NSNotification *)notification;
@end

namespace nodehammer::viewer::platform {

struct Platform::Impl {
    App &app;
    NativePickerState pickers;
    NodehammerToolbar *toolbar{nil};
    PlatformWindowState window_state;
    std::vector<PlatformGestureEvent> gesture_events;
    NodehammerMacWindowBridge *bridge{nil};

    explicit Impl(App &app_) : app(app_) {}
    ~Impl() {
        [toolbar release];
        if (bridge != nil) {
            [bridge detach];
            [bridge release];
        }
    }
};

namespace {

NodehammerMacWindowBridge *bridgeForObject(id self) {
    void *bridge = nullptr;
    object_getInstanceVariable(self, "_nodehammerBridge", &bridge);
    return static_cast<NodehammerMacWindowBridge *>(bridge);
}

bool superclassResponds(id self, SEL selector) {
    Class super_class = class_getSuperclass(object_getClass(self));
    return super_class != Nil && class_getInstanceMethod(super_class, selector) != nullptr;
}

NSDragOperation forwardDragOperationToSuper(id self, SEL selector, id<NSDraggingInfo> sender,
                                            NSDragOperation fallback) {
    if (!superclassResponds(self, selector)) {
        return fallback;
    }
    struct objc_super super_info{self, class_getSuperclass(object_getClass(self))};
    using Fn = NSDragOperation (*)(struct objc_super *, SEL, id<NSDraggingInfo>);
    return reinterpret_cast<Fn>(objc_msgSendSuper)(&super_info, selector, sender);
}

BOOL forwardBoolToSuper(id self, SEL selector, id<NSDraggingInfo> sender, BOOL fallback) {
    if (!superclassResponds(self, selector)) {
        return fallback;
    }
    struct objc_super super_info{self, class_getSuperclass(object_getClass(self))};
    using Fn = BOOL (*)(struct objc_super *, SEL, id<NSDraggingInfo>);
    return reinterpret_cast<Fn>(objc_msgSendSuper)(&super_info, selector, sender);
}

void forwardVoidToSuper(id self, SEL selector, id<NSDraggingInfo> sender) {
    if (!superclassResponds(self, selector)) {
        return;
    }
    struct objc_super super_info{self, class_getSuperclass(object_getClass(self))};
    using Fn = void (*)(struct objc_super *, SEL, id<NSDraggingInfo>);
    reinterpret_cast<Fn>(objc_msgSendSuper)(&super_info, selector, sender);
}

NSDragOperation nhDraggingEntered(id self, SEL selector, id<NSDraggingInfo> sender) {
    if (auto *bridge = bridgeForObject(self)) {
        [bridge updateDrag:sender active:YES];
    }
    return forwardDragOperationToSuper(self, selector, sender, NSDragOperationCopy);
}

NSDragOperation nhDraggingUpdated(id self, SEL selector, id<NSDraggingInfo> sender) {
    if (auto *bridge = bridgeForObject(self)) {
        [bridge updateDrag:sender active:YES];
    }
    return forwardDragOperationToSuper(self, selector, sender, NSDragOperationCopy);
}

void nhDraggingExited(id self, SEL selector, id<NSDraggingInfo> sender) {
    if (auto *bridge = bridgeForObject(self)) {
        [bridge clearDrag];
    }
    forwardVoidToSuper(self, selector, sender);
}

BOOL nhPerformDragOperation(id self, SEL selector, id<NSDraggingInfo> sender) {
    if (auto *bridge = bridgeForObject(self)) {
        [bridge clearDrag];
    }
    return forwardBoolToSuper(self, selector, sender, NO);
}

Class makeViewSubclass(NSView *view) {
    Class original = [view class];
    std::array<char, 128> name{};
    std::snprintf(name.data(), name.size(), "%s_Nodehammer_%p", class_getName(original),
                  static_cast<void *>(view));

    Class subclass = objc_allocateClassPair(original, name.data(), 0);
    if (subclass == Nil) {
        return Nil;
    }

    class_addIvar(subclass, "_nodehammerBridge", sizeof(id),
                  static_cast<uint8_t>(__builtin_ctz(sizeof(id))), @encode(id));
    class_addMethod(subclass, @selector(draggingEntered:), reinterpret_cast<IMP>(nhDraggingEntered),
                    "Q@:@");
    class_addMethod(subclass, @selector(draggingUpdated:), reinterpret_cast<IMP>(nhDraggingUpdated),
                    "Q@:@");
    class_addMethod(subclass, @selector(draggingExited:), reinterpret_cast<IMP>(nhDraggingExited),
                    "v@:@");
    class_addMethod(subclass, @selector(performDragOperation:),
                    reinterpret_cast<IMP>(nhPerformDragOperation), "B@:@");
    objc_registerClassPair(subclass);
    return subclass;
}

} // namespace
} // namespace nodehammer::viewer::platform

@implementation NodehammerMacWindowBridge

- (instancetype)initWithImpl:(nodehammer::viewer::platform::Platform::Impl *)incoming_impl {
    self = [super init];
    if (self != nil) {
        impl = incoming_impl;
        original_class = Nil;
        subclass = Nil;
        view = nil;
        recognizer = nil;
        drag_active = NO;
        last_magnification = 0.0;
    }
    return self;
}

- (void)attachToView:(NSView *)incoming_view
           trackDrag:(BOOL)track_drag
       trackGestures:(BOOL)track_gestures {
    if (incoming_view == nil) {
        return;
    }

    view = incoming_view;
    original_class = [view class];

    if (track_drag) {
        subclass = nodehammer::viewer::platform::makeViewSubclass(view);
        if (subclass != Nil) {
            object_setClass(view, subclass);
            object_setIvar(view, class_getInstanceVariable(subclass, "_nodehammerBridge"), self);
        }
    }

    if (track_gestures) {
        recognizer = [[NSMagnificationGestureRecognizer alloc] initWithTarget:self
                                                                       action:@selector(magnify:)];
        [view addGestureRecognizer:recognizer];
    }
}

- (void)detach {
    if (view != nil && recognizer != nil) {
        [view removeGestureRecognizer:recognizer];
        [recognizer release];
        recognizer = nil;
    }
    if (view != nil && subclass != Nil && object_getClass(view) == subclass) {
        object_setClass(view, original_class);
    }
    view = nil;
    original_class = Nil;
    subclass = Nil;
}

- (void)magnify:(NSMagnificationGestureRecognizer *)incoming_recognizer {
    if (impl == nullptr) {
        return;
    }
    nodehammer::viewer::platform::macPushMagnification(*impl, incoming_recognizer,
                                                       last_magnification);
}

- (void)updateDrag:(id<NSDraggingInfo>)sender active:(BOOL)active {
    if (impl == nullptr) {
        return;
    }
    drag_active = active;
    impl->window_state.drag_hover = nodehammer::viewer::platform::macDragStateFor(sender, active);
}

- (void)clearDrag {
    if (impl == nullptr || !drag_active) {
        return;
    }
    drag_active = NO;
    nodehammer::viewer::platform::DragHoverState state{};
    state.supported = true;
    impl->window_state.drag_hover = state;
}

- (void)windowDidChangeOcclusionState:(NSNotification *)notification {
    NSWindow *win = [notification object];
    if (win != nil && impl != nullptr) {
        impl->window_state.occluded = ([win occlusionState] & NSWindowOcclusionStateVisible) == 0;
    }
}

- (void)dealloc {
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    [self detach];
    [super dealloc];
}

@end

namespace nodehammer::viewer::platform {

float macDpiScale() { return static_cast<float>(sapp_dpi_scale()); }

DragHoverState macDragStateFor(id<NSDraggingInfo> sender, bool active) {
    DragHoverState state{};
    state.supported = true;
    state.active = active;
    NSPasteboard *pasteboard = [sender draggingPasteboard];
    NSArray<Class> *classes = @[ [NSURL class] ];
    NSDictionary *options = @{NSPasteboardURLReadingFileURLsOnlyKey : @YES};
    state.file_like = [pasteboard canReadObjectForClasses:classes options:options];
    state.file_count = active ? 1 : 0;

    NSPoint location = [sender draggingLocation];
    const float scale = macDpiScale();
    state.x = static_cast<float>(location.x) * scale;
    state.y = static_cast<float>(sapp_height() - location.y * scale);
    return state;
}

void macPushMagnification(Platform::Impl &impl, NSMagnificationGestureRecognizer *recognizer,
                          CGFloat &last_magnification) {
    PlatformGestureEvent event{};
    switch ([recognizer state]) {
    case NSGestureRecognizerStateBegan:
        last_magnification = [recognizer magnification];
        event.type = GestureType::PinchBegin;
        event.scale_delta = 1.f;
        break;
    case NSGestureRecognizerStateChanged: {
        const CGFloat magnification = [recognizer magnification];
        const CGFloat delta = magnification - last_magnification;
        last_magnification = magnification;
        event.type = GestureType::PinchUpdate;
        event.scale_delta = static_cast<float>(std::max<CGFloat>(0.05, 1.0 + delta));
        break;
    }
    case NSGestureRecognizerStateEnded:
        event.type = GestureType::PinchEnd;
        event.scale_delta = 1.f;
        break;
    case NSGestureRecognizerStateCancelled:
    case NSGestureRecognizerStateFailed:
        event.type = GestureType::PinchCancel;
        event.scale_delta = 1.f;
        break;
    default:
        return;
    }

    NSPoint location = [recognizer locationInView:[recognizer view]];
    const float scale = macDpiScale();
    event.x = static_cast<float>(location.x) * scale;
    event.y = static_cast<float>(sapp_height() - location.y * scale);
    impl.gesture_events.push_back(event);
}

std::filesystem::path bundledWebRuntime() {
    NSURL *url = [[NSBundle mainBundle] URLForResource:@"web" withExtension:nil];
    if (const char *path = [url fileSystemRepresentation]) {
        return path;
    }
    return {};
}

Platform::Platform(App &app) : impl_(std::make_unique<Impl>(app)) {}
Platform::~Platform() = default;

void Platform::configureWindowDesc(sapp_desc & /*desc*/, const Config & /*cfg*/,
                                   const WindowCustomizationRequest & /*request*/) {}

void Platform::attachWindow(const WindowCustomizationRequest &request) {
    impl_->window_state.supports_window_restoration = request.restore_placement;
    impl_->window_state.supports_pinch_gesture = request.track_platform_gestures;
    impl_->window_state.prefers_reduced_motion =
        [[NSWorkspace sharedWorkspace] accessibilityDisplayShouldReduceMotion];

    NSWindow *window = (__bridge NSWindow *)sapp_macos_get_window();
    NSView *view = [window contentView];
    if (window == nil || view == nil) {
        return;
    }

    // The CLI viewer has no main menu. Without one, AppKit's "auto-show
    // menu bar on top-edge hover" in fullscreen has nothing to reveal — see
    // https://github.com/floooh/sokol-nim/issues/37. Build a minimal app
    // menu so AppKit has a menu bar to manage.
    if ([NSApp mainMenu] == nil) {
        NSMenu *menubar = [[[NSMenu alloc] init] autorelease];
        NSMenuItem *app_item = [[[NSMenuItem alloc] init] autorelease];
        [menubar addItem:app_item];
        NSMenu *app_menu = [[[NSMenu alloc] init] autorelease];
        NSString *app_name = [[NSProcessInfo processInfo] processName];
        [app_menu addItemWithTitle:[NSString stringWithFormat:@"Quit %@", app_name]
                            action:@selector(terminate:)
                     keyEquivalent:@"q"];
        [app_item setSubmenu:app_menu];
        [NSApp setMainMenu:menubar];
    }

    if (@available(macOS 10.14, *)) {
        [window setAppearance:[NSAppearance appearanceNamed:NSAppearanceNameDarkAqua]];
    }
    [window setBackgroundColor:[NSColor colorWithSRGBRed:26.0 / 255.0
                                                   green:27.0 / 255.0
                                                    blue:30.0 / 255.0
                                                   alpha:1.0]];
    if (@available(macOS 11.0, *)) {
        [window setTitlebarSeparatorStyle:NSTitlebarSeparatorStyleNone];
    }

    if (request.use_native_menu) {
        impl_->toolbar = [[NodehammerToolbar alloc] initWithWindow:window];
        impl_->window_state.native_menu = &impl_->toolbar->menu;
    }
    if (request.restore_placement) {
        NSString *autosave_name = [NSString stringWithUTF8String:request.persistence_id.c_str()];
        [window setFrameUsingName:autosave_name force:NO];
        [window setFrameAutosaveName:autosave_name];
        [window setRestorable:YES];
    }

    impl_->bridge = [[NodehammerMacWindowBridge alloc] initWithImpl:impl_.get()];
    [impl_->bridge attachToView:view
                      trackDrag:request.track_drag_hover
                  trackGestures:request.track_platform_gestures];
    NSNotificationCenter *center = [NSNotificationCenter defaultCenter];
    impl_->window_state.occluded = ([window occlusionState] & NSWindowOcclusionStateVisible) == 0;
    [center addObserver:impl_->bridge
               selector:@selector(windowDidChangeOcclusionState:)
                   name:NSWindowDidChangeOcclusionStateNotification
                 object:window];
    if (request.track_drag_hover) {
        DragHoverState state{};
        state.supported = true;
        impl_->window_state.drag_hover = state;
    }
}

void Platform::handleWindowEvent(const sapp_event *ev) {
    if (ev->type == SAPP_EVENTTYPE_FILES_DROPPED) {
        impl_->window_state.drag_hover.active = false;
    }
}

void Platform::beginFrameWindowSync() {
    // attachWindow runs before ImGui exists. Install the callback on the first
    // frame, then use AppKit's live layout as the toolbar and fullscreen change.
    if (impl_->toolbar && !ImGui::GetPlatformIO().Platform_GetWindowWorkAreaInsets) {
        ImGui::GetPlatformIO().Platform_GetWindowWorkAreaInsets = [](ImGuiViewport *) {
            NSWindow *window = (__bridge NSWindow *)sapp_macos_get_window();
            NSView *view = window.contentView;
            // Both AppKit and ImGui use logical points. Only inset the panels,
            // leaving rendering and mouse picking in full-window coordinates.
            const NSRect layout = [view convertRect:window.contentLayoutRect fromView:nil];
            const CGFloat top = NSMaxY(view.bounds) - NSMaxY(layout);
            return ImVec4{0.f, std::max(0.f, static_cast<float>(top)), 0.f, 0.f};
        };
    }
}

const PlatformWindowState &Platform::windowState() const noexcept { return impl_->window_state; }

std::vector<PlatformGestureEvent> Platform::takeGestureEvents() {
    return std::exchange(impl_->gesture_events, {});
}

bool Platform::hasPendingGestures() const noexcept { return !impl_->gesture_events.empty(); }

void Platform::dispatchDroppedFiles() { dispatchNativeDroppedFiles(impl_->app); }

std::optional<std::string> Platform::loadPersistentText(const std::string &key) const {
    return loadNativePersistentText(key);
}

void Platform::savePersistentText(const std::string &key, const std::string &bytes) {
    saveNativePersistentText(key, bytes);
}

void Platform::commitUrlState(const std::string & /*state_query*/,
                              const std::string & /*managed_keys*/) {
    // No browser URL on native.
}

void Platform::openUrl(const std::string & /*url*/) {
    // TODO: native URL opener intentionally deferred.
}

std::optional<std::string> Platform::saveExportedImage(const std::string &filename,
                                                       std::span<const std::byte> bytes) {
    return saveNativeExportedImage(filename, bytes);
}

void Platform::downloadArchive(const std::string &, std::span<const std::byte>) {
    // Native archives are written to a picked path (saveArchivePicker); there is
    // no browser download.
}

// Web application-mode IDB persistence has no native equivalent, so these are
// no-ops (native modes persist through their own on-disk backing).
void Platform::loadProjectBlob() {}
void Platform::saveProjectBlob(std::span<const std::byte>, std::uint32_t) {}

void Platform::openFilePicker() { impl_->pickers.openFilePicker(); }
void Platform::openEventPicker() { impl_->pickers.openEventPicker(); }
void Platform::openFolderPicker() { impl_->pickers.openFolderPicker(); }
void Platform::openArchivePicker() { impl_->pickers.openArchivePicker(); }
void Platform::saveArchivePicker() { impl_->pickers.saveArchivePicker(); }
void Platform::pickPngPath(std::string filename,
                           std::function<void(std::string, std::string)> callback) {
    impl_->pickers.pickPngPath(std::move(filename), std::move(callback));
}
void Platform::pickPublishPath(bool folder, std::function<void(std::filesystem::path)> callback) {
    impl_->pickers.pickPublishPath(folder, std::move(callback));
}
void Platform::drainPickers() { impl_->pickers.drainPickers(impl_->app); }

} // namespace nodehammer::viewer::platform
