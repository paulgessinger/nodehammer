#pragma once

#include <viewer/touch_navigation.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

struct sapp_desc;
struct sapp_event;

#ifdef __EMSCRIPTEN__
#include <web/publication.hpp>
#endif

namespace nodehammer::viewer {
class App;
class ProjectFs;
struct Config;
} // namespace nodehammer::viewer

namespace nodehammer::viewer::platform {

#ifdef __EMSCRIPTEN__
inline constexpr bool kIsWeb = true;
struct PublishedSite {
    web::PublicationEvents events;
    std::string title;
    std::string view_defaults;
    bool lock{true};
    bool omitted_settings{};
};
/// Report startup milestones to the HTML shell. An empty string hands the
/// progress display to ImGui. Later milestones only update the diagnostic log.
void webStartupStatus(const char *message);
#else
inline constexpr bool kIsWeb = false;
inline void webStartupStatus(const char *) {}
#endif

/// Temporary native bag or empty web archive working set.
std::unique_ptr<ProjectFs> makeEmptyBag();

#ifndef __EMSCRIPTEN__
/// App-owned location reserved for a native interactive loose-file project.
std::filesystem::path nativeRecoverySlot();

/// The runtime shipped inside a desktop app, when the platform bundles one.
std::filesystem::path bundledWebRuntime();

/// Open a single batch from the system, native file picker or a window drop.
void openNativeFiles(App &app, std::span<std::filesystem::path> files);
#endif

struct WindowCustomizationRequest {
    std::string persistence_id{"nodehammer.viewer.window"};
    bool restore_placement{true};
    bool hide_titlebar_chrome{false};
    bool track_drag_hover{true};
    bool track_platform_gestures{true};
    bool startup_screenshot{false}; ///< One-shot capture for the entire window lifetime.
};

struct WindowChromeState {
    bool titlebar_transparent{false};
    bool traffic_lights_overlap_content{false};
    float content_top_inset{0.f};
    float content_left_inset{0.f};
};

struct DragHoverState {
    bool supported{false};
    bool active{false};
    bool file_like{false};
    int file_count{0};
    float x{0.f};
    float y{0.f};
};

struct PlatformWindowState {
    WindowChromeState chrome;
    DragHoverState drag_hover;
    bool occluded{false}; ///< Fully covered, distinct from an unfocused but visible window.
    bool supports_window_restoration{false};
    bool supports_hidden_titlebar{false};
    bool supports_pinch_gesture{false};
    bool prefers_compact_ui{false};
    bool prefers_reduced_motion{false};
};

enum class GestureType { PinchBegin, PinchUpdate, PinchEnd, PinchCancel };

struct PlatformGestureEvent {
    GestureType type{GestureType::PinchUpdate};
    float scale_delta{1.f};
    float x{0.f};
    float y{0.f};
    uint32_t modifiers{0};
};

struct TouchFrame {
    TouchMotion motion;
    std::optional<TouchTap> tap;
};

/// Platform surface owned by the App. Concrete pImpl: `struct Impl` is
/// forward-declared here and defined differently in `platform_native.cpp`
/// vs `platform_web.cpp` — exactly one TU is linked per executable, so
/// runtime polymorphism would be wasted overhead. State that previously
/// lived in file-static globals (picker latches) lives on `Impl` as
/// members, scoped to the owning App's lifetime.
///
/// The destructor is defined out-of-line in each platform TU so the
/// compiler can see `Impl`'s full type when destroying the unique_ptr.
class Platform {
  public:
    struct Impl;

    /// Construct with a back-pointer to the owning App. App is non-
    /// movable, lives in a static slot, and strictly outlives its
    /// Platform, so the bare reference stored in `Impl` is safe across
    /// the App's lifetime.
    explicit Platform(App &app);
    ~Platform();
    Platform(const Platform &) = delete;
    Platform &operator=(const Platform &) = delete;

    /// Give the platform one last chance to adjust the sokol descriptor
    /// before the OS window is created.
    void configureWindowDesc(sapp_desc &desc, const Config &cfg,
                             const WindowCustomizationRequest &request);

    /// Attach platform-native window customisations after sokol has
    /// created the OS window.
    void attachWindow(const WindowCustomizationRequest &request);

    /// A consumed touch must not also reach ImGui as a mouse event.
    [[nodiscard]] bool handleWindowEvent(const sapp_event *ev, bool compact);

    /// Drain scene motion and taps once per frame. An active gesture can
    /// interrupt a camera transition even before the first drag delta.
    [[nodiscard]] TouchFrame takeTouchInput();
    [[nodiscard]] bool touchNavigating() const;
    void cancelTouch();

    /// Poll/synchronise any native state that is easiest to observe once
    /// per frame.
    void beginFrameWindowSync();

    [[nodiscard]] const PlatformWindowState &windowState() const noexcept;
    [[nodiscard]] std::vector<PlatformGestureEvent> takeGestureEvents();

    /// Whether any platform gesture events are queued but not yet drained
    /// by `takeGestureEvents`. Read-only peek used by the idle frame-rate
    /// gate: trackpad pinch-zoom arrives through this queue rather than as
    /// sokol input events, so without this it wouldn't keep the viewer at
    /// full refresh while the user is gesturing.
    [[nodiscard]] bool hasPendingGestures() const noexcept;

    /// Push the current sokol_app FILES_DROPPED batch into the App's
    /// long-lived project. Multi-gesture accumulation is the norm: the
    /// previous drop's files stay in the bag, and this gesture's files
    /// get added on top. Native is fully synchronous; web fires per-
    /// file `sokol_html5` fetches and the byte callbacks update the
    /// project independently, so a partial gesture already advances
    /// the build trigger.
    void dispatchDroppedFiles();

    /// Load/save small persistent text blobs owned by the viewer. Native
    /// stores these under the platform config directory; web stores them in
    /// browser localStorage. Intended for TOML settings and Dear ImGui ini
    /// text, not bulk binary caches.
    [[nodiscard]] std::optional<std::string> loadPersistentText(const std::string &key) const;
    void savePersistentText(const std::string &key, const std::string &bytes);

    /// Push the viewer's persisted state into the browser URL's query
    /// string, replacing any keys named in `managed_keys` (comma-
    /// separated). No-op on native — the URL has no meaning for a
    /// windowed app.
    /// @TODO: Evolve this to a uniform UI state persistence model
    void commitUrlState(const std::string &state_query, const std::string &managed_keys);

    /// Open an external URL. Web opens a new tab/window; native is
    /// currently a no-op.
    void openUrl(const std::string &url);

    /// Deliver an exported image (e.g. a screenshot PNG) to the user. Native
    /// writes it into the process's current working directory and returns the
    /// path written; web triggers a browser download and returns the suggested
    /// filename. Returns nullopt on failure. `bytes` is consumed during the
    /// call — safe to free afterwards.
    std::optional<std::string> saveExportedImage(const std::string &filename,
                                                 std::span<const std::byte> bytes);

    /// Deliver a `.nhproj` archive blob to the user. Web triggers a browser
    /// download under `filename` (how unbound web archives persist). Native is a
    /// no-op — native archives are written to a path picked via
    /// `saveArchivePicker()`. `bytes` is consumed during the call. Throws on
    /// failure to start a download. The browser does not report cancellation.
    void downloadArchive(const std::string &filename, std::span<const std::byte> bytes);

    /// Web application-mode project persistence to IndexedDB (the working set that
    /// makes the web app feel native — it survives reload). Native is a no-op:
    /// native modes persist through their own on-disk backing.
    ///   - `loadProjectBlob()` kicks an async IDB read; when it resolves the
    ///     runtime calls `App::onProjectBlobLoaded` (empty span on a miss).
    ///   - `saveProjectBlob` writes the blob or clears it for an empty span.
    ///     `App::onProjectBlobSaved` reports transaction completion or failure.
    void loadProjectBlob();
    void saveProjectBlob(std::span<const std::byte> bytes, std::uint32_t request);

#ifdef __EMSCRIPTEN__
    /// The original deployment defaults, independent of any private overlay.
    [[nodiscard]] PublishedSite publishedSite() const;
    void choosePublishFile(std::uint32_t request);
    void clearPublishFile();
    /// Stage the runtime and optional recording via Publisher::addPackageFile
    /// and Publisher::finalizePackage. The recording can come from the site or a File.
    void fetchRuntimeForPublish(bool include_recording, bool reuse_published);
#endif

    /// Request a "pick files" gesture. Web dispatches the browser's
    /// transient `<input type=file multiple>` inline (the browser
    /// requires `input.click()` to run from the user-gesture stack);
    /// native records a latch and runs the NFD modal in
    /// `drainPickers()` to avoid re-entering the active ImGui frame
    /// (NFD's modal spawns a nested run loop on macOS / Windows).
    void openFilePicker();

    /// Pick one event file and notify the App when a choice is made.
    /// The file never enters the project or its persistent working set.
    void openEventPicker();

    /// Request a "pick a folder" gesture. Native records a latch
    /// drained by `drainPickers()`; web is a no-op (no folder picker
    /// without `<input webkitdirectory>`, Stage 4+ concern). The App
    /// should keep the "Open folder…" button hidden on web — `kIsWeb`
    /// is the gate.
    void openFolderPicker();

    /// Request an "open archive" gesture. Native records a latch drained by
    /// `drainPickers()` that opens the picked `.zip` as an `ArchiveProjectFs`
    /// (strategy doc step 6); web is a no-op — there is no live archive mode on
    /// web, so the "Open archive…" menu item is hidden behind `kIsWeb`.
    void openArchivePicker();

    /// Request a "save archive as…" gesture for the active (unbound) archive.
    /// Native records a latch drained by `drainPickers()` that runs an NFD save
    /// dialog and calls `App::saveActiveArchiveTo(path)` with the selected path
    /// or an empty path on cancellation. Web is a no-op — web archives persist via
    /// `downloadArchive`.
    void saveArchivePicker();
#ifndef __EMSCRIPTEN__
    /// Ask for the PNG destination before starting an interactive desktop
    /// export. The callback receives a UTF-8 path or a picker error. Cancel
    /// leaves the exporter idle and does not invoke the callback.
    void pickPngPath(std::string filename, std::function<void(std::string, std::string)> callback);

    /// The publication window owns the selection. Picking a recording here
    /// must never replace the displayed event or add a file to the project.
    void pickPublishPath(bool folder, std::function<void(std::filesystem::path)> callback);
#endif

    /// Run pending native picker modals once at end of frame after the ImGui
    /// pass has been rendered and committed. Web pickers dispatch inline.
    void drainPickers();

  private:
    std::unique_ptr<Impl> impl_;
};

} // namespace nodehammer::viewer::platform
