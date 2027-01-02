#include <viewer/app.hpp>

#if defined(SOKOL_METAL)
#include <sokol/macos_capture.hpp>
#endif

#include "ao_denoise_pass.hpp"
#include "ao_pass.hpp"
#include "ao_render_target.hpp"
#include "bench_runner.hpp"
#include "blit_pass.hpp"
#include "build_controller.hpp"
#include "composite_pass.hpp"
#include "detector_pick.hpp"
#include "detector_tree.hpp"
#include "diagnostic_codes.hpp"
#include "event/event_record_internal.hpp"
#include "event/event_record_validation.hpp"
#include "event_drop.hpp"
#include "event_file.hpp"
#ifndef __EMSCRIPTEN__
#include "event_load_job.hpp"
#include "native_job.hpp"
#endif
#include "event_outlines.hpp"
#include "event_pick.hpp"
#include "event_renderer.hpp"
#include "event_session.hpp"
#include "event_source.hpp"
#include "gpu_pass_timer.hpp"
#include "ibl.hpp"
#include "ibl_baker.hpp"
#include "imgui_backend.hpp"
#include "outline_renderer.hpp"
#include "png_export_readback.hpp"
#include "png_exporter.hpp"
#include "progressive_aa.hpp"
#include "scene_build_job.hpp"
#include "scene_render_target.hpp"
#include "scene_renderer.hpp"
#include "ui/controls.hpp"
#include "ui/icon_font.hpp"
#include "ui/menu_bar.hpp"
#include "ui/notifications.hpp"
#include "ui/perf_history.hpp"
#include "ui/publish_dialog.hpp"
#include "ui/viewer_ui.hpp"
#include "web_project_persistence.hpp"
#ifdef __EMSCRIPTEN__
#include "web_package.hpp"
#include "web_touch_input.hpp"
#endif

#include <viewer/archive_export.hpp>
#include <viewer/archive_project_fs.hpp>
#include <viewer/backend_caps.hpp>
#include <viewer/platform.hpp>
#include <viewer/png_export.hpp>
#include <viewer/project_change.hpp>
#include <viewer/project_manifest.hpp>
#include <viewer/project_recording.hpp>
#include <viewer/publication.hpp>
#include <viewer/render_quality.hpp>

#include <ir/render.hpp>
#include <scene_build.hpp>
#include <viewer/app_state.hpp>
#include <viewer/build_session.hpp>
#include <viewer/camera.hpp>
#include <viewer/camera_transition.hpp>
#include <viewer/dynamic_render_scale.hpp>
#include <viewer/project_fs.hpp>
#include <viewer/scene_present_gate.hpp>
#include <viewer/viewer_connection.hpp>
#include <web/runtime_locator.hpp>

#include <imgui.h>
#include <imgui_internal.h>
#include <sokol_app.h>
#include <sokol_gfx.h>
#include <sokol_glue.h>
#include <sokol_log.h>

#include <sokol_time.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iomanip>
#include <memory>
#include <optional>
#include <print>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace nodehammer::viewer {

namespace {

enum class ScrollInputMode { Wheel, Trackpad };

constexpr std::string_view kRootsOmittedWarning =
    "Kept nodehammer.toml unchanged. You may need to select the config and geometry again "
    "when reopening the archive.";

struct RetainedModal {
    std::uint64_t id{0};
    std::string title;
    std::string message;
    std::string confirm_label{"OK"};
    std::string cancel_label{"Cancel"};
    bool show_cancel{false};
    bool opened{false};
    bool keep_after_first{};
    std::string first_label;
    std::vector<std::string> event_files;
    std::function<void()> on_first;
    std::function<void()> on_confirm;
    std::function<void()> on_cancel;
};

bool isZoomModifier(uint32_t modifiers) {
    return (modifiers & (SAPP_MODIFIER_CTRL | SAPP_MODIFIER_SUPER)) != 0;
}

bool isPanModifier(uint32_t modifiers) { return (modifiers & SAPP_MODIFIER_SHIFT) != 0; }

std::string formatUrlFloat(float value) {
    std::ostringstream out;
    out << std::fixed << std::setprecision(3) << value;
    std::string s = out.str();
    while (s.size() > 1 && s.back() == '0') {
        s.pop_back();
    }
    if (!s.empty() && s.back() == '.') {
        s.pop_back();
    }
    return s == "-0" ? "0" : s;
}

void appendUrlParam(std::string &query, std::string_view name, std::string_view value) {
    if (!query.empty()) {
        query.push_back('&');
    }
    query.append(name);
    query.push_back('=');
    query.append(value);
}

void appendUrlBool(std::string &query, std::string_view name, bool value, bool default_value) {
    if (value != default_value) {
        appendUrlParam(query, name, value ? "1" : "0");
    }
}

void appendUrlFloat(std::string &query, std::string_view name, float value, float default_value) {
    if (std::abs(value - default_value) >= 0.0001f) {
        appendUrlParam(query, name, formatUrlFloat(value));
    }
}

// Timestamped default name for an exported screenshot, e.g.
// "nodehammer-screenshot-20260524-153012.png".
std::string makeScreenshotFilename() {
    const std::time_t t = std::time(nullptr);
    std::tm tm{};
#if defined(_WIN32)
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char buf[64];
    if (std::strftime(buf, sizeof(buf), "nodehammer-screenshot-%Y%m%d-%H%M%S.png", &tm) == 0) {
        return "nodehammer-screenshot.png";
    }
    return std::string{buf};
}

} // namespace

constexpr const char *kRenderQualityStateKey = "viewer-render-quality.toml";
constexpr const char *kMobileRenderQualityStateKey = "viewer-render-quality.mobile.toml";
constexpr const char *kImGuiStateKey = "imgui.ini";
constexpr double kPersistenceSaveIntervalSeconds = 1.0;

struct App::Impl {
    Config cfg;
    // A standalone live tab skips project restoration. Keep its saved state
    // separate so a debug run cannot erase the ordinary app's build roots.
    const std::string viewer_state_key =
        platform::kIsWeb && (cfg.live_events || cfg.published_events) && cfg.web_archive_url.empty()
            ? "viewer-state.live.toml"
            : viewerConfigStateKey(cfg.web_archive_url);
    bool launch_had_initial_camera{false};
    bool quit{false};

    // The viewer keeps two scenes GPU-resident at once so the angle cut can flip
    // instantly between an interactive shader preview and the baked Boolean cut
    // without re-uploading: `scene` is the uncut base (shown with the render-time
    // shader cut while dragging), `cut_scene` is the watertight Boolean-cut bake
    // (shown once the angle settles). They never apply both cuts at the same time
    // (that z-fights the shader's discard plane against the Boolean cut faces).
    std::shared_ptr<const ir::render::Scene> scene;
    std::shared_ptr<const ir::render::Scene> cut_scene;
    std::unique_ptr<ProjectFs> project_;
    std::uint64_t initial_generation_{0};
    std::uint64_t settings_generation_{0};
    struct PendingChange {
        ProjectChange action;
        std::unique_ptr<ProjectFs> replacement;
        bool locked;
        std::function<void()> after_install;
    };
    std::optional<PendingChange> pending_change_;
#ifndef __EMSCRIPTEN__
    std::filesystem::path recovery_slot_;
    DesktopProjectLaunch desktop_launch_;
    std::deque<std::vector<std::filesystem::path>> open_requests_;
    // Keep recovery and the lock through promotion to an unbound archive.
    std::unique_ptr<ProjectFs> promoted_bag_;

    void startDesktopProject();
    void pollOpenFiles();
#endif
    /// Platform impl: native vs web. Constructed by App's ctor body
    /// after this Impl is in place, so the impl can hold a back-pointer
    /// to the live App. State that would otherwise live in file-static
    /// globals (picker latches, window hooks) lives as platform members.
    std::unique_ptr<platform::Platform> platform_;
    platform::WindowCustomizationRequest window_customization;
    platform::PlatformWindowState platform_window_state;
    std::vector<platform::PlatformGestureEvent> platform_gesture_events;

    WebProjectPersistence web_persistence_;

    // Web viewer mode: a sidecar-driven, content-locked presentation. Ingestion is
    // ignored while locked (edits go through Save-as-archive → open in app mode).
    bool viewer_locked_{false};
    // The URL remains the persistence key even after a failed download.
    bool archive_fetch_pending{!cfg.web_archive_url.empty()};

    // Continuous URL steer sync (Sync-to-URL window): debounce on the last query.
    std::string last_url_query_;
    std::chrono::steady_clock::time_point last_url_commit_{};

    CameraTransition camera_transition_;
    std::optional<Camera> last_published_camera_;
    bool scene_presented_{false};

    std::optional<ui::PublishDialog> publication;
    std::uint32_t publish_picker_request{};
#ifdef __EMSCRIPTEN__
    std::optional<WebPackage> web_package;
#else
    NativeJob<void> publish_job;
#endif

    EventSession event_session;
    EventView &events = event_session.view;
    std::string picker_format{"auto"};
    std::optional<double> picker_energy_scale;
    std::string undecided_json;
    std::string requested_project_key;
    std::optional<float> project_world_scale{cfg.published_world_scale};
    std::optional<std::uint32_t> project_event_request;
    std::shared_ptr<const BrowserRecording> pending_recording;
    std::size_t pending_ordinal{};
    bool browser_file_pending{};
    bool reading_publication{};
    bool initialized{};
#ifndef __EMSCRIPTEN__
    EventLoadJob event_load;
    void pollEventLoad();
#endif
    void cancelEventRead() {
        pending_recording.reset();
        browser_file_pending = false;
        reading_publication = false;
#ifndef __EMSCRIPTEN__
        event_load.cancel();
#endif
    }
    std::uint32_t requestEvents(std::optional<std::size_t> seek = {}) {
        cancelEventRead();
        if (!seek && event_session.animation.cycling()) {
            ++scene_revision_;
        }
        return event_session.request(seek);
    }
    void stopCycling() {
        if (event_session.animation.cycling()) {
            // Invalidate even a seek already sent to the browser or disk worker.
            requestEvents();
        }
    }
    bool eventReadPending() const {
#ifndef __EMSCRIPTEN__
        return event_load.pending();
#else
        return browser_file_pending || pending_recording;
#endif
    }
    bool canStartCycling() const {
        return event_session.canCycle() && !eventReadPending() && undecided_json.empty() &&
               quality.debug_view == DebugView::Off && !exporter_.active() && !bench_;
    }
    void fetchRecord(std::shared_ptr<const BrowserRecording> source, std::size_t ordinal) {
        const auto request =
            events.source.browser == source ? requestEvents(ordinal) : requestEvents();
        pending_recording = std::move(source);
        reading_publication = pending_recording->published;
        pending_ordinal = ordinal;
        pending_recording->fetch(request, std::span{pending_recording->index}.subspan(ordinal));
    }
    EventRenderer event_renderer;
    OutlineRenderer outline_renderer;
    std::optional<EventOutlines> outlines;
    bool outlines_dirty{};
    bool event_render_failed{};
    bool event_capture{};
    // Keep the detector view through event changes and unloads until a
    // detector is actually ready. Web build-root selections still persist.
    std::optional<ViewerConfigState> detector_view_before_events;
    bool scene_click_armed{};
    PickMode pick_mode{PickMode::Auto};
    DetectorPicker detector_picker;
    std::optional<DetectorTree> geometry;
    std::uint64_t geometry_hash{};
    OutlineRenderer geometry_outline;
    bool geometry_dirty{}, geometry_failed{};
    void resetGeometry();
    void replaceGeometry(std::shared_ptr<const ir::render::Scene> next);
    void uploadGeometryOutline();
    DetectorTree *geometryTree();
    void changeGeometry(GeometryAction action, std::size_t index);
    bool cutReady() const;
    void pickScene(glm::vec2 pixel, glm::vec2 viewport, bool focus);
    void tapScene(glm::vec2 pixel, bool focus);
    float frameMargin(float margin) const;
    SceneRenderer scene_renderer;     ///< draws the uncut base scene
    SceneRenderer cut_renderer;       ///< draws the Boolean-cut scene
    SceneRenderer *active_renderer{}; ///< last renderer drawn; for UI stats
    SceneRenderTarget scene_rt;
    SceneRenderTarget xray_rt;
    ColorRenderTarget display_rt;
    bool display_ready{};
    // AO targets, all sized to ao_resolution_scale of the *scaled* scene
    // resolution (coupled to the depth buffer the GTAO pass reads — computing AO
    // at a different resolution than its source depth quantizes it to the
    // depth-texel grid and looks blocky).
    //
    // `ao_rt_raw` is the GTAO output (transient; only allocated when denoise is
    // on, since denoise reads it and writes the final target). `ao_rt` holds
    // this frame's final AO, sampled while resolving detector color.
    AoRenderTarget ao_rt_raw;
    AoRenderTarget ao_rt;
    bool ao_valid{false};
    AoPass ao_pass;
    AoDenoisePass ao_denoise_pass;
    CompositePass composite;
    ProgressiveAa progressive_aa_;
    ColorRenderTarget aa_history_;
    glm::uvec2 failed_aa_size_{};
    // The composite + ImGui render into this persistent window-sized target
    // instead of straight to the swapchain; blit_pass_ then copies it into the
    // swapchain. "Pause when static" re-presents the cached frame with just the
    // blit (see presentCachedFrame) — cheaper than a full re-render, and it keeps
    // sokol's unconditional D3D11 Present() from scanning out a stale flip-model
    // back buffer on skipped frames (which read as the perf plot going backward).
    SceneRenderTarget present_cache_;
    BlitPass blit_pass_;
    // Per-pass GPU timestamps (real timing on D3D11, no-op elsewhere). Surfaces
    // the GPU cost the CPU submit timers can't see — see gpu_pass_timer.hpp.
    GpuPassTimer gpu_pass_timer_;
    std::string render_quality_key{kRenderQualityStateKey};
    RenderQualitySettings quality_defaults;
    RenderQualitySettings quality;
    Camera camera;

    // ── PNG screenshot export ────────────────────────────────────────────────
    // High-res export: render the scene at the export resolution with every
    // quality knob maxed, composite into a dedicated LDR target, read it back,
    // box-downscale to the requested output size, then write (native) or
    // download (web) a PNG. The whole Idle→Rendering→WaitGpu→Readback machine
    // lives in PngExporter now; render() consults its flags/target each frame,
    // and onFrame drives it via preRender()/postRender(). `export_settings` is
    // the live, UI-edited output size/supersample (the exporter snapshots +
    // clamps it at request time).
    PngExportSettings export_settings;
    PngExporter exporter_;
    // Pending one-shot startup screenshot (set by App::requestScreenshot before
    // run()). Triggered from onFrame once the scene is loaded and settled.
    bool startup_screenshot_pending{false};
    bool startup_screenshot_session_{false};
    std::string startup_screenshot_path;
    PngExportSettings startup_screenshot_settings;

    // Headless benchmark mode (set by App::requestBench before run()). When
    // active, onFrame bypasses the UI/input/idle path and drives `bench_` through
    // a fixed camera/state sequence. The capture members mirror the exporter's
    // grab-then-readback, but at window resolution and the live (not maxed)
    // quality — "the current frame", per the bench design.
    bool bench_pending_{false};
    std::string bench_json_path_;
    std::string bench_scene_label_;
    float bench_render_scale_{1.0f}; // SSAA on the scene/AO passes — push GPU-bound for 4K-equiv
    std::unique_ptr<BenchRunner> bench_;
    std::string bench_capture_request_; // non-empty: composite+read back to this path this frame
    bool bench_capture_issued_{false};  // the grab composite ran in render() this frame
    bool bench_capture_done_{false};    // a capture finished writing since the last bench update
    // Readback runs as a small cross-frame state machine (like PngExporter): the
    // grab composite is issued, a few frames drain the GPU, then the readback is
    // polled until Ready. Doing begin+poll in one frame only works on D3D11's
    // synchronous Map — WebGPU/Metal need to wait, or the PNG is stale/missing.
    enum class BenchCapturePhase { Idle, WaitGpu, Readback };
    BenchCapturePhase bench_capture_phase_{BenchCapturePhase::Idle};
    int bench_capture_wait_{0};          // frames left to drain before readback
    bool bench_readback_started_{false}; // ImageReadback::begin() has been called
    SceneRenderTarget bench_grab_rt_;
    ImageReadback bench_readback_;
    std::uint64_t bench_wait_frames_{0};
    void benchInit();
    void benchFrame();
    void benchCaptureReadback();
    void benchFinishCapture();

    // Procedural IBL bake. Runs on the GPU in a single frame the first time
    // `onFrame` ticks; until then `scene_renderer` samples from 1×1 dummy
    // textures created by `IblResources::createDummy()`. `ibl_settings` is the
    // live, UI-edited tunable (also read by render() for the sun direction); the
    // debounce/dirty/installed state and the bake loop live in `ibl_baker_`,
    // which onFrame drives once per tick. The "Rebake IBL" action and any slider
    // edit flow through the baker (a bake pass cannot be issued from inside the
    // swapchain pass that hosts the UI draw, so it runs at the top of onFrame).
    IblSettings ibl_settings{};
    IblBaker ibl_baker_;
    SkyModel installed_sky_model{ibl_settings.sky_model};

    // CPU-side build orchestration: the BuildSession (walk → parse → import),
    // the off-loop SceneBuildJob (validate → select → dedup → wedge →
    // tessellate), the pristine-inputs cache, the Boolean-cut bookkeeping, the
    // build-progress toast, the root keys, and the persistent error string all
    // live in the controller now. It emits CPU RenderScenes via callbacks the
    // App binds to its GPU/scene state (see onInit). render() reads its
    // cut-built angles; onFrame drives it once per frame. `cut_uploaded` and
    // `last_shown_cut` stay here because they track the App's GPU upload of the
    // cut scene, which the controller doesn't own.
    BuildController build_controller_;
    bool cut_uploaded{false};   ///< whether cut_scene is GPU-resident
    bool last_shown_cut{false}; ///< whether last frame drew the cut scene

    // Pending event files survive replacement of the project in the same gesture.
    EventDrops event_drops;
    std::vector<RetainedModal> active_modals;
    std::uint64_t next_modal_id{1};
    std::uint32_t upload_target{1};
    ui::UiState ui_state;
#ifdef __EMSCRIPTEN__
    WebTouchInput touch;
#endif
    bool web_starting{platform::kIsWeb};
    /// Project-tree directory keys the user has expanded, persisted across
    /// sessions through a custom ImGui .ini settings handler (registered in
    /// onInit). The Project panel reads/writes this via ViewerUiContext.
    std::unordered_set<std::string> project_tree_open_;
    /// Root config/geometry keys the user selected by double-clicking, loaded
    /// from persisted viewer state at startup and re-applied once the web
    /// app-mode project is restored (see applyRestoredRootKeys). Empty when the
    /// user has never made an explicit choice — the archive manifest wins then.
    ProjectManifest persisted_roots_;
    /// One-shot latch: the persisted root selection has been applied to the
    /// current web app-mode project session. Keeps the frame-tick safety net
    /// (applyPersistedRootKeyOverride) from re-imposing the selection after the
    /// user changes it. Reset when a fresh project session begins.
    bool web_root_keys_applied_{false};
    ui::Notifications notifications;
    std::string last_saved_viewer_config_state;
    std::string last_saved_render_quality_state;
    std::string last_saved_imgui_state;
    uint64_t last_persistence_save_time{0};
    ConfigStartupOverrides startup_overrides;

    /// Bounding-sphere radius of the loaded scene; live-only state derived
    /// from the scene geometry, not part of persisted camera state. 0 means
    /// "no scene framed yet" — `dolly` falls back to distance-relative sizing.
    float scene_radius{0.f};
    bool scene_uploaded{false};
    bool camera_framed{false};

    bool window_focused{true};
    bool window_visible{true};

    uint32_t fb_width{0};
    uint32_t fb_height{0};

    uint64_t last_time{0};
    double delta_seconds{0.0};

    // Adaptive render-scale controller. When quality.dynamic_render_scale is on,
    // the offscreen scale drops while the camera moves (to protect framerate)
    // and jumps back up to render_scale_max once it settles; the EMA/lock state
    // and the memory-budget clamp all live inside the controller now. render()
    // feeds it a camera snapshot + per-frame timing and applies the returned
    // scale. (See DynamicRenderScale.)
    DynamicRenderScale dyn_scale_;

    // Sokol-time stamp of the last user-input-class event. Drives the
    // idle-throttle decision: a recent input keeps us at full vsync
    // rate even when the OS reports the window as backgrounded, so
    // scroll-wheel control and the drag overlay stay reactive. 0 means
    // "no input observed yet" — treated as idle.
    uint64_t last_activity_time{0};

    // Changes outside the live camera/configuration, including GPU uploads,
    // event selection and lighting bakes, also invalidate a completed still.
    uint64_t scene_revision_{0};

    uint64_t frame_count{0};
    uint64_t fps_window_start{0};
    float fps{0.f};
    double frame_interval_ms{0.0};
    double render_submit_ms{0.0};
    // Breakdown of render_submit_ms (the "CPU submit" total): `encode_ms` is the
    // CPU time spent encoding the offscreen passes (scene + AO + denoise);
    // `present_ms` covers the swapchain pass — drawable acquisition + composite +
    // ImGui + sg_commit. On Metal the drawable acquisition (sglue_swapchain)
    // blocks on GPU backpressure when the GPU is behind, so present_ms >>
    // encode_ms means the GPU, not CPU submission, is the bottleneck.
    double encode_ms{0.0};
    double present_ms{0.0};
    // Subset of encode_ms: the frame's first sg_begin_pass, which blocks on the
    // in-flight-frames semaphore when the GPU is behind. This is GPU backpressure
    // masquerading as encode time; encode_ms - gpu_wait_ms is the true CPU encode.
    double gpu_wait_ms{0.0};
    double scene_submit_ms{0.0};
    // sokol per-frame draw-submission counters, snapshotted after sg_commit().
    // Surfaced in the Debug panel to attribute the CPU encode cost (pipeline
    // switches, bind/uniform/draw counts, redundant-bind skips).
    sg_frame_stats render_stats{};
    // Rolling per-frame timing history feeding the Debug panel's live graphs.
    ui::PerfHistory perf_history;

    ScrollInputMode scroll_input_mode{ScrollInputMode::Wheel};
    float pending_scroll_x{0.f};
    float pending_scroll_y{0.f};
    uint32_t pending_scroll_modifiers{0};
    uint64_t last_scroll_time{0};
    int smooth_scroll_score{0};
    int wheel_scroll_score{0};
    bool scroll_seq_pan{false};      // gesture mode at sequence start: Shift (pan) held
    bool scroll_seq_zoom{false};     // gesture mode at sequence start: Ctrl/Super (zoom) held
    bool scroll_seq_canceled{false}; // a modifier changed mid-sequence — swallow the kinetic tail

    explicit Impl(Config c)
        : cfg(std::move(c)), launch_had_initial_camera(cfg.initial_camera.has_value()),
          project_(platform::makeEmptyBag()), startup_overrides(std::move(cfg.startup_overrides)) {
        window_customization.restore_placement = cfg.presentation != PresentationMode::Surface;
    }

    void onInit();
    float configuredEventScale() const {
        return cfg.event_world_scale_explicit ? cfg.event_world_scale
                                              : project_world_scale.value_or(cfg.event_world_scale);
    }
    float eventScale() const {
        return events.current.source.valid() ? events.current.world_scale : configuredEventScale();
    }
    EventDisplayOptions eventOptions(float scale) const {
        return {.world_scale = scale,
                .cell_cut = cfg.event_cut,
                .field_z = events.current.field_z,
                .all_states = events.current.all_states,
                .calo = events.current.calo,
                .projection = scene_uploaded ? build_controller_.caloProjection() : nullptr};
    }
    void openEvents(std::uint32_t request, EventSource source, std::size_t index = 0);
    void readEvents(std::uint32_t request, std::string_view json, std::string_view format,
                    std::optional<double> scale, std::string project_key = {});
    void projectSettingsChanged();
    std::string publicationUnitsNotice(const ProjectManifest &manifest) const;
    void projectMemberChanged(std::string_view key, std::string_view destination = {});
    void openProjectEvent(const ArchiveProjectFs &archive, const ProjectManifest &manifest);
    void eventInstalled();
    void selectEvent(std::size_t index, float scale);
    void frameEvent();
    void resetOutlines();
    float effectiveEventScale(const EventScene &event) const;
    void prepareEventGeometry();
    void outlineError(const std::string &message);
    void clearEvents(bool detach = true);
    void expireFile();
    void clearEventDisplay();
    void eventError(const std::string &message);
    ViewerContent content() const {
        return {.has_detector = static_cast<bool>(scene),
                .has_event = events.current.instance_count != 0 || events.visible_outlines != 0,
                .has_roots = !build_controller_.rootGeometryKey().empty() ||
                             !build_controller_.rootConfigKey().empty()};
    }
    bool displayReady() const { return content().captureReady(scene_uploaded); }
    void onFrame();
    void onEvent(const sapp_event *ev);
    void onCleanup();
    void loadViewerConfigState();
    /// Read just the persisted build-root selection from storage into the stash.
    /// Synchronous (localStorage), so it can run before the async IDB project
    /// restore is kicked — otherwise onProjectBlobLoaded can apply an empty stash
    /// and latch out the real keys (a startup race).
    void stashPersistedRootKeys();
    void applyStartupOverrides();
    void loadImGuiState();
    [[nodiscard]] std::string currentViewerConfigStateToml() const;
    /// Root selection changes force an immediate save, bypassing the throttle.
    void persistViewerConfigState(bool force);
    void loadRenderQualityState();
    [[nodiscard]] std::string currentRenderQualityStateToml() const;
    void savePersistentState(bool force);

    void classifyScroll(float scroll_x, float scroll_y);
    void handleScrollEvent(const sapp_event *ev, bool imgui_handled);
    [[nodiscard]] bool shouldThrottleIdle() const;

    // True while any async work that mutates the rendered scene is in flight:
    // the IBL bake, a geometry build, an un-uploaded scene/cut, or a pending
    // cut rebuild. The frame loop consults it to decide whether it may idle,
    // throttle to a low rate, or hold a cached still. Computed identically at
    // three sites in render()/onFrame(); centralized here.
    [[nodiscard]] bool jobsRunning(bool include_build = true) const {
        if (publication && (publication->busy || pending_change_ || !active_modals.empty())) {
            return true;
        }
#ifndef __EMSCRIPTEN__
        if (event_load.busy()) {
            return true;
        }
#endif
        const auto cut = booleanCutStatus();
        return !ibl_baker_.installed() || (include_build && cut.build_in_progress) ||
               cut.cut_upload_pending || cut.rebuild_pending ||
               (scene && !scene_uploaded && scene_renderer.uploadError().empty());
    }

    void updateCameraInput();
    void applyInitialCamera();
    void render(bool loading_screen = false);
    // Present-cache helpers. ensurePresentCache (re)allocates present_cache_ to
    // the window size + swapchain formats; blitPresentCacheToSwapchain copies it
    // into the current frame's swapchain; presentCachedFrame issues a complete
    // cheap frame (blit + commit) that re-presents the last full frame — used by
    // the throttle gates instead of an early return so D3D11 never presents a
    // stale flip-model buffer. Returns false (does nothing) if no valid cache
    // exists yet or the window size changed, so the caller renders normally.
    void ensurePresentCache();
    void beginPresentPass(bool clear);
    void blitPresentCacheToSwapchain();
    [[nodiscard]] bool presentCachedFrame();
    // Per-pixel byte cost of the resolution-scaling offscreen targets (scene
    // color + depth, plus the AO targets when AO is on), derived from the live
    // backend pixel formats. Fed to DynamicRenderScale, which owns the
    // memory-budget clamp arithmetic (the GPU-format part stays here; the pure
    // math moved into the controller).
    [[nodiscard]] float sceneTargetBytesPerScenePx(bool xray, bool display) const;
    void ensureSceneTarget(uint32_t width, uint32_t height);
    void syncBrowserUrl() const;
    void addProjectPath(const std::filesystem::path &path);
    void addProjectBytes(const std::string &filename, std::span<const std::byte> bytes);
    void includeCurrentEvent();
    void bindEventAuthoring(ui::UiActions &actions, const ProjectManifest &manifest);
    void bindPlatformActions(ui::UiActions &actions);
    void removeProjectKey(const std::string &key);
    void moveProjectKey(const std::string &from_key, const std::string &dest_dir_key);
    void openArchiveFromBytes(std::span<const std::byte> bytes);
    void openArchiveRemote(std::span<const std::byte> bytes, bool locked);
    void reportArchiveError(std::string message);
    void requestProjectChange(ProjectChange action, std::unique_ptr<ProjectFs> next = {},
                              bool locked = false, std::function<void()> after_install = {});
    void promptProjectChange();
    void finishProjectChange();
    void closeProject();
    std::unique_ptr<ProjectFs> emptyProject();
    void installProject(std::unique_ptr<ProjectFs> proj, bool locked);
    void applyProjectManifest();
    /// Apply the archive manifest's preconfig, then (web app mode) override with
    /// the user's persisted double-click root selection for keys that still
    /// resolve. Used on async project restore so a reload reproduces the choice.
    void applyRestoredRootKeys();
    /// Apply just the persisted root selection (web app mode) to any root whose
    /// key resolves, and latch web_root_keys_applied_. Idempotent; the safety net
    /// in tickWebProjectPersistence calls this once the project has content, so
    /// the selection is restored independent of the async IDB working-set load.
    void applyPersistedRootKeyOverride();
    void createArchiveFromScene();

    void beginPublish();
    void publishPackage();
    void drawPublishDialog(const ui::UiActions &actions);
    void publishFailed(std::string_view error);

    // Web application-mode project persistence (IndexedDB). No-ops on native and
    // in web viewer mode; see the strategy doc §3.2 / R2.
    [[nodiscard]] bool webAppModeProject() const;
    void tickWebProjectPersistence();
    void flushWebProjectPersistence();
    void onProjectBlobLoaded(std::span<const std::byte> bytes, bool success);
    void onProjectBlobSaved(std::uint32_t request, bool success);
    void restoreWebProjectFromIdb();
    void saveActiveArchiveTo(const std::filesystem::path &path);
    void enqueueModal(RetainedModal modal);
    void enqueueProjectDropModal(ProjectDropDecision decision, std::function<void()> on_confirm);
    void promptEventDrop();
    void renderActiveModal();
    [[nodiscard]] std::string browserUrlStateQuery(bool include_view, bool include_camera) const;
    void tickUrlSync();

    void setCameraPose(const Camera &pose, bool animate);
    void tickCameraTransition();
    void processCommands();
    void publishPresentedFrame();

    /// Boolean-cut pipeline snapshot for the "scene is finished" gates (headless
    /// screenshot, embed ScenePresented). See scene_present_gate.hpp.
    [[nodiscard]] BooleanCutStatus booleanCutStatus() const {
        const auto session_phase = build_controller_.session().phase();
        return BooleanCutStatus{
            .enabled = cfg.boolean_cut,
            .cut_uploaded = cut_uploaded,
            .cut_upload_pending = cut_scene && !cut_uploaded && cut_renderer.uploadError().empty(),
            .build_in_progress = build_controller_.inProgress() ||
                                 session_phase == BuildPhase::Stale ||
                                 session_phase == BuildPhase::ResolvedReady,
            .rebuild_pending = build_controller_.pendingCutRebuild(),
            .built_start_deg = build_controller_.cutBuiltStartDeg(),
            .built_end_deg = build_controller_.cutBuiltEndDeg(),
            .committed_start_deg = cfg.angle_cut_start_deg,
            .committed_end_deg = cfg.angle_cut_end_deg,
        };
    }

    static void initCb(void *user) { static_cast<Impl *>(user)->onInit(); }
    static void frameCb(void *user) { static_cast<Impl *>(user)->onFrame(); }
    static void eventCb(const sapp_event *ev, void *user) {
        static_cast<Impl *>(user)->onEvent(ev);
    }
    static void cleanupCb(void *user) { static_cast<Impl *>(user)->onCleanup(); }
};

void App::Impl::loadViewerConfigState() {
    if (cfg.presentation == PresentationMode::Surface) {
        return; // the host owns all state; never read localStorage
    }
    auto bytes = platform_->loadPersistentText(viewer_state_key);
    if (!bytes || bytes->empty()) {
        return;
    }
    auto state = viewerConfigStateFromToml(*bytes);
    if (!state) {
        std::println(stderr, "viewer: ignoring invalid persisted viewer state");
        return;
    }
    if (detector_view_before_events) {
        detector_view_before_events = *state;
    }
    ui_state.show_project = state->show_project;
    ui_state.show_geometry = state->show_geometry;
    ui_state.show_status = state->show_status;
    ui_state.show_view = state->show_view;
    ui_state.show_debug = state->show_debug;
    ui_state.show_sync = state->show_sync;
    ui_state.url_sync_continuous = state->url_sync_continuous;
    ui_state.url_sync_camera = state->url_sync_camera;
    ui_state.url_sync_view = state->url_sync_view;
    // Stash the persisted build-root selection; it can't be applied yet because
    // the (web) project is restored asynchronously — applyRestoredRootKeys does
    // it once the working set is in hand.
    persisted_roots_ = {state->root_config_key, state->root_geometry_key};

    const bool keep_launch_camera = launch_had_initial_camera || events.current.source.valid();
    applyViewerConfigState(*state, cfg, keep_launch_camera ? nullptr : &camera);
    if (!keep_launch_camera && state->camera.has_value()) {
        cfg.initial_camera = *state->camera;
    }
    last_saved_viewer_config_state = currentViewerConfigStateToml();
}

void App::Impl::applyStartupOverrides() {
    applyViewerStartupOverrides(startup_overrides, cfg, &camera);
    if (startup_overrides.background) {
        quality.background_override = startup_overrides.background;
    }
    events.dark_background = !quality.background_override;
    last_saved_viewer_config_state = currentViewerConfigStateToml();
}

void App::Impl::loadImGuiState() {
    if (cfg.presentation == PresentationMode::Surface) {
        return;
    }
    auto bytes = platform_->loadPersistentText(kImGuiStateKey);
    if (!bytes || bytes->empty()) {
        return;
    }
    ImGui::LoadIniSettingsFromMemory(bytes->data(), bytes->size());
    // Older layouts predate Geometry. Use the saved dock even if Project is
    // closed, and preserve explicit placements (including floating windows).
    if (!ImGui::FindWindowSettingsByID(ImHashStr("Geometry"))) {
        for (const char *name : {"Project", "Events", "View", "Debug", "Status"}) {
            const auto *panel = ImGui::FindWindowSettingsByID(ImHashStr(name));
            if (panel && panel->DockId && ImGui::DockBuilderGetNode(panel->DockId)) {
                ImGui::DockBuilderDockWindow("Geometry", panel->DockId);
                break;
            }
        }
    }
    last_saved_imgui_state = *bytes;
    // A Basic-only session can save project tree state before the first dock exists.
    ui_state.dockspace_built = ui::hasViewerDockspace();
}

std::string App::Impl::currentViewerConfigStateToml() const {
    auto state = viewerConfigStateFrom(
        cfg, camera, detector_view_before_events ? &*detector_view_before_events : nullptr);
    state.show_project = ui_state.show_project;
    state.show_geometry = ui_state.show_geometry;
    state.show_status = ui_state.show_status;
    state.show_view = ui_state.show_view;
    state.show_debug = ui_state.show_debug;
    state.show_sync = ui_state.show_sync;
    state.url_sync_continuous = ui_state.url_sync_continuous;
    state.url_sync_camera = ui_state.url_sync_camera;
    state.url_sync_view = ui_state.url_sync_view;
    // The browser stores selection alongside its IDB project. Native loose
    // projects store the same keys in their own recovery directory.
    if (webAppModeProject()) {
        auto roots =
            web_persistence_.rootsForSave(persisted_roots_, {build_controller_.rootConfigKey(),
                                                             build_controller_.rootGeometryKey()});
        state.root_config_key = std::move(roots.config_key);
        state.root_geometry_key = std::move(roots.geometry_key);
    }
    return viewerConfigStateToToml(state);
}

void App::Impl::persistViewerConfigState(bool force) {
    if (event_capture || !canSaveViewerState(cfg, camera_framed)) {
        return;
    }
    const std::string viewer_state = currentViewerConfigStateToml();
    if (force || viewer_state != last_saved_viewer_config_state) {
        platform_->savePersistentText(viewer_state_key, viewer_state);
        last_saved_viewer_config_state = viewer_state;
    }
}

void App::Impl::loadRenderQualityState() {
    if (cfg.presentation == PresentationMode::Surface) {
        return;
    }
    auto bytes = platform_->loadPersistentText(render_quality_key);
    const bool seed_mobile = render_quality_key == kMobileRenderQualityStateKey && !bytes;
    if (seed_mobile) {
        bytes = platform_->loadPersistentText(kRenderQualityStateKey);
    }
    if (!bytes || bytes->empty()) {
        return;
    }
    auto state = renderQualityStateFromToml(*bytes);
    if (!state) {
        std::println(stderr, "viewer: ignoring invalid persisted render quality state");
        return;
    }
    // Native setProject() may already have applied the archive's [view] defaults.
    state->background_override = quality.background_override;
    quality = seed_mobile ? mobileRenderQualityDefaults(*state) : *state;
    if (!seed_mobile) {
        last_saved_render_quality_state = currentRenderQualityStateToml();
    }
}

std::string App::Impl::currentRenderQualityStateToml() const {
    return renderQualityStateToToml(quality);
}

void App::Impl::savePersistentState(bool force) {
    if (event_capture || cfg.presentation == PresentationMode::Surface) {
        return; // surface mode never writes localStorage (host owns state)
    }
    const uint64_t now = stm_now();
    if (!force && last_persistence_save_time != 0 &&
        stm_sec(stm_diff(now, last_persistence_save_time)) < kPersistenceSaveIntervalSeconds) {
        return;
    }

#ifndef __EMSCRIPTEN__
    if (auto *bag = dynamic_cast<NativeBagProjectFs *>(project_.get())) {
        bag->rememberRoots(
            {build_controller_.rootConfigKey(), build_controller_.rootGeometryKey()});
    }
#endif
    persistViewerConfigState(force);

    // Bench and headless screenshot modes intentionally override quality/view
    // settings at runtime (fixed scale, one-shot background). Keep those
    // transient overrides out of persisted viewer quality so they don't clobber
    // the user's interactive profile.
    if (!bench_pending_ && !startup_screenshot_session_) {
        const std::string render_quality_state = currentRenderQualityStateToml();
        if (force || render_quality_state != last_saved_render_quality_state) {
            platform_->savePersistentText(render_quality_key, render_quality_state);
            last_saved_render_quality_state = render_quality_state;
        }
    }

    ImGuiIO &io = ImGui::GetIO();
    if (!ui_state.compact && (force || io.WantSaveIniSettings)) {
        std::size_t size = 0;
        const char *data = ImGui::SaveIniSettingsToMemory(&size);
        std::string imgui_state{data, size};
        if (force || imgui_state != last_saved_imgui_state) {
            platform_->savePersistentText(kImGuiStateKey, imgui_state);
            last_saved_imgui_state = std::move(imgui_state);
        }
        io.WantSaveIniSettings = false;
    }

    last_persistence_save_time = now;
}

void App::Impl::onInit() {
    ui_state.mode = ui::initialDesktopMode(cfg);
#ifndef __EMSCRIPTEN__
    // Apply native window colors before graphics initialization can expose
    // the default white window during a cold launch.
    platform_->attachWindow(window_customization);
#endif
    platform::webStartupStatus("Preparing graphics");
#ifdef __EMSCRIPTEN__
    // Choose the profile before restoring settings. Rotating a phone or
    // switching layouts shouldn't change the lights or trigger another bake.
    platform_->beginFrameWindowSync();
    if (platform_->windowState().prefers_compact_ui) {
        render_quality_key = kMobileRenderQualityStateKey;
        quality_defaults = mobileRenderQualityDefaults();
        quality.sky_model = quality_defaults.sky_model;
        quality.wedge_light = quality_defaults.wedge_light;
        ibl_settings.brdf_samples = 128;
        ibl_settings.irradiance_samples = 128;
        ibl_settings.prefilter_samples = 64;
    }
#endif
    if (cfg.live_events) {
        ui_state.show_events = ui_state.focus_events = true;
    }
    // A scripted event capture must not inherit an unrelated saved detector
    // camera, wedge or debug view, or write those transient settings back.
    event_capture = events.current.source.valid() && (bench_pending_ || startup_screenshot_pending);
    if (!event_capture) {
        if (!scene && events.current.source.valid()) {
            detector_view_before_events.emplace();
        }
        loadViewerConfigState();
        loadRenderQualityState();
        if (content().eventOnly()) {
            cfg.angle_cut = false;
            cfg.boolean_cut = false;
        }
    }
    applyStartupOverrides();

    sg_desc gfx_desc{};
    gfx_desc.environment = sglue_environment();
    gfx_desc.logger.func = slog_func;
    // Default sokol pool sizes (128 buffers / 128 images / 64 pipelines /
    // 16 passes) are tuned for sample programs. ODD scenes carry ~1k mesh
    // assets, each consuming a vbuf + an ibuf — bump generously so we
    // don't have to retune per dataset.
    gfx_desc.buffer_pool_size = 8192;
    // Large cut scenes can have tens of thousands of draw groups. Uniform
    // updates are aligned to 256 bytes; the default 4 MiB is insufficient.
    gfx_desc.uniform_buffer_size = 64 * 1024 * 1024;
    gfx_desc.image_pool_size = 1024;
    gfx_desc.shader_pool_size = 256;
    gfx_desc.pipeline_pool_size = 256;
    sg_setup(&gfx_desc);
    // Per-frame draw-submission counters (apply_pipeline/bindings/uniforms/draw
    // + backend bind set-vs-skip), surfaced in the Debug panel to diagnose CPU
    // submit cost. Cheap — just increments while encoding.
    sg_enable_stats();

    // The renderer initialises with 1×1 placeholder IBL textures so the
    // first frame can draw before the GPU bake runs; onFrame swaps in the
    // real result on the first tick.
    scene_renderer.initialize();
    cut_renderer.initialize();
    active_renderer = &scene_renderer;
    ao_pass.initialize();
    ao_denoise_pass.initialize();

    // Wire the IBL bake: the baker owns the debounce/dirty/installed state and
    // decides *when* to bake; the GPU bake + install into both renderers + the
    // first/rebake toast live here (the App owns the GPU + notification surface).
    // The IBL images are reference-counted (SharedImage), so the two installs
    // share one bake and free when the last renderer releases.
    ibl_baker_.setBake([this](const IblSettings &settings, bool first) {
        const auto bake_start = std::chrono::steady_clock::now();
        const auto baked = bakeIblGpu(settings);
        scene_renderer.installIbl(baked);
        cut_renderer.installIbl(baked);
        installed_sky_model = settings.sky_model;
        ++scene_revision_;
        const auto elapsed_ms =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - bake_start)
                .count();
        if (first) {
            std::println("viewer: IBL bake complete ({:.1f} ms)", elapsed_ms);
        } else {
            std::println("viewer: IBL rebake complete ({:.1f} ms)", elapsed_ms);
            notifications.info("IBL rebake complete");
        }
    });

    // Wire the PNG exporter: it owns the export state machine; the App owns the
    // notification surface, the screenshot filename, the HDR capability query,
    // the platform save (native cwd / web download), and the quit-on-done hook.
    exporter_.configure(PngExporter::Deps{
        .notifications = &notifications,
        .make_filename = [] { return makeScreenshotFilename(); },
        .hdr_supported = [] { return hdrSupported(); },
        .save_image =
            [this](const std::string &filename, std::span<const std::byte> bytes) {
                return platform_->saveExportedImage(filename, bytes);
            },
        .on_quit = [] { sapp_quit(); },
    });

    // Wire the build controller: it owns the CPU build orchestration and hands
    // finished scenes back through these callbacks. The App binds them to its
    // GPU/scene state — GPU uploads still happen in render().
    build_controller_.configure(&notifications,
                                BuildController::Callbacks{
                                    .on_base_scene_ready =
                                        [this](std::shared_ptr<const ir::render::Scene> s) {
                                            platform::webStartupStatus("Uploading scene");
                                            replaceGeometry(std::move(s));
                                            resetOutlines();
                                            scene_renderer.clearScene();
                                            scene_uploaded = false;
                                            scene_presented_ = false;
                                        },
                                    .on_cut_scene_ready =
                                        [this](std::shared_ptr<const ir::render::Scene> s) {
                                            detector_picker.clear();
                                            cut_scene = std::move(s);
                                            cut_renderer.clearScene();
                                            cut_uploaded = false;
                                        },
                                    .on_project_build_starting =
                                        [this] {
                                            platform::webStartupStatus("Building scene");
                                            // A new base build invalidates any
                                            // resident cut bake.
                                            detector_picker.clear();
                                            cut_scene.reset();
                                            cut_uploaded = false;
                                            cut_renderer.clearScene();
                                        },
                                });
    composite.initialize();
    blit_pass_.initialize();

    stm_setup();
    last_time = stm_now();

    IMGUI_CHECKVERSION();
    // simgui_setup creates the ImGui context, applies the dark style, and
    // sets ini_filename internally — DO NOT call ImGui::CreateContext or
    // ImGui::StyleColorsDark here, that would double-init and crash on
    // simgui_shutdown.
    ImGui_ImplSokol_Init();
    ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_DockingEnable;

    // Ride the existing imgui.ini persistence to remember which Project-tree
    // directories are expanded. ImGui serializes window/dock layout but never
    // tree-node open state, so we store the expanded directory keys ourselves.
    // Registered before loadImGuiState() so ReadLine restores the set on load.
    {
        ImGuiSettingsHandler h;
        h.TypeName = "ProjectTree";
        h.TypeHash = ImHashStr("ProjectTree");
        h.UserData = this;
        h.ClearAllFn = [](ImGuiContext *, ImGuiSettingsHandler *handler) {
            static_cast<Impl *>(handler->UserData)->project_tree_open_.clear();
        };
        h.ReadOpenFn = [](ImGuiContext *, ImGuiSettingsHandler *handler, const char *) -> void * {
            // Non-null tells ImGui to feed subsequent lines to ReadLineFn; the
            // pointer value itself is unused (single "[State]" entry).
            return handler;
        };
        h.ReadLineFn = [](ImGuiContext *, ImGuiSettingsHandler *handler, void *, const char *line) {
            constexpr std::string_view kPrefix = "Path=";
            std::string_view sv{line};
            if (sv.substr(0, kPrefix.size()) == kPrefix) {
                static_cast<Impl *>(handler->UserData)
                    ->project_tree_open_.emplace(sv.substr(kPrefix.size()));
            }
        };
        h.WriteAllFn = [](ImGuiContext *, ImGuiSettingsHandler *handler, ImGuiTextBuffer *buf) {
            const auto &open = static_cast<Impl *>(handler->UserData)->project_tree_open_;
            // Emit in a stable (sorted) order so the persisted blob only changes
            // when the set changes, not on unordered-set rehash.
            std::vector<const std::string *> keys;
            keys.reserve(open.size());
            for (const auto &k : open) {
                keys.push_back(&k);
            }
            std::sort(keys.begin(), keys.end(),
                      [](const std::string *a, const std::string *b) { return *a < *b; });
            buf->append("[ProjectTree][State]\n");
            for (const auto *k : keys) {
                buf->appendf("Path=%s\n", k->c_str());
            }
            buf->append("\n");
        };
        ImGui::AddSettingsHandler(&h);
    }

    loadImGuiState();
    ui::applyViewerStyle();
    ui::icon_font::mergeIntoLastFont();
    project_->setLogSink(&notifications);
    build_controller_.session().setLogSink(&notifications);

    fb_width = static_cast<uint32_t>(sapp_width());
    fb_height = static_cast<uint32_t>(sapp_height());
#ifdef __EMSCRIPTEN__
    // The web platform installs its safe-area callback on the ImGui context.
    platform_->attachWindow(window_customization);
#endif
    initialized = true;
#ifdef __EMSCRIPTEN__
    platform::webStartupStatus(archive_fetch_pending ? "Loading project" : "Preparing lighting");
#else
    if (cfg.desktop_app) {
        startDesktopProject();
    }
#endif

    if (events.current.source.valid()) {
        try {
            if ((bench_pending_ || startup_screenshot_pending) && !events.current.instance_count &&
                !scene && build_controller_.rootGeometryKey().empty()) {
                throw std::runtime_error("The selected event has no drawable objects");
            }
            event_renderer.upload(events.current);
            prepareEventGeometry();
        } catch (const std::exception &error) {
            eventError(error.what());
        }
    }
    benchInit();
}

void App::Impl::resetOutlines() {
    outlines.reset();
    outline_renderer.clear();
    events.visible_outlines = 0;
    events.outline_note.clear();
    outlines_dirty = false;
}

void App::Impl::outlineError(const std::string &message) {
    resetOutlines();
    events.outline_note = "Outlines unavailable: " + message;
    std::println(stderr, "viewer: {}", events.outline_note);
    if (bench_pending_ || bench_ || startup_screenshot_pending || exporter_.active()) {
        event_render_failed = true;
        sapp_quit();
    }
}

float App::Impl::effectiveEventScale(const EventScene &event) const {
    // The catalog match is local to this event, even within a recording.
    const auto &sceneSource = build_controller_.sourceScene();
    if (scene_uploaded && sceneSource && !cfg.event_world_scale_explicit && !project_world_scale) {
        return eventDetectorScale(event, *sceneSource).value_or(cfg.event_world_scale);
    }
    return configuredEventScale();
}

void App::Impl::prepareEventGeometry() {
    events.visible_outlines = 0;
    events.outline_note.clear();
    const auto &sceneSource = build_controller_.sourceScene();
    const float scale = effectiveEventScale(events.current.source);
    const auto options = eventOptions(scale);
    if (cfg.connection) {
        cfg.connection->setEventOptions(options);
    }
    // The event and the uncut detector can arrive in either order. Rebuild
    // only if changing the projection could move a resident tower.
    const auto &current = events.current;
    const bool reproject = current.projection != options.projection &&
                           (current.surface_towers || current.fallback_towers);
    if (scale != eventScale() || reproject) {
        try {
            event_session.rebuild(options,
                                  [this](const auto &data) { event_renderer.upload(data); });
        } catch (const std::exception &error) {
            outlineError(error.what());
            return;
        }
    }
    if (!events.current.has_elements) {
        // Keep local meshes across gaps, but retire every previous contributor.
        if (outlines) {
            outlines->prepare({});
            outline_renderer.setInstances({});
        }
        return;
    }
    try {
        std::string mismatch;
        if (!scene_uploaded || !sceneSource ||
            !matchEventDetector(events.current.source, *sceneSource, events.current.world_scale,
                                mismatch)) {
            resetOutlines();
            events.outline_note = mismatch.empty()
                                      ? "Load the matching detector geometry for sensor outlines."
                                      : std::move(mismatch);
            return;
        }
        if (!outlines || !outlines->matchesSource(*sceneSource)) {
            resetOutlines();
            outlines.emplace(ir::semantic::ElementCatalog{sceneSource});
        }
        const auto previous = outlines->meshes().size();
        outlines->prepare(events.current);
        if (outlines->meshes().size() != previous) {
            outline_renderer.upload(outlines->meshes());
        }
        if (outlines->unresolved()) {
            events.outline_note = std::format("{} unresolved elements", outlines->unresolved());
        }
        outlines_dirty = true;
    } catch (const std::exception &error) {
        outlineError(error.what());
    }
}

float App::Impl::frameMargin(float margin) const {
    // frameBounds fits the vertical FOV. In portrait the width is limiting.
    if (ui_state.compact && fb_width > 0 && fb_width < fb_height) {
        return margin * static_cast<float>(fb_height) / static_cast<float>(fb_width);
    }
    return margin;
}

void App::Impl::frameEvent() {
    const auto *sensors = outlines && events.show_outlines ? &*outlines : nullptr;
    if (const auto bounds = eventFrameBounds(events.current, sensors)) {
        scene_radius = camera.frameBounds(bounds->min, bounds->max, frameMargin(1.35f));
        camera_framed = true;
        ++scene_revision_;
    }
}

void App::Impl::clearEvents(bool detach) {
    cancelEventRead();
    undecided_json.clear();
    if (detach) {
        event_session.clear();
    } else {
        event_session.clearView();
    }
    clearEventDisplay();
}

void App::Impl::expireFile() {
    if (events.loading_index) {
        cancelEventRead();
    }
    event_session.expireFile();
    clearEventDisplay();
}

void App::Impl::clearEventDisplay() {
    resetOutlines();
    event_renderer.clear();
    scene_click_armed = false;
    if (cfg.connection) {
        cfg.connection->setEventOptions(eventOptions(configuredEventScale()));
    }
    events.dark_background = !quality.background_override;
    ++scene_revision_;
    if (!scene) {
        camera_framed = false;
    }
}

void App::Impl::eventError(const std::string &message) {
    if (const auto &step = event_session.step()) {
        step->fail(message);
    }
    std::println(stderr, "viewer: {}", message);
    notifications.error(message);
    clearEvents(false);
    if (bench_pending_ || bench_ || startup_screenshot_pending || exporter_.active()) {
        event_render_failed = true;
        sapp_quit();
    }
}

void App::Impl::openEvents(std::uint32_t request, EventSource source, std::size_t index) {
    try {
        if (event_session.open(request, std::move(source), index,
                               eventOptions(configuredEventScale()), [this](const auto &data) {
                                   if (initialized) {
                                       event_renderer.upload(data);
                                   }
                               })) {
            // WebGPU startup is asynchronous. Let onInit upload an event
            // that reached us before Sokol created the rendering device.
            if (initialized) {
                eventInstalled();
            }
            // A timed browser seek must not reopen a panel the user closed.
            if (!event_session.animation.cycling()) {
                ui_state.show_events = ui_state.focus_events = true;
            }
        }
    } catch (const std::exception &error) {
        stopCycling();
        notifications.error(error.what());
    }
}

void App::Impl::readEvents(std::uint32_t request, std::string_view json, std::string_view format,
                           std::optional<double> scale, std::string project_key) {
    if (!event_session.current(request)) {
        if (event_session.attached()) {
            notifications.info("Stop the live event before opening a file.");
        }
        return;
    }
    browser_file_pending = false;
    requested_project_key = project_key;
    if (!project_key.empty()) {
        project_event_request = request;
    }
    last_activity_time = stm_now();
#ifndef __EMSCRIPTEN__
    event_load.start({.request = request,
                      .input = std::string{json},
                      .options = eventOptions(configuredEventScale()),
                      .format = std::string{format},
                      .energy_scale = scale,
                      .project_key = std::move(project_key)});
#else
    try {
        auto source = loadEvents(json, format, scale);
        source.project_key = std::move(project_key);
        openEvents(request, std::move(source));
    } catch (const Error &error) {
        if (error.code() == codes::kFatalEventFormatUnknown && format == "auto") {
            undecided_json = json;
            ui_state.show_events = ui_state.focus_events = true;
        } else {
            notifications.error(error.context().empty()
                                    ? std::string(error.what())
                                    : std::format("{}: {}", error.context(), error.what()));
        }
    } catch (const std::exception &error) {
        notifications.error(error.what());
    }
#endif
}

#ifndef __EMSCRIPTEN__
void App::Impl::pollEventLoad() {
    auto result = event_load.poll();
    if (!result || !event_session.current(result->request)) {
        return;
    }
    last_activity_time = stm_now();
    const auto options = eventOptions(effectiveEventScale(result->data.source));
    if (!result->error && result->options != options) {
        // Detector projection, units or track display may have changed. Reuse
        // the immutable rows, keeping the replacement CPU work off this frame.
        event_load.start({.request = result->request,
                          .input = std::move(result->source),
                          .options = options,
                          .index = result->index,
                          .decoded = std::move(result->data.source)});
        return;
    }
    const bool seek = events.loading_index.has_value();
    events.loading_index.reset();
    if (!result->undecided_json.empty()) {
        undecided_json = std::move(result->undecided_json);
        ui_state.show_events = ui_state.focus_events = true;
        return;
    }
    try {
        if (result->error) {
            std::rethrow_exception(result->error);
        }
        if (event_session.open(
                result->request, std::move(result->source), result->index, options,
                [this](const auto &data) { event_renderer.upload(data); },
                std::move(result->data))) {
            eventInstalled();
            if (!seek) {
                ui_state.show_events = ui_state.focus_events = true;
            }
        }
    } catch (const Error &error) {
        stopCycling();
        notifications.error(error.context().empty()
                                ? std::string(error.what())
                                : std::format("{}: {}", error.context(), error.what()));
    } catch (const std::exception &error) {
        stopCycling();
        notifications.error(error.what());
    }
}
#endif

void App::Impl::eventInstalled() {
    pending_recording.reset();
    undecided_json = {};
    if (!scene_uploaded && !detector_view_before_events) {
        detector_view_before_events = viewerConfigStateFrom(cfg, camera);
    }
    scene_click_armed = false;
    prepareEventGeometry();
    // A previous detector's saved camera can be far outside the first event.
    // Preserve explicit launch and host poses, and the camera on later steps.
    if (!scene_uploaded && !camera_framed) {
        frameEvent();
        if (camera_framed && content().eventOnly() &&
            (launch_had_initial_camera || startup_overrides.camera)) {
            applyInitialCamera();
        }
    }
    last_activity_time = stm_now();
    ++scene_revision_;
}

void App::Impl::selectEvent(std::size_t index, float scale) {
    try {
        const bool changed_units = eventScale() != scale;
        const bool navigating = index != events.index;
        if (navigating || (events.loading_index && !changed_units)) {
            if (events.source.browser) {
                fetchRecord(events.source.browser, index);
                return;
            }
#ifndef __EMSCRIPTEN__
            if (events.source.recording) {
                if (index == events.index) {
                    requestEvents();
                    return; // Back to the displayed event cancels a pending seek.
                }
                const auto request = requestEvents(index);
                event_load.start({.request = request,
                                  .input = events.source,
                                  .options = eventOptions(scale),
                                  .index = index});
                return;
            }
#endif
        }
        event_session.select(index, eventOptions(scale),
                             [this](const auto &data) { event_renderer.upload(data); });
        if (navigating) {
            // A successful in-memory seek invalidates the outstanding request
            // in EventSession. Release its file and loading state here too.
            cancelEventRead();
        }
        scene_click_armed = false;
        const bool reframe = !scene_uploaded && (!camera_framed || changed_units);
        if (changed_units) {
            cfg.event_world_scale_explicit = true;
            cfg.event_world_scale = scale;
        }
        prepareEventGeometry();
        if (reframe) {
            frameEvent();
        }
        ++scene_revision_;
    } catch (const std::exception &error) {
        stopCycling();
        notifications.error(error.what());
    }
}

void App::Impl::benchInit() {
    if (!bench_pending_) {
        return;
    }
    // Determinism, asserted after persisted config/quality has loaded (it could
    // otherwise clobber these). No idle/throttle/cap, fixed resolution, cut on for
    // the first build. vsync is already off (forced in requestBench before run()).
    cfg.vsync = false;
    cfg.pause_when_unfocused = false;
    cfg.auto_orbit = false;
    cfg.boolean_cut = true;
    quality.dynamic_render_scale = false;
    quality.render_scale = std::clamp(bench_render_scale_, 0.25f, 4.0f);
    quality.cap_fps = false;
    quality.pause_when_static = false;

    std::string temp_dir;
    std::error_code ec;
    const auto tmp = std::filesystem::temp_directory_path(ec);
    if (!ec) {
        temp_dir = tmp.string();
    }
    bench_ = std::make_unique<BenchRunner>(camera, cfg, quality, bench_json_path_,
                                           bench_scene_label_, temp_dir);
    std::println("viewer: benchmark mode -- sequence will run once the scene settles");
}

void App::Impl::benchFrame() {
    fb_width = static_cast<uint32_t>(sapp_width());
    fb_height = static_cast<uint32_t>(sapp_height());
    delta_seconds = stm_sec(stm_laptime(&last_time));
    frame_interval_ms = delta_seconds * 1000.0;

    // Empty ImGui frame so render()'s swapchain pass (which draws ImGui) still has
    // valid draw data — the bench shows no panels.
    ImGui_ImplSokol_NewFrame(static_cast<int>(fb_width), static_cast<int>(fb_height), delta_seconds,
                             sapp_dpi_scale());

    // The runner reads the *previous* frame's results (GPU timers + stats lag one
    // frame by construction — exactly what a measure window accumulates).
    BenchFrameInput in;
    in.settled = displayReady() && !jobsRunning();
    glm::vec3 bmin{0.f}, bmax{0.f};
    // Base-scene bounds: stable across the cut-on/cut-off laps, so the framed pose
    // is identical for the A/B.
    in.has_bounds = scene_renderer.worldBounds(bmin, bmax);
    if (content().eventOnly()) {
        in.has_bounds = true;
        bmin = events.current.min;
        bmax = events.current.max;
    }
    in.bounds_min = bmin;
    in.bounds_max = bmax;
    in.gpu = gpu_pass_timer_.results();
    const SceneRenderer::FrameStats fs =
        (active_renderer != nullptr ? active_renderer : &scene_renderer)->lastFrameStats();
    const auto overlay = event_renderer.lastFrameStats();
    in.stats = BenchSceneStats{fs.draw_calls + overlay.draw_calls, fs.instances + overlay.instances,
                               fs.triangles + overlay.triangles, fs.indirect_draw_calls};
    in.frame_ms = frame_interval_ms;
    in.cpu_submit_ms = encode_ms + present_ms;
    in.visibility_ms = fs.visibility_ms;
    in.capture_done = bench_capture_done_;
    bench_capture_done_ = false;

    if (!in.settled && (bench_wait_frames_++ % 120) == 0) {
        std::println(stderr,
                     "viewer: bench waiting to settle -- session_phase={} ibl={} build={} scene={} "
                     "uploaded={} pending_cut={} err='{}'",
                     static_cast<int>(build_controller_.session().phase()), ibl_baker_.installed(),
                     build_controller_.inProgress(), static_cast<bool>(scene), scene_uploaded,
                     build_controller_.pendingCutRebuild(), build_controller_.error());
    }

    const BenchFrameOutput out = bench_->update(in);
    if (out.request_capture && bench_capture_request_.empty()) {
        bench_capture_request_ = out.capture_path;
    }

    render();
    benchCaptureReadback();

    if (out.finished) {
        const char *backend = "?";
        switch (sg_query_backend()) {
        case SG_BACKEND_D3D11:
            backend = "D3D11";
            break;
        case SG_BACKEND_GLCORE:
            backend = "GL";
            break;
        case SG_BACKEND_GLES3:
            backend = "GLES3";
            break;
        case SG_BACKEND_METAL_MACOS:
        case SG_BACKEND_METAL_IOS:
        case SG_BACKEND_METAL_SIMULATOR:
            backend = "Metal";
            break;
        case SG_BACKEND_WGPU:
            backend = "WebGPU";
            break;
        default:
            break;
        }
        bench_->writeResults(backend, fb_width, fb_height);
        bench_.reset();
        sapp_quit();
    }
}

void App::Impl::benchFinishCapture() {
    // Release the in-flight capture and tell the runner to advance. Called on
    // success and on every hard failure so a readback hiccup can't wedge the
    // sequence.
    bench_readback_.reset();
    bench_capture_request_.clear();
    bench_capture_issued_ = false;
    bench_readback_started_ = false;
    bench_capture_phase_ = BenchCapturePhase::Idle;
    bench_capture_done_ = true;
}

void App::Impl::benchCaptureReadback() {
    if (!bench_capture_issued_) {
        return;
    }
    // render() composited the captured frame into bench_grab_rt_. Read it back as
    // a cross-frame state machine so async backends (WebGPU/Metal) get the frames
    // they need — begin+poll in a single frame only works on D3D11's blocking Map.
    switch (bench_capture_phase_) {
    case BenchCapturePhase::Idle:
        // Composite was issued this frame; let a few normal frames drain the GPU
        // so the capture pass has completed before we map it (mirrors PngExporter).
        bench_capture_phase_ = BenchCapturePhase::WaitGpu;
        bench_capture_wait_ = 3;
        return;
    case BenchCapturePhase::WaitGpu:
        if (--bench_capture_wait_ > 0) {
            return;
        }
        bench_capture_phase_ = BenchCapturePhase::Readback;
        bench_readback_started_ = false;
        return;
    case BenchCapturePhase::Readback:
        break;
    }

    if (bench_grab_rt_.color.id == SG_INVALID_ID) {
        benchFinishCapture();
        return;
    }
    if (!bench_readback_started_) {
        bench_readback_started_ = true;
        if (!bench_readback_.begin(bench_grab_rt_.color, bench_grab_rt_.width,
                                   bench_grab_rt_.height, bench_grab_rt_.color_format)) {
            std::println(stderr, "viewer: bench screenshot readback unsupported on this backend");
            benchFinishCapture();
            return;
        }
    }
    std::vector<std::uint8_t> pixels;
    const ReadbackStatus st = bench_readback_.poll(pixels);
    if (st == ReadbackStatus::Pending) {
        return; // async backend not done yet — try again next frame
    }
    const std::string path = bench_capture_request_;
    if (st != ReadbackStatus::Ready) {
        std::println(stderr, "viewer: bench screenshot GPU readback failed");
        benchFinishCapture();
        return;
    }
    const auto png = encodePngRgba8(pixels, bench_grab_rt_.width, bench_grab_rt_.height);
    if (!png.empty()) {
        std::ofstream out{path, std::ios::binary | std::ios::trunc};
        if (out) {
            out.write(reinterpret_cast<const char *>(png.data()),
                      static_cast<std::streamsize>(png.size()));
        }
    }
    benchFinishCapture();
}

void App::Impl::onEvent(const sapp_event *ev) {
    platform_->handleWindowEvent(ev);
#ifdef __EMSCRIPTEN__
    if (touch.handle(*ev, ui_state.compact)) {
        last_activity_time = stm_now();
        return;
    }
#endif
    const bool imgui_handled = ImGui_ImplSokol_HandleEvent(ev);
    if (ev->type == SAPP_EVENTTYPE_MOUSE_SCROLL) {
        handleScrollEvent(ev, imgui_handled);
    }
    if (ev->type == SAPP_EVENTTYPE_FOCUSED) {
        window_focused = true;
        last_time = stm_now();
        fps_window_start = last_time;
        frame_count = 0;
    } else if (ev->type == SAPP_EVENTTYPE_UNFOCUSED) {
        window_focused = false;
    } else if (ev->type == SAPP_EVENTTYPE_ICONIFIED || ev->type == SAPP_EVENTTYPE_SUSPENDED) {
        window_visible = false;
        event_session.animation.pauseCycle(true, stm_sec(stm_now()));
    } else if (ev->type == SAPP_EVENTTYPE_RESTORED || ev->type == SAPP_EVENTTYPE_RESUMED) {
        window_visible = true;
        last_time = stm_now();
        fps_window_start = last_time;
        frame_count = 0;
    } else if (ev->type == SAPP_EVENTTYPE_QUIT_REQUESTED) {
        if (cfg.presentation != PresentationMode::Surface &&
            (publication || pending_change_ ||
             projectSavePrompt(*project_, ProjectChange::Quit, platform::kIsWeb,
                               initial_generation_) != SavePrompt::None)) {
            sapp_cancel_quit();
            requestProjectChange(ProjectChange::Quit);
            return;
        }
        savePersistentState(true);
        quit = true;
    } else if (ev->type == SAPP_EVENTTYPE_FILES_DROPPED &&
               cfg.presentation != PresentationMode::Surface) {
        // Platform code pushes the dropped files into the App's existing
        // project (synchronously on native, via per-file fetch callbacks
        // on web). Lives in platform-specific code.
        platform_->dispatchDroppedFiles();
    }

    // Anything that looks like the user poking at the window bumps the
    // activity clock — the frame loop reads this to stay at full rate
    // while interactive, even when another window owns focus.
    switch (ev->type) {
    case SAPP_EVENTTYPE_MOUSE_MOVE:
    case SAPP_EVENTTYPE_MOUSE_DOWN:
    case SAPP_EVENTTYPE_MOUSE_UP:
    case SAPP_EVENTTYPE_MOUSE_SCROLL:
    case SAPP_EVENTTYPE_MOUSE_ENTER:
    case SAPP_EVENTTYPE_MOUSE_LEAVE:
    case SAPP_EVENTTYPE_KEY_DOWN:
    case SAPP_EVENTTYPE_KEY_UP:
    case SAPP_EVENTTYPE_CHAR:
    case SAPP_EVENTTYPE_TOUCHES_BEGAN:
    case SAPP_EVENTTYPE_TOUCHES_MOVED:
    case SAPP_EVENTTYPE_TOUCHES_ENDED:
    case SAPP_EVENTTYPE_TOUCHES_CANCELLED:
    case SAPP_EVENTTYPE_FILES_DROPPED:
    case SAPP_EVENTTYPE_FOCUSED:
    case SAPP_EVENTTYPE_RESTORED:
    case SAPP_EVENTTYPE_RESUMED:
    case SAPP_EVENTTYPE_RESIZED:
        last_activity_time = stm_now();
        break;
    default:
        break;
    }
}

void App::Impl::classifyScroll(float scroll_x, float scroll_y) {
    constexpr double kQuietSeconds = 0.25;
    constexpr float kScrollEpsilon = 0.001f;
    constexpr float kStepEpsilon = 0.025f;
    constexpr int kTrackpadScoreThreshold = 2;
    constexpr int kWheelScoreThreshold = 2;

    const uint64_t now = stm_now();
    if (last_scroll_time != 0 && stm_sec(stm_diff(now, last_scroll_time)) > kQuietSeconds) {
        smooth_scroll_score = 0;
        wheel_scroll_score = 0;
    }
    last_scroll_time = now;

    const float abs_x = std::abs(scroll_x);
    const float abs_y = std::abs(scroll_y);
    const bool has_horizontal = abs_x > kScrollEpsilon;
    const bool has_vertical = abs_y > kScrollEpsilon;
    if (!has_horizontal && !has_vertical) {
        return;
    }

    const float rounded_y = std::round(abs_y);
    const bool vertical_step =
        has_vertical && rounded_y >= 1.f && std::abs(abs_y - rounded_y) <= kStepEpsilon;
    const bool wheel_like = !has_horizontal && vertical_step;
    const bool strong_smooth_like = has_horizontal || (has_vertical && abs_y < 1.f - kStepEpsilon);
    const bool smooth_like = strong_smooth_like || !vertical_step;

    if (smooth_like) {
        ++smooth_scroll_score;
        wheel_scroll_score = std::max(0, wheel_scroll_score - 1);
    } else if (wheel_like) {
        ++wheel_scroll_score;
        smooth_scroll_score = std::max(0, smooth_scroll_score - 1);
    }

    if (strong_smooth_like || smooth_scroll_score >= kTrackpadScoreThreshold) {
        scroll_input_mode = ScrollInputMode::Trackpad;
    } else if (wheel_scroll_score >= kWheelScoreThreshold) {
        scroll_input_mode = ScrollInputMode::Wheel;
    }
}

void App::Impl::handleScrollEvent(const sapp_event *ev, bool imgui_handled) {
    // A scroll "sequence" is a run of events less than kScrollSequenceGap apart:
    // one continuous physical gesture plus the momentum (kinetic) tail macOS
    // keeps emitting after the fingers lift. Capture the gap before
    // classifyScroll() overwrites last_scroll_time.
    constexpr double kScrollSequenceGap = 0.1;
    const bool new_sequence = last_scroll_time == 0 ||
                              stm_sec(stm_diff(stm_now(), last_scroll_time)) > kScrollSequenceGap;

    classifyScroll(ev->scroll_x, ev->scroll_y);

    const ImGuiIO &io = ImGui::GetIO();
    if (imgui_handled || io.WantCaptureMouse) {
        return;
    }

    // A continuous scroll = one gesture = one mode. Lock the mode (pan / zoom /
    // orbit, set by the held modifiers) at the sequence start. macOS keeps
    // emitting decaying momentum events after the fingers lift, so if the
    // modifiers change during that tail the mode would flip mid-glide and lurch
    // the camera — e.g. ending a Shift pan drops into orbit, or pressing Shift
    // into an orbit's tail jumps into a pan. Once the modifiers diverge from the
    // sequence start, swallow the rest of the tail in either direction.
    const bool pan_now = isPanModifier(ev->modifiers);
    const bool zoom_now = isZoomModifier(ev->modifiers);
    if (new_sequence) {
        scroll_seq_pan = pan_now;
        scroll_seq_zoom = zoom_now;
        scroll_seq_canceled = false;
    }
    if (pan_now != scroll_seq_pan || zoom_now != scroll_seq_zoom) {
        scroll_seq_canceled = true;
    }
    if (scroll_seq_canceled) {
        return;
    }

    pending_scroll_x += ev->scroll_x;
    pending_scroll_y += ev->scroll_y;
    pending_scroll_modifiers = ev->modifiers;
}

bool App::Impl::shouldThrottleIdle() const {
    if (!cfg.pause_when_unfocused) {
        return false;
    }
    // Foreground stays at vsync. Throttling here would add a frame of
    // latency on first interaction for no real power saving — vsync
    // already idles the GPU when nothing is changing.
    if (window_focused && window_visible) {
        return false;
    }
    // Backgrounded but the user is still interacting. Scroll events,
    // mouse moves, and keyboard input fire even when another window
    // owns focus, and onEvent bumps last_activity_time for them — so
    // a recent bump means the user is driving the camera (or typing
    // into ImGui) and we should keep up at full rate.
    constexpr double kIdleAfterInputSeconds = 1.0;
    if (last_activity_time != 0 &&
        stm_sec(stm_diff(stm_now(), last_activity_time)) < kIdleAfterInputSeconds) {
        return false;
    }
    // OS-level drag hover. Set asynchronously by AppKit / browser DOM
    // callbacks (not gated on the frame loop running), so reading the
    // platform's internal state here picks up "files are dragging
    // over" before we'd otherwise tick a throttled frame to notice.
    if (platform_ && platform_->windowState().drag_hover.active) {
        return false;
    }
    if (camera_transition_.active() || event_session.animation.playing()) {
        return false;
    }

    // TODO: in-app animation hook. When something like cfg.auto_orbit
    // is producing motion of its own we want to keep the loop at full
    // rate even with no user input. Today auto_orbit only ticks
    // inside onFrame so a throttled frame would still advance the
    // camera at 2 Hz; once the animation system grows beyond a single
    // toggle, wire its "is running" signal in here.
    return true;
}

void App::Impl::resetGeometry() {
    geometry.reset();
    geometry_hash = 0;
    detector_picker.clear();
    geometry_outline.clear();
    geometry_dirty = false;
    geometry_failed = false;
    scene_click_armed = false;
    ui_state.geometry_search[0] = 0;
    pick_mode = PickMode::Auto;
}

void App::Impl::replaceGeometry(std::shared_ptr<const ir::render::Scene> next) {
    const auto hash = build_controller_.geometryHash();
    scene = std::move(next);
    if (!geometry || !geometry->source() || !hash || hash != geometry_hash) {
        const auto mode = pick_mode;
        resetGeometry();
        pick_mode = mode;
        return;
    }
    scene_click_armed = false;
    detector_picker.clear();
    geometry_outline.clear();
    try {
        DetectorTree rebuilt(scene, build_controller_.sourceScene());
        rebuilt.restore(*geometry);
        geometry.emplace(std::move(rebuilt));
        if (pick_mode == PickMode::Sensitive && !geometry->hasSensitive()) {
            pick_mode = PickMode::Detector;
        }
        uploadGeometryOutline();
    } catch (const std::exception &error) {
        resetGeometry();
        notifications.error(std::format("Could not restore geometry selection: {}", error.what()));
    }
}

void App::Impl::uploadGeometryOutline() {
    if (geometry->hasOutline()) {
        geometry_outline.upload({&geometry->outline, 1});
        geometry_outline.setInstances({&geometry->instance, 1});
    }
}

DetectorTree *App::Impl::geometryTree() {
    if (!scene_uploaded || !scene || geometry_failed) {
        return nullptr;
    }
    if (!geometry) {
        try {
            geometry.emplace(scene, build_controller_.sourceScene());
            geometry_hash = build_controller_.geometryHash();
            if (pick_mode == PickMode::Sensitive && !geometry->hasSensitive()) {
                pick_mode = PickMode::Detector;
            }
        } catch (const std::exception &error) {
            geometry_failed = true;
            notifications.error(std::format("Geometry unavailable: {}", error.what()));
            return nullptr;
        }
    }
    return &*geometry;
}

void App::Impl::changeGeometry(GeometryAction action, std::size_t index) {
    if (!geometry ||
        (action == GeometryAction::Clear && geometry->selection() == DetectorTree::none)) {
        return;
    }
    try {
        switch (action) {
        case GeometryAction::Clear:
        case GeometryAction::Select:
        case GeometryAction::Reveal:
            geometry_outline.clear();
            geometry->select(action == GeometryAction::Clear ? DetectorTree::none : index,
                             action == GeometryAction::Reveal);
            uploadGeometryOutline();
            break;
        case GeometryAction::Frame:
            if (const auto box = geometry->bounds()) {
                camera.frameBounds(box->min, box->max, frameMargin(1.65f));
                camera_framed = true;
                events.show_detector = true;
            }
            break;
        case GeometryAction::Toggle:
            geometry->toggle(index);
            break;
        case GeometryAction::Isolate:
            geometry->isolate(index);
            events.show_detector = true;
            break;
        case GeometryAction::ShowAll:
            geometry->showAll();
            events.show_detector = true;
            break;
        }
    } catch (const std::exception &e) {
        geometry_outline.clear();
        notifications.error(std::format("Geometry selection: {}", e.what()));
    }
    geometry_dirty = true;
    ++scene_revision_;
}

bool App::Impl::cutReady() const {
    return cfg.boolean_cut && cut_uploaded &&
           build_controller_.cutBuiltStartDeg() == cfg.angle_cut_start_deg &&
           build_controller_.cutBuiltEndDeg() == cfg.angle_cut_end_deg;
}

void App::Impl::pickScene(glm::vec2 pixel, glm::vec2 viewport, bool focus) {
    const bool detector = scene_uploaded && scene && events.show_detector;
    const auto &animation = event_session.animation;
    if ((pick_mode == PickMode::Auto || !detector) &&
        !(animation.playing() && animation.hide_unlit)) {
        const auto row = pickEvent(events.current, camera, cfg, pixel, viewport);
        events.select(row);
        outlines_dirty = true;
        ++scene_revision_;
        if (row) {
            stopCycling();
            changeGeometry(GeometryAction::Clear, 0);
            if (focus) {
                if (const auto box = eventSelectionBounds(events.current)) {
                    camera.frameBounds(box->min, box->max, frameMargin(1.65f));
                }
            }
            return;
        }
    }
    if (!detector) {
        changeGeometry(GeometryAction::Clear, 0);
        return;
    }
    auto *tree = geometryTree();
    if (!tree) {
        return;
    }
    const bool baked = cutReady();
    const auto &active = baked ? *cut_scene : *scene;
    const auto visible = [&](const ir::render::Node &n) { return !tree->hidden(n); };
    const glm::vec2 size{scene_rt.width, scene_rt.height};
    const bool top = sg_query_features().origin_top_left;
    auto index = DetectorTree::none;
    try {
        if (pick_mode == PickMode::Sensitive) {
            if (const auto hit = detector_picker.pickSensitive(active, camera, cfg, pixel, viewport,
                                                               baked, *tree, quality, size, top)) {
                index = tree->find(*hit);
            }
        } else if (const auto hit = detector_picker.pick(active, camera, cfg, pixel, viewport,
                                                         baked, visible, quality, size, top)) {
            index = tree->find(active.nodes.at(*hit));
        }
    } catch (const std::exception &error) {
        notifications.error(std::format("Geometry pick: {}", error.what()));
        return;
    }
    if (index != DetectorTree::none) {
        changeGeometry(GeometryAction::Reveal, index);
        if (focus) {
            changeGeometry(GeometryAction::Frame, index);
        }
    } else {
        changeGeometry(GeometryAction::Clear, 0);
    }
}

void App::Impl::tapScene(glm::vec2 pixel, bool focus) {
    if (ui_state.controls_hidden || ui_state.sheet_open) {
        ui_state.controls_hidden = ui_state.sheet_open = false;
#ifdef __EMSCRIPTEN__
        touch.cancel();
#endif
        return;
    }
    if (quality.debug_view != DebugView::Overdraw) {
        const auto size = ImGui::GetIO().DisplaySize;
        pickScene(pixel, {size.x, size.y}, focus);
    }
}

void App::Impl::updateCameraInput() {
    ImGuiIO &io = ImGui::GetIO();
    // A published event can already be pickable while the detector builds.
    // Keep clicks on the loading screen out of the scene, including releases
    // that arrive after the first detector frame.
    const bool covered = ui_state.chamber.has_value() || web_starting;
#ifdef __EMSCRIPTEN__
    const auto motion = touch.takeMotion();
    const auto tap = touch.takeTap();
    if (!covered && content().interactive()) {
        if (motion.orbit != glm::vec2{}) {
            camera.orbit(motion.orbit.x * 0.005f, motion.orbit.y * 0.005f);
        }
        if (motion.zoom != 1.f) {
            camera.dolly(motion.zoom, scene_radius);
        }
        if (motion.pan != glm::vec2{} && io.DisplaySize.y > 0.f) {
            const float scale = 2.f * camera.distance *
                                std::tan(glm::radians(camera.fov_deg) * 0.5f) / io.DisplaySize.y;
            camera.pan(-motion.pan.x * scale, motion.pan.y * scale);
        }
    }
    if (!covered && tap &&
        (content().interactive() || ui_state.sheet_open || ui_state.controls_hidden)) {
        tapScene(tap->position, tap->double_tap);
    }
#endif
    if (covered || !content().interactive()) {
        scene_click_armed = false;
        pending_scroll_x = 0.f;
        pending_scroll_y = 0.f;
        platform_gesture_events.clear();
        return;
    }
    const bool mouse = !platform::kIsWeb || io.MouseSource != ImGuiMouseSource_TouchScreen;
    // Both ends of the click must belong to the scene. Do not pick on
    // release after an orbit, even if the mouse returned to the press point.
    if (mouse && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        scene_click_armed = !io.WantCaptureMouse &&
                            (content().has_event || (scene_uploaded && events.show_detector));
    }
    if (mouse && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
        if (scene_click_armed && !io.WantCaptureMouse &&
            io.MouseDragMaxDistanceSqr[0] < io.MouseDragThreshold * io.MouseDragThreshold) {
            tapScene({io.MousePos.x, io.MousePos.y}, false);
        }
        scene_click_armed = false;
    }
    if (!io.WantCaptureMouse) {
        const ImVec2 d = io.MouseDelta;
        // While a click can still select an object, keep the camera
        // stationary. The press frame's delta can include pre-click motion.
        if (mouse && io.MouseDown[0] &&
            (!scene_click_armed || ImGui::IsMouseDragging(ImGuiMouseButton_Left))) {
            camera.orbit(d.x * 0.005f, d.y * 0.005f);
        }
        // Middle-drag: pan. Pixel→world scale tracks zoom distance so motion
        // feels constant at any range.
        if (io.MouseDown[2]) {
            const float scale = camera.distance * 0.001f;
            camera.pan(-d.x * scale, d.y * scale);
        }
        if (pending_scroll_y != 0.f || pending_scroll_x != 0.f) {
            // 1.1^wheel: each notch = 10% closer/further. Matches Blender feel.
            const bool zoom_scroll = scroll_input_mode == ScrollInputMode::Wheel ||
                                     isZoomModifier(pending_scroll_modifiers);
            if (zoom_scroll) {
                const float wheel = pending_scroll_y != 0.f ? pending_scroll_y : pending_scroll_x;
                camera.dolly(std::pow(1.1f, -wheel), scene_radius);
            } else if (isPanModifier(pending_scroll_modifiers)) {
                // Shift + trackpad scroll: pan, mirroring Blender. World-space
                // scale tracks zoom distance so motion feels constant at any
                // range, matching the middle-drag pan above. Signs mirror that
                // path too (negate x so the scene tracks the gesture).
                const float scale = camera.distance * (platform::kIsWeb ? 0.1f : 0.02f);
                camera.pan(-pending_scroll_x * scale, pending_scroll_y * scale);
            } else {
                constexpr float kTrackpadOrbitSensitivity = platform::kIsWeb ? 0.2f : 0.03f;
                camera.orbit(pending_scroll_x * kTrackpadOrbitSensitivity,
                             pending_scroll_y * kTrackpadOrbitSensitivity);
            }
        }
        for (const auto &event : platform_gesture_events) {
            if (event.type == platform::GestureType::PinchUpdate && event.scale_delta > 0.f) {
                camera.dolly(1.f / std::clamp(event.scale_delta, 0.05f, 20.f), scene_radius);
            }
        }
    }
    pending_scroll_x = 0.f;
    pending_scroll_y = 0.f;
    platform_gesture_events.clear();
}

void App::Impl::applyInitialCamera() {
    if (!cfg.initial_camera.has_value()) {
        return;
    }
    camera = *cfg.initial_camera;
    camera.sanitize();
    // Re-derive near/far/distance clamps against the *current* scene radius,
    // not whatever was true when the camera state was saved.
    camera.dolly(1.f, scene_radius);
}

void App::Impl::ensureSceneTarget(uint32_t width, uint32_t height) {
    if (width == 0 || height == 0) {
        return;
    }
    // Pick the offscreen color format. LDR mode matches the swapchain's
    // format; HDR mode promotes to RGBA16F when the backend can render+blend
    // it. WebGPU is strict about pipeline-vs-attachment format match, so
    // `setTargetColorFormat` rebuilds the scene pipelines on every change.
    sg_environment env = sglue_environment();
    sg_pixel_format swap_fmt = env.defaults.color_format;
    if (swap_fmt == SG_PIXELFORMAT_NONE) {
        swap_fmt = SG_PIXELFORMAT_RGBA8;
    }
    sg_pixel_format depth_fmt = env.defaults.depth_format;
    if (depth_fmt == SG_PIXELFORMAT_NONE) {
        depth_fmt = SG_PIXELFORMAT_DEPTH;
    }
    const sg_pixel_format hdr_fmt = pickHdrColorFormat();
    const sg_pixel_format color_fmt =
        (quality.enable_hdr && hdr_fmt != SG_PIXELFORMAT_NONE) ? hdr_fmt : swap_fmt;
    if (!scene_rt.matches(width, height, color_fmt, depth_fmt)) {
        scene_rt.create(width, height, color_fmt, depth_fmt);
    }
    scene_renderer.setTargetColorFormat(color_fmt);
    cut_renderer.setTargetColorFormat(color_fmt);

    // AO targets, allocated only when AO is enabled. Sized to ao_resolution_scale
    // of the *scaled* scene resolution (the width/height passed in) — coupled to
    // the depth buffer the GTAO pass reads. Computing AO at a different
    // resolution than its source depth quantizes the normal reconstruction +
    // horizon march to the depth-texel grid and looks blocky, so the AO must
    // track the scene resolution, not the window.
    //
    // A resize just reallocates `ao_rt`; since it's written and consumed within
    // the same frame (AO pass then composite), there's no frame-late read to
    // protect, so a scale step never drops AO — it simply produces this frame's
    // AO at the new size.
    float ao_scale = quality.ao_resolution_scale;
    ao_scale = ao_scale < 0.25f ? 0.25f : (ao_scale > 1.0f ? 1.0f : ao_scale);
    const auto ao_dim = [ao_scale](uint32_t d) -> uint32_t {
        const auto s = static_cast<uint32_t>(static_cast<float>(d) * ao_scale + 0.5f);
        return s < 1u ? 1u : s;
    };
    const uint32_t ao_w = ao_dim(width);
    const uint32_t ao_h = ao_dim(height);

    const sg_pixel_format ao_fmt = pickAoColorFormat();
    // AO is dropped entirely on GLES3/WebGL2 (see aoSupported) — allocate no AO
    // targets there, so the AO pass and composite multiply both no-op.
    if (quality.enable_ao && aoSupported()) {
        // raw is only needed when denoise is on (GTAO → raw → denoise → ao_rt).
        if (quality.enable_ao_denoise) {
            if (!ao_rt_raw.matches(ao_w, ao_h, ao_fmt)) {
                ao_rt_raw.create(ao_w, ao_h, ao_fmt);
            }
        } else if (ao_rt_raw.color.id != SG_INVALID_ID) {
            ao_rt_raw.destroy();
        }
        if (!ao_rt.matches(ao_w, ao_h, ao_fmt)) {
            ao_rt.create(ao_w, ao_h, ao_fmt);
            ao_valid = false; // reallocated buffer holds no AO until next write
        }
        ao_pass.setTargetColorFormat(ao_fmt);
        ao_denoise_pass.setTargetColorFormat(ao_fmt);
    } else {
        // AO off — free the AO targets (destroy() is a no-op once freed) and
        // invalidate. Re-enabling reallocates on the next frame.
        ao_rt_raw.destroy();
        ao_rt.destroy();
        ao_valid = false;
    }
}

float App::Impl::sceneTargetBytesPerScenePx(bool xray, bool display) const {
    // Per-pixel byte cost of the resolution-scaling offscreen targets — the
    // GPU-format-dependent input to DynamicRenderScale's memory-budget clamp.
    // The targets that grow with resolution are scene color + scene depth (full
    // res) and, when AO is on, the two/three AO targets at ao_resolution_scale²
    // of the scene area. Everything else (IBL cubemaps, the 1x1 AO dummy, the
    // swapchain) is fixed-size and excluded. The per-pixel cost mirrors the
    // format choices ensureSceneTarget makes below, so the estimate tracks
    // HDR / AO toggles automatically.
    const auto bytes_per_pixel = [](sg_pixel_format f) -> float {
        switch (f) {
        case SG_PIXELFORMAT_R16F:
            return 2.f;
        case SG_PIXELFORMAT_RGBA16F:
            return 8.f;
        case SG_PIXELFORMAT_RGBA8:
            return 4.f;
        default:
            return 4.f; // depth32f / depth-stencil
        }
    };
    const sg_environment env = sglue_environment();
    const sg_pixel_format swap_fmt = env.defaults.color_format == SG_PIXELFORMAT_NONE
                                         ? SG_PIXELFORMAT_RGBA8
                                         : env.defaults.color_format;
    const sg_pixel_format depth_fmt = env.defaults.depth_format == SG_PIXELFORMAT_NONE
                                          ? SG_PIXELFORMAT_DEPTH
                                          : env.defaults.depth_format;
    const sg_pixel_format hdr_fmt = pickHdrColorFormat();
    const sg_pixel_format color_fmt =
        (quality.enable_hdr && hdr_fmt != SG_PIXELFORMAT_NONE) ? hdr_fmt : swap_fmt;
    float bytes_per_scene_px = bytes_per_pixel(color_fmt) + bytes_per_pixel(depth_fmt);
    if (xray) {
        // The nearest event surface uses a second color/depth pair at scene resolution.
        bytes_per_scene_px *= 2.f;
    }
    if (display) {
        bytes_per_scene_px += bytes_per_pixel(color_fmt);
    }
    if (quality.enable_ao && aoSupported()) {
        const float ao_scale = std::clamp(quality.ao_resolution_scale, 0.25f, 1.0f);
        // AO is coupled to the scaled scene resolution: the final AO target,
        // plus the raw target when denoise is on (two total), each at ao_scale²
        // of the scene area.
        const float ao_buffers = quality.enable_ao_denoise ? 2.f : 1.f;
        bytes_per_scene_px +=
            ao_buffers * bytes_per_pixel(pickAoColorFormat()) * ao_scale * ao_scale;
    }
    return bytes_per_scene_px;
}

void App::Impl::render(bool loading_screen) {
    const uint64_t render_submit_start = stm_now();
    scene_submit_ms = 0.0;

    // While a screenshot export is rendering, run the whole pipeline at the
    // export resolution with the maxed quality snapshot. We temporarily swap the
    // live `quality` for the duration of render() (the UI was already built this
    // frame, so it still shows the user's live settings) and restore it before
    // returning. The dims override happens below, and the captured frame gets an
    // extra composite into `export_out_rt` after the swapchain pass.
    const bool exporting_frame = exporter_.renderActive();
    const auto saved_quality = quality;
    if (exporting_frame) {
        quality = exporter_.quality();
    }
    // Keep shading, AO and the backdrop in sync with the installed cubemaps
    // while the baker waits for a new sky selection to settle.
    quality.sky_model = installed_sky_model;
    if (events.current.source.valid() && events.dark_background) {
        // Match the old event clear after tonemapping. Restore saved_quality after drawing.
        quality.background_override =
            BackgroundSpec{BackgroundMode::Solid, {1.f / 255, 2.f / 255, 8.f / 255}};
    }

    // Drive the chunked GPU uploads BEFORE sg_begin_pass so any new sokol
    // buffer creation isn't tangled up with the active scene pass. The base and
    // cut scenes live in separate renderers, so their uploads run independently.
    if (scene && !scene_uploaded && scene_renderer.uploadError().empty()) {
        if (!scene_renderer.uploadInProgress()) {
            scene_renderer.beginUpload(scene, cfg);
        }
        if (scene_renderer.advanceUpload()) {
            scene_uploaded = scene_renderer.uploadError().empty();
            // Upload finalization may outlast the static-frame settle window.
            // Its completion must invalidate the cached background/old scene.
            ++scene_revision_;
            // A failed replacement removed the old detector too. Revert
            // both the displayed event and the live producer to fallback.
            prepareEventGeometry();
            if (scene_uploaded) {
                platform::webStartupStatus("Scene uploaded");
                geometry_dirty = geometry.has_value();
                // A temporary event framing must not suppress detector framing.
                camera_framed = false;
                detector_view_before_events.reset();
            } else {
                notifications.error(std::string{scene_renderer.uploadError()});
                std::println(stderr, "viewer: {}", scene_renderer.uploadError());
            }
        }
    }
    if (cut_scene && !cut_uploaded && cut_renderer.uploadError().empty()) {
        if (!cut_renderer.uploadInProgress()) {
            cut_renderer.beginUpload(cut_scene, cfg);
        }
        if (cut_renderer.advanceUpload()) {
            cut_uploaded = cut_renderer.uploadError().empty();
            geometry_dirty = geometry.has_value();
            ++scene_revision_;
            if (!cut_uploaded) {
                notifications.error(std::string{cut_renderer.uploadError()});
                std::println(stderr, "viewer: {}", cut_renderer.uploadError());
            }
        }
    }

    // Keep advancing uploads above, but skip the scene, AO and post-processing
    // passes while the opaque HTML or ImGui loader covers the viewport.
    if (loading_screen && !exporting_frame) {
        beginPresentPass(true);
        ImGui_ImplSokol_Draw();
        sg_end_pass();
        blitPresentCacheToSwapchain();
        sg_commit();
        quality = saved_quality;
        return;
    }

    if (geometry_dirty && geometry) {
        const auto selected = geometry->selection();
        const bool branch =
            selected != DetectorTree::none && geometry->rows().at(selected).total > 1;
        const auto apply = [&](SceneRenderer &renderer, const ir::render::Scene &active) {
            renderer.setNodeDisplay(
                [&](auto id) { return geometry->hidden(active.nodes.at(id)); },
                [&](auto id) { return geometry->highlighted(active.nodes.at(id)); }, branch);
        };
        if (scene_uploaded) {
            apply(scene_renderer, *scene);
        }
        if (cut_uploaded) {
            apply(cut_renderer, *cut_scene);
        }
        geometry_dirty = false;
    }
    if (outlines_dirty && outlines) {
        try {
            const auto instances = events.show_outlines ? outlines->visible(events.current)
                                                        : std::vector<OutlineInstance>{};
            outline_renderer.setInstances(instances);
            events.visible_outlines = instances.size();
            outlines_dirty = false;
        } catch (const std::exception &error) {
            outlineError(error.what());
        }
    }

    // Finish framing before detecting motion. This also keeps event-only
    // cameras and their expanded depth range in the same sample sequence.
    if (!camera_framed && !scene_uploaded && content().has_event) {
        frameEvent();
        if (content().eventOnly()) {
            applyInitialCamera();
        }
    }
    if (scene_uploaded && !camera_framed) {
        glm::vec3 bmin{}, bmax{};
        if (scene_renderer.worldBounds(bmin, bmax)) {
            scene_radius = camera.frameBounds(bmin, bmax, frameMargin(1.2f));
            applyInitialCamera();
            camera_framed = true;
        }
    }
    if (events.visible_outlines) {
        camera.includeBounds(outlines->min(), outlines->max());
    }
    if (events.current.instance_count) {
        camera.includeBounds(events.current.min, events.current.max);
    }
    // Framing a small sensor or an ID-only event must leave the detector in range.
    if (scene_uploaded && events.show_detector) {
        glm::vec3 bmin{}, bmax{};
        if (scene_renderer.worldBounds(bmin, bmax)) {
            camera.includeBounds(bmin, bmax);
        }
    }

    // Lazily allocate (or reallocate on resize / DPI change) the offscreen
    // scene target. Doing this here, just before the pass begins, avoids
    // reallocating from inside an event callback while a frame may still be
    // in flight.
    // Render the offscreen scene/AO/denoise passes at quality.render_scale of the
    // window resolution; the composite pass upsamples to the swapchain. This is a
    // fragment-count lever across every offscreen pass — the dominant GPU cost.
    // All passes already size off scene_rt's dimensions, so scaling here is
    // self-consistent (incl. the scene shader's gl_FragCoord-based AO sampling,
    // which uses scene_rt.width/height). Clamp to a sane range.
    // Adaptive render scale + all its caps (max texture size, memory budget) are
    // owned by DynamicRenderScale now. Feed it a camera snapshot (a held slider
    // counts as interaction just like a camera move — ImGui::IsAnyItemActive()),
    // per-frame timing, and the GPU-format-derived per-pixel byte cost.
    const CameraSnapshot cam_snapshot{
        .target = camera.target,
        .yaw = camera.yaw,
        .pitch = camera.pitch,
        .distance = camera.distance,
        .fov = camera.fov_deg,
        .proj = camera.projection,
        .near_plane = camera.near_plane,
        .far_plane = camera.far_plane,
    };
    // Benchmarks measure full redraws. Exports do their own supersampling.
    const auto format = composite.accumulationFormat();
    const glm::uvec2 output_size{fb_width, fb_height};
    const bool request_aa = !bench_ && !exporting_frame && displayReady() && camera_framed &&
                            quality.progressive_aa_samples > 1 &&
                            quality.debug_view == DebugView::Off && format != SG_PIXELFORMAT_NONE &&
                            output_size != failed_aa_size_;
    const bool draw_detector = scene && scene_uploaded && events.show_detector;
    const bool draw_events =
        events.current.instance_count && quality.debug_view != DebugView::Overdraw;
    // Keep the last frame busy too, so the static cache always ends on the
    // unmodified event even after a long gap between animation frames.
    const bool animating = event_session.animation.playing();
    const double now = stm_sec(stm_now());
    CollisionFrame collision;
    if (exporting_frame || bench_ || quality.debug_view != DebugView::Off) {
        stopCycling();
        event_session.animation.play(false);
    } else if (animating) {
        // Keep an unfocused live viewer awake long enough to restore the
        // settled render scale and accumulate AA after the pulse ends.
        last_activity_time = stm_now();
        collision = event_session.animation.frame(now, events.current.min, events.current.max);
    }
    const bool draw_outlines = events.visible_outlines && !collision.hide_unlit &&
                               quality.debug_view != DebugView::Overdraw;
    const bool draw_xray = draw_detector && (draw_events || draw_outlines) &&
                           (cfg.event_xray == EventXray::All ||
                            (cfg.event_xray == EventXray::Selected && events.current.selection));
    const bool draw_geometry_outline = draw_detector && geometry && geometry->hasOutline() &&
                                       !geometry->rows().at(geometry->selection()).hidden &&
                                       quality.debug_view != DebugView::Overdraw;
    const bool overlays = draw_events || draw_outlines || draw_geometry_outline;
    const bool resolve_display = overlays && quality.debug_view == DebugView::Off;
    const DynamicRenderScale::Inputs dyn_inputs{
        .frame_ms = frame_interval_ms,
        .now_seconds = now,
        // At a fixed scale the view comparison detects actual setting edits.
        // Dragging an unrelated panel needn't discard a finished still.
        .ui_active = quality.dynamic_render_scale && (animating || ImGui::IsAnyItemActive()),
        .fb_w = fb_width,
        .fb_h = fb_height,
        .limits = {static_cast<std::uint32_t>(sg_query_limits().max_image_size_2d)},
        .bytes_per_scene_px = sceneTargetBytesPerScenePx(draw_xray, resolve_display),
        .bytes_per_history_px = request_aa ? (format == SG_PIXELFORMAT_RGBA16F ? 8.f : 4.f) : 0.f,
    };
    const float render_scale = dyn_scale_.update(quality, cam_snapshot, dyn_inputs);
    if (aa_history_.color.id != SG_INVALID_ID &&
        (!dyn_scale_.historyFits() || !aa_history_.matches(fb_width, fb_height, format))) {
        aa_history_.destroy();
    }
    if (quality.progressive_aa_samples <= 1 || failed_aa_size_ != output_size) {
        failed_aa_size_ = {};
    }
    const auto scale_dim = [render_scale](uint32_t d) -> uint32_t {
        const auto s = static_cast<uint32_t>(static_cast<float>(d) * render_scale + 0.5f);
        return s < 1u ? 1u : s;
    };
    // During an export the offscreen targets are driven straight from the export
    // resolution (the dynamic-scale math above is moot — export_quality disables
    // it — and its result is overridden here). The scene/composite aspect ratio
    // follows scene_rt's dimensions, so this also gives the exported frame the
    // requested output aspect, independent of the window.
    const uint32_t want_w = exporting_frame ? exporter_.internalWidth() : scale_dim(fb_width);
    const uint32_t want_h = exporting_frame ? exporter_.internalHeight() : scale_dim(fb_height);
    // A resize / scale change reallocates scene_rt; if it does we MUST render
    // into it this frame (an empty target can't be composited).
    const bool scene_target_resized = scene_rt.width != want_w || scene_rt.height != want_h;
    if (!draw_xray || scene_target_resized) {
        xray_rt.destroy();
    }
    const bool cut_ready = cutReady();
    SceneRenderer &renderer = cut_ready ? cut_renderer : scene_renderer;
    // A benchmark camera jump before a static hold is not an orbit. Fast
    // devices can finish the frame-count warmup before the motion timer ends.
    const bool moving = !exporting_frame && quality.debug_view == DebugView::Off &&
                        (bench_ ? bench_->orbiting() : dyn_scale_.cameraMoving(now));
    const ProgressiveAa::View view{
        .quality = quality,
        .output_size = output_size,
        .revision = scene_revision_,
        .cull = cfg.cull,
        .enable_pbr = cfg.enable_pbr,
        .angle_cut = cfg.angle_cut,
        .shader_angle_cut = cfg.shader_angle_cut,
        .boolean_cut = cfg.boolean_cut,
        .cut_start = cfg.angle_cut_start_deg,
        .cut_end = cfg.angle_cut_end_deg,
        .cut_ready = cut_ready,
        .detector_ready = scene_uploaded,
        .allow_aa = dyn_scale_.historyFits(),
        .cut_preview = build_controller_.buildingCut() && scene_uploaded,
    };
    // Keep transient motion settings out of the comparison of user edits.
    const bool moving_tubes =
        moving && draw_detector && (cut_ready || (!cfg.boolean_cut && !cfg.angle_cut));
    const bool motion_tube_lod = moving_tubes && cfg.motion_tube_lod;
    const bool tube_occlusion = moving_tubes && renderer.hasTubeOcclusion();
    if (cfg.motion_ao_scale && moving && !bench_ && quality.enable_ao && aoSupported()) {
        quality.ao_resolution_scale =
            dyn_scale_.aoScale(quality.ao_resolution_scale, *cfg.motion_ao_scale, now);
    }
    const bool motion_preview = motion_tube_lod || tube_occlusion ||
                                quality.ao_resolution_scale != view.quality.ao_resolution_scale;
    ensureSceneTarget(want_w, want_h);
    // The build still needs every frame to advance and draw progress. The
    // temporary shader cut only needs another scene pass if the view changes.
    const bool busy = dyn_scale_.interacting() || jobsRunning(!view.cut_preview) ||
                      ibl_baker_.dirty(ibl_settings) || animating;
    auto frame = progressive_aa_.update(view, dyn_inputs.now_seconds, busy, scene_target_resized,
                                        motion_preview);
    // Keep one window-sized running mean, regardless of the sample count.
    // Allocate it on the first still sample, never on the navigation path.
    if (frame.sample == 1 && aa_history_.color.id == SG_INVALID_ID &&
        !aa_history_.create(fb_width, fb_height, format, "progressive_aa")) {
        failed_aa_size_ = output_size;
        frame = {.render_scene = true};
        std::println(stderr, "viewer: progressive AA target unavailable at {}x{}", fb_width,
                     fb_height);
    }

    // Keep the detector, events, outlines, AO reconstruction and sky on one projection.
    const auto offset_ndc =
        ProgressiveAa::offsetNdc(frame.sample, quality.progressive_aa_samples,
                                 {scene_rt.width, scene_rt.height}, output_size);
    const auto backend = sg_query_backend();
    const bool gl = backend == SG_BACKEND_GLCORE || backend == SG_BACKEND_GLES3;
    const float aspect = static_cast<float>(scene_rt.width) / static_cast<float>(scene_rt.height);
    const auto proj = camera.proj(aspect, gl, useReversedZ(), offset_ndc);
    const auto view_proj = proj * camera.view();

    // Open the GPU-timeline frame. stamp() after each sg_end_pass() below records
    // that pass's GPU cost; endFrame() closes it before sg_commit(). On D3D11 this
    // is the only timing that sees past sokol_app's uninstrumented Present().
    gpu_pass_timer_.beginFrame();

    const AoRenderTarget empty_ao{};
    const auto draw_composite = [&](CompositePass::Stage stage, int sample = 0) {
        const bool resolve = stage == CompositePass::Stage::BeforeOverlays;
        composite.draw(scene_rt, ao_valid ? ao_rt : empty_ao, ao_pass, quality, camera.near_plane,
                       camera.far_plane, scene_renderer.iblPrefilterView(),
                       scene_renderer.iblCubeSampler(), glm::inverse(view_proj), camera.eye(),
                       sample, resolve ? CollisionLight{} : collision.project(view_proj, aspect),
                       stage, display_rt.color_texture_view);
    };

    if (frame.render_scene) {
        display_ready = false;
        if (!resolve_display) {
            display_rt.destroy();
        }
        // Only the visible renderer needs shadow maps as we switch between
        // the live cut preview and the baked geometry.
        if (active_renderer && (active_renderer != &renderer || !draw_detector)) {
            active_renderer->clearShadows();
        }
        if (draw_detector) {
            renderer.prepareLighting(cfg, quality, cut_ready);
        }

        // Pass 1 — scene into offscreen color + depth. Depth-clear convention
        // is backend-conditional (see useReversedZ): 0.0 paired with
        // GREATER_EQUAL on `[0,1]` clip-depth backends, 1.0 paired with
        // LESS_EQUAL on GLES3.
        sg_pass scene_pass{};
        scene_pass.action.colors[0].load_action = SG_LOADACTION_CLEAR;
        // The overdraw debug view accumulates a fragment count additively, so
        // it needs a zero clear. Solid-background mode clears to the solid
        // color (in linear space for HDR blending under translucent surfaces);
        // sky mode clears to neutral gray (0x202830).
        const auto background = quality.visibleBackground();
        if (quality.debug_view == DebugView::Overdraw) {
            scene_pass.action.colors[0].clear_value = sg_color{0.0f, 0.0f, 0.0f, 0.0f};
        } else if (background.mode == BackgroundMode::Solid) {
            auto toLinear = [](float s) {
                return (s <= 0.04045f) ? (s / 12.92f) : std::pow((s + 0.055f) / 1.055f, 2.4f);
            };
            scene_pass.action.colors[0].clear_value =
                sg_color{toLinear(background.color.at(0)), toLinear(background.color.at(1)),
                         toLinear(background.color.at(2)), 1.0f};
        } else {
            scene_pass.action.colors[0].clear_value = sg_color{0.125f, 0.157f, 0.188f, 1.0f};
        }
        scene_pass.action.depth.load_action = SG_LOADACTION_CLEAR;
        scene_pass.action.depth.clear_value = useReversedZ() ? 0.0f : 1.0f;
        // STORE so the composite pass's depth-debug view can sample the
        // depth attachment after the scene pass ends.
        scene_pass.action.depth.store_action = SG_STOREACTION_STORE;
        scene_pass.attachments = scene_rt.passAttachments();
        scene_pass.label = "scene_pass";
        const float outline_scale =
            exporting_frame ? static_cast<float>(exporter_.supersample()) : render_scale;
        const float event_height =
            exporting_frame
                ? static_cast<float>(exporter_.internalHeight() / exporter_.supersample())
                : ImGui::GetIO().DisplaySize.y;
        std::string xray_error;
        if (draw_xray &&
            !xray_rt.matches(want_w, want_h, scene_rt.color_format, scene_rt.depth_format) &&
            !xray_rt.create(want_w, want_h, scene_rt.color_format, scene_rt.depth_format)) {
            xray_error = std::format("Could not allocate a {}x{} render target", want_w, want_h);
        }
        const bool xray_ready = draw_xray && xray_error.empty();
        event_renderer.beginFrame();
        // Metal can block at the first pass waiting for an in-flight frame.
        const uint64_t gpu_wait_start = stm_now();
        if (xray_ready) {
            // Resolve the closest eligible event surface independently of the
            // detector. Overlapping segments, deposits and outlines blend only once.
            auto pass = scene_pass;
            pass.action.colors[0].clear_value = {0.f, 0.f, 0.f, 0.f};
            pass.attachments = xray_rt.passAttachments();
            pass.label = "event_xray";
            sg_begin_pass(&pass);
            gpu_wait_ms = stm_sec(stm_diff(stm_now(), gpu_wait_start)) * 1000.0;
            try {
                if (draw_events) {
                    event_renderer.render(events.current, camera, view_proj, xray_rt.color_format,
                                          cfg, event_height, EventRenderer::Target::Xray,
                                          collision);
                }
                if (draw_outlines) {
                    outline_renderer.renderOccluded(camera, view_proj, xray_rt.width,
                                                    xray_rt.height, xray_rt.color_format, cfg,
                                                    outline_scale);
                }
            } catch (const std::exception &error) {
                xray_error = error.what();
            }
            sg_end_pass();
            gpu_pass_timer_.stamp("event xray");
        }
        if (!draw_detector) {
            sg_begin_pass(&scene_pass);
            if (!xray_ready) {
                gpu_wait_ms = stm_ms(stm_since(gpu_wait_start));
            }
        }

        if (scene && scene_uploaded) {
            // Choose between the base scene (interactive shader-cut preview) and the
            // baked Boolean-cut scene. The cut scene is shown only when the Boolean
            // cut is enabled and a resident bake matches the committed angle —
            // otherwise (cut disabled, mid-drag, or a rebuild in flight) we show the
            // base scene with the live shader cut. The two cut methods are never
            // active together, which is what avoids the discard-vs-cut-face z-fight.
            active_renderer = &renderer;
            last_shown_cut = cut_ready;

            SceneRenderer::RenderFlags flags;
            flags.cull = cfg.cull;
            flags.motion_tube_lod = motion_tube_lod;
            flags.tube_occlusion = tube_occlusion;
            if (cut_ready) {
                // Geometry already carries watertight cut faces — no shader discard.
                flags.angle_cut = false;
                flags.shader_angle_cut = false;
            } else if (cfg.boolean_cut) {
                // Boolean cut enabled but its bake isn't current (dragging / baking):
                // preview the cut interactively with the shader discard.
                flags.angle_cut = true;
                flags.shader_angle_cut = true;
            } else {
                // No Boolean cut — honour the standalone shader/instance cut toggles.
                flags.angle_cut = cfg.angle_cut;
                flags.shader_angle_cut = cfg.shader_angle_cut;
            }
            flags.angle_cut_start_deg = cfg.angle_cut_start_deg;
            flags.angle_cut_end_deg = cfg.angle_cut_end_deg;
            flags.enable_pbr = cfg.enable_pbr;
            flags.material_prefilter = quality.enable_material_prefilter;
            flags.material_prefilter_scale = quality.material_prefilter_scale;
            flags.material_prefilter_band = quality.material_prefilter_band;
            flags.material_prefilter_metallic = quality.material_prefilter_metallic;
            flags.lod_hull_enable = quality.lod_hull_enable;
            flags.lod_hull_force = quality.lod_hull_force;
            flags.lod_hull_screen_px = quality.lod_hull_screen_px;
            flags.lod_hull_band_px = quality.lod_hull_band_px;
            // Overdraw debug view: draw every group through the additive
            // no-depth pipeline so the color target accumulates a per-pixel
            // fragment count for the composite's heatmap.
            flags.overdraw = quality.debug_view == DebugView::Overdraw;
            // Single source of truth for sun direction: ibl_settings.sun_dir
            // drives both the IBL bake and the analytical light, so the baked
            // reflected sun lines up with the analytical highlight (docs §9.1).
            flags.sun_dir = ibl_settings.sun_dir;
            flags.sun_intensity = ibl_settings.sun_intensity;
            // AO is not consumed in the scene shader — it's applied in the
            // composite pass, current-frame (see the AO pass below + composite).
            scene_submit_ms = 0.0;
            if (draw_detector) {
                const auto scene_submit_start = stm_now();
                renderer.beginScenePass(camera, proj, scene_rt, scene_pass, flags);
                const double wait = renderer.lastFrameStats().wait_ms;
                if (!xray_ready) {
                    gpu_wait_ms = wait;
                }
                scene_submit_ms = stm_ms(stm_since(scene_submit_start)) - wait;
            }
        }

        // Run GTAO and its bilateral filter on detector depth alone.
        const bool ao_active = quality.enable_ao && quality.debug_view == DebugView::Off &&
                               ao_rt.color.id != SG_INVALID_ID && draw_detector &&
                               (!quality.enable_ao_denoise || ao_rt_raw.color.id != SG_INVALID_ID);
        sg_end_pass();
        gpu_pass_timer_.stamp("scene");
        ao_valid = false;
        if (ao_active) {
            // GTAO target: the raw scratch when we'll denoise, else ao_rt directly.
            AoRenderTarget &gtao_target = quality.enable_ao_denoise ? ao_rt_raw : ao_rt;
            sg_pass ao_pass_desc{};
            ao_pass_desc.action.colors[0].load_action = SG_LOADACTION_DONTCARE;
            ao_pass_desc.attachments = gtao_target.passAttachments();
            ao_pass_desc.label = "ao_pass";
            sg_begin_pass(&ao_pass_desc);
            ao_pass.draw(scene_rt, camera, gtao_target.width, gtao_target.height, quality,
                         offset_ndc);
            sg_end_pass();
            gpu_pass_timer_.stamp("ao");

            if (quality.enable_ao_denoise) {
                sg_pass denoise_pass_desc{};
                denoise_pass_desc.action.colors[0].load_action = SG_LOADACTION_DONTCARE;
                denoise_pass_desc.attachments = ao_rt.passAttachments();
                denoise_pass_desc.label = "ao_denoise_pass";
                sg_begin_pass(&denoise_pass_desc);
                ao_denoise_pass.draw(ao_rt_raw, scene_rt, camera, ao_rt.width, ao_rt.height);
                sg_end_pass();
                gpu_pass_timer_.stamp("denoise");
            }

            ao_valid = true;
        }

        // Resolve the sky, AO and exposure before events can change the depth
        // used for sky classification. Keep FXAA after all overlay blending.
        if (resolve_display && composite.prepareDisplay(scene_rt.color_format) &&
            (display_rt.matches(want_w, want_h, scene_rt.color_format) ||
             display_rt.create(want_w, want_h, scene_rt.color_format, "detector_display"))) {
            sg_pass pass{};
            pass.label = "detector_display";
            pass.action.colors[0].load_action = SG_LOADACTION_DONTCARE;
            pass.attachments = display_rt.passAttachments();
            sg_begin_pass(&pass);
            draw_composite(CompositePass::Stage::BeforeOverlays);
            sg_end_pass();
            display_ready = true;
        }
        if (overlays) {
            // Reuse detector depth for X-ray and visible event tests. Debug
            // views and allocation failure retain the original scene target.
            auto resume = scene_pass;
            resume.label = "overlays";
            if (display_ready) {
                resume.attachments.colors[0] = display_rt.color_attachment_view;
            }
            resume.action.colors[0].load_action = SG_LOADACTION_LOAD;
            resume.action.depth.load_action = SG_LOADACTION_LOAD;
            sg_begin_pass(&resume);
        }

        // Only detector depth participates in the X-ray comparison. Normal
        // draws below still own all event fragments in front of the detector.
        if (draw_xray && xray_error.empty()) {
            try {
                blit_pass_.drawXray(xray_rt);
            } catch (const std::exception &error) {
                xray_error = error.what();
            }
        }
        std::string render_error;
        if (draw_events) {
            try {
                event_renderer.render(events.current, camera, view_proj, scene_rt.color_format, cfg,
                                      event_height, EventRenderer::Target::Scene, collision);
            } catch (const std::exception &error) {
                render_error = error.what();
            }
        }
        std::string geometry_error;
        if (draw_geometry_outline) {
            // Show the full selected sensor even when the wedge cuts through it.
            // Passive placements still follow the detector cut.
            auto clipping = cfg;
            clipping.event_full_azimuth = geometry->rows().at(geometry->selection()).sensitive;
            try {
                geometry_outline.render(camera, view_proj, scene_rt.width, scene_rt.height,
                                        scene_rt.color_format, clipping, true, outline_scale);
            } catch (const std::exception &error) {
                geometry_error = error.what();
            }
        }
        std::string outline_error;
        if (draw_outlines) {
            try {
                outline_renderer.render(camera, view_proj, scene_rt.width, scene_rt.height,
                                        scene_rt.color_format, cfg, cfg.event_outline_xray,
                                        outline_scale);
            } catch (const std::exception &error) {
                outline_error = error.what();
            }
        }
        if (overlays) {
            sg_end_pass();
            gpu_pass_timer_.stamp("overlays");
        }
        if (!xray_error.empty()) {
            cfg.event_xray = EventXray::Off;
            ++scene_revision_;
            notifications.error(std::format("X-ray unavailable: {}", xray_error));
            std::println(stderr, "viewer: X-ray unavailable: {}", xray_error);
            if (bench_pending_ || bench_ || startup_screenshot_pending || exporter_.active()) {
                event_render_failed = true;
                sapp_quit();
            }
        }
        if (!geometry_error.empty()) {
            geometry_outline.clear();
            geometry->outline = {};
            geometry_dirty = true;
            notifications.error(std::format("Geometry outline: {}", geometry_error));
        }
        if (!outline_error.empty()) {
            outlineError(outline_error);
        }
        if (!render_error.empty()) {
            eventError(render_error);
        }
    } else {
        // Reuse the scene targets or a completed progressive image.
        gpu_wait_ms = 0.0;
        scene_submit_ms = 0.0;
    }

    // Split the submit timer here: everything above is pure CPU encoding of the
    // offscreen passes; everything below starts with the swapchain drawable
    // acquisition (sglue_swapchain), which on Metal blocks on GPU backpressure
    // when the GPU is behind. Splitting at this boundary separates real CPU
    // submission cost (encode_ms) from the GPU-bound stall (present_ms).
    const uint64_t present_start = stm_now();

    const auto final_stage =
        display_ready ? CompositePass::Stage::AfterOverlays : CompositePass::Stage::Scene;
    // Blend only the finished scene, including tone mapping and optional FXAA.
    // The UI is drawn later, so text and cursor movement never enter history.
    if (frame.sample > 0) {
        sg_pass pass{};
        auto &color = pass.action.colors[0];
        color.load_action = frame.sample == 1 ? SG_LOADACTION_CLEAR : SG_LOADACTION_LOAD;
        color.clear_value = {0.f, 0.f, 0.f, 1.f};
        color.store_action = SG_STOREACTION_STORE;
        pass.attachments = aa_history_.passAttachments();
        pass.label = "progressive_aa_pass";
        sg_begin_pass(&pass);
        draw_composite(final_stage, frame.sample);
        sg_end_pass();
    }

    // Render the composite + ImGui into the persistent present-cache target
    // rather than straight to the swapchain, then blit the cache into the
    // swapchain. The cache lets the throttle re-present the last full frame with
    // just the blit (presentCachedFrame) — cheaper than re-running composite +
    // ImGui, and it means every D3D11 Present() (sokol issues one unconditionally
    // after every frame callback) scans out a valid frame instead of a stale
    // flip-model back buffer. present_cache_ mirrors the swapchain's color/depth
    // format + (single-sample) count so the composite / ImGui pipelines match.
    beginPresentPass(false);
    if (frame.use_history) {
        blit_pass_.draw(aa_history_.color_texture_view);
    } else {
        draw_composite(final_stage);
    }
    ImGui_ImplSokol_Draw();
    sg_end_pass();
    // Present-cache pass GPU cost: the fullscreen composite (tonemap + FXAA at
    // full window res) plus the ImGui draw on top.
    gpu_pass_timer_.stamp("composite");

    // Blit the freshly-rendered cache into the swapchain.
    blitPresentCacheToSwapchain();

    // Export capture: composite the same converged frame into the full-res
    // offscreen LDR target (no ImGui). PngExporter::postRender reads it back next.
    if (exporting_frame && exporter_.capture() && exporter_.outTarget().color.id != SG_INVALID_ID) {
        sg_pass export_pass{};
        export_pass.action.colors[0].load_action = SG_LOADACTION_DONTCARE;
        export_pass.action.depth.load_action = SG_LOADACTION_DONTCARE;
        export_pass.attachments = exporter_.outTarget().passAttachments();
        export_pass.label = "export_pass";
        sg_begin_pass(&export_pass);
        draw_composite(final_stage);
        sg_end_pass();
        gpu_pass_timer_.stamp("export");
    }

    // Bench capture: composite the current frame into a window-res LDR target at
    // the *live* quality (not the supersampled export path) so the bench grabs
    // "the current frame". Read back in benchCaptureReadback() after render().
    // Not stamped — this runs on a non-measured frame, so it can't skew timings.
    if (bench_ && !bench_capture_request_.empty() && !bench_capture_issued_) {
        sg_environment benv = sglue_environment();
        sg_pixel_format cfmt = benv.defaults.color_format;
        if (cfmt == SG_PIXELFORMAT_NONE) {
            cfmt = SG_PIXELFORMAT_RGBA8;
        }
        sg_pixel_format dfmt = benv.defaults.depth_format;
        if (dfmt == SG_PIXELFORMAT_NONE) {
            dfmt = SG_PIXELFORMAT_DEPTH;
        }
        if (!bench_grab_rt_.matches(fb_width, fb_height, cfmt, dfmt)) {
            bench_grab_rt_.create(fb_width, fb_height, cfmt, dfmt, /*for_readback=*/true);
        }
        sg_pass grab_pass{};
        grab_pass.action.colors[0].load_action = SG_LOADACTION_DONTCARE;
        grab_pass.action.depth.load_action = SG_LOADACTION_DONTCARE;
        grab_pass.attachments = bench_grab_rt_.passAttachments();
        grab_pass.label = "bench_grab_pass";
        sg_begin_pass(&grab_pass);
        draw_composite(final_stage);
        sg_end_pass();
        bench_capture_issued_ = true;
    }

    gpu_pass_timer_.endFrame();
    sg_commit();
    // This frame, independent of detector readiness and AA convergence, enables Next.
    // Inspection-only rows are available even without a drawable scene.
    if (frame.render_scene &&
        (!events.current.instance_count || quality.debug_view != DebugView::Overdraw)) {
        event_session.presented();
    }
    quality = saved_quality;
    // sg_commit() rotates cur_frame → prev_frame, so the frame we just
    // submitted is in prev_frame (cur_frame is now cleared for the next one).
    render_stats = sg_query_stats().prev_frame;
    const uint64_t render_end = stm_now();
    encode_ms = stm_sec(stm_diff(present_start, render_submit_start)) * 1000.0;
    present_ms = stm_sec(stm_diff(render_end, present_start)) * 1000.0;
    render_submit_ms = stm_sec(stm_diff(render_end, render_submit_start)) * 1000.0;
}

void App::Impl::ensurePresentCache() {
    const sg_environment env = sglue_environment();
    sg_pixel_format cfmt = env.defaults.color_format;
    if (cfmt == SG_PIXELFORMAT_NONE) {
        cfmt = SG_PIXELFORMAT_RGBA8;
    }
    sg_pixel_format dfmt = env.defaults.depth_format;
    if (dfmt == SG_PIXELFORMAT_NONE) {
        dfmt = SG_PIXELFORMAT_DEPTH;
    }
    // Match the swapchain's color+depth format (and single sample count) so the
    // composite / ImGui pipelines — created against the swapchain defaults —
    // validate against this offscreen pass.
    if (!present_cache_.matches(fb_width, fb_height, cfmt, dfmt)) {
        present_cache_.create(fb_width, fb_height, cfmt, dfmt, /*for_readback=*/false);
    }
}

void App::Impl::beginPresentPass(bool clear) {
    ensurePresentCache();
    sg_pass pass{};
    pass.action.colors[0].load_action = clear ? SG_LOADACTION_CLEAR : SG_LOADACTION_DONTCARE;
    pass.action.colors[0].clear_value = {16.f / 255, 17.f / 255, 19.f / 255, 1.f};
    pass.action.depth.load_action = SG_LOADACTION_DONTCARE;
    pass.attachments = present_cache_.passAttachments();
    pass.label = "present_cache_pass";
    ImGui_ImplSokol_Flush();
    sg_begin_pass(&pass);
}

void App::Impl::blitPresentCacheToSwapchain() {
    sg_pass swap_pass{};
    swap_pass.action.colors[0].load_action = SG_LOADACTION_DONTCARE;
    swap_pass.action.depth.load_action = SG_LOADACTION_DONTCARE;
    swap_pass.swapchain = sglue_swapchain();
    swap_pass.label = "swapchain_blit_pass";
    sg_begin_pass(&swap_pass);
    blit_pass_.draw(present_cache_.color_texture_view);
    sg_end_pass();
}

bool App::Impl::presentCachedFrame() {
    // Nothing cached yet (before the first full frame) — let the caller render
    // normally so the cache gets populated.
    if (present_cache_.color.id == SG_INVALID_ID) {
        return false;
    }
    // If the window resized since the cached frame, its dimensions no longer
    // match the swapchain; blitting would stretch it. A resize bumps the
    // activity clock (full rate), so the very next frame renders fresh anyway —
    // fall through to a real render this frame.
    if (present_cache_.width != static_cast<uint32_t>(sapp_width()) ||
        present_cache_.height != static_cast<uint32_t>(sapp_height())) {
        return false;
    }
    blitPresentCacheToSwapchain();
    sg_commit();
    return true;
}

namespace {
// Every URL query key the steer sync manages; unchecked categories emit no value
// so their keys are cleared from the address bar on the next commit.
constexpr const char *kUrlManagedKeys =
    "cull,pauseWhenUnfocused,autoOrbit,orbitSpeed,angleCut,shaderAngleCut,booleanCut,"
    "cutStart,cutEnd,pbr,background,cameraTargetX,cameraTargetY,cameraTargetZ,cameraDistance,"
    "cameraYaw,cameraPitch,cameraProjection";
} // namespace

std::string App::Impl::browserUrlStateQuery(bool include_view, bool include_camera) const {
    std::string query;
    // Sync only the installed event. A pending seek may still fail, and a
    // local overlay cannot be reopened by a recipient of the link.
    if (events.source.published) {
        appendUrlParam(query, "eventIndex", std::to_string(events.index));
    }
    if (include_view) {
        if (cfg.cull != CullOverride::Auto) {
            appendUrlParam(query, "cull",
                           cfg.cull == CullOverride::ForceCull ? "force-on" : "force-off");
        }
        appendUrlBool(query, "pauseWhenUnfocused", cfg.pause_when_unfocused, true);
        appendUrlBool(query, "autoOrbit", cfg.auto_orbit, false);
        appendUrlFloat(query, "orbitSpeed", cfg.auto_orbit_speed_deg, 15.f);
        appendUrlBool(query, "angleCut", cfg.angle_cut, false);
        appendUrlBool(query, "shaderAngleCut", cfg.shader_angle_cut, true);
        // A bare angleCut=1 now requests caps. Pin the method in shared
        // links so an open cut stays open, even over a capped publication.
        if (cfg.angle_cut || cfg.boolean_cut) {
            appendUrlParam(query, "booleanCut", cfg.boolean_cut ? "1" : "0");
        }
        appendUrlFloat(query, "cutStart", cfg.angle_cut_start_deg, 0.f);
        appendUrlFloat(query, "cutEnd", cfg.angle_cut_end_deg, 90.f);
        appendUrlBool(query, "pbr", cfg.enable_pbr, true);
        // Sync an explicit sky choice, but don't pin the default sky on reload.
        // A pinned background disables the automatic dark backdrop for events.
        if (quality.background_override || quality.background.mode == BackgroundMode::Solid) {
            const auto background = quality.visibleBackground();
            auto bg = formatBackgroundSpec(background.mode, background.color);
            if (bg.starts_with('#')) {
                bg.erase(bg.begin());
            }
            appendUrlParam(query, "background", bg);
        }
    }
    if (include_camera) {
        appendUrlParam(query, "cameraTargetX", formatUrlFloat(camera.target.x));
        appendUrlParam(query, "cameraTargetY", formatUrlFloat(camera.target.y));
        appendUrlParam(query, "cameraTargetZ", formatUrlFloat(camera.target.z));
        appendUrlParam(query, "cameraDistance", formatUrlFloat(camera.distance));
        appendUrlParam(query, "cameraYaw", formatUrlFloat(glm::degrees(camera.yaw)));
        appendUrlParam(query, "cameraPitch", formatUrlFloat(glm::degrees(camera.pitch)));
        if (camera.projection == ProjectionMode::Orthographic) {
            appendUrlParam(query, "cameraProjection", "orthographic");
        }
    }
    return query;
}

void App::Impl::syncBrowserUrl() const {
    if constexpr (platform::kIsWeb) {
        if (event_capture || !canSaveViewerState(cfg, camera_framed)) {
            return;
        }
        const std::string state_query =
            browserUrlStateQuery(ui_state.url_sync_view, ui_state.url_sync_camera);
        platform_->commitUrlState(state_query, kUrlManagedKeys);
    }
}

void App::Impl::tickUrlSync() {
    if (!platform::kIsWeb || !canSaveViewerState(cfg, camera_framed) ||
        !ui_state.url_sync_continuous) {
        return;
    }
    // Debounce: only re-write the address bar when the steer actually changed and
    // at most a few times a second, so orbiting doesn't spam history.replaceState.
    auto query = browserUrlStateQuery(ui_state.url_sync_view, ui_state.url_sync_camera);
    const auto now = std::chrono::steady_clock::now();
    if (query != last_url_query_ && now - last_url_commit_ > std::chrono::milliseconds(300)) {
        platform_->commitUrlState(query, kUrlManagedKeys);
        last_url_query_ = std::move(query);
        last_url_commit_ = now;
    }
}

void App::Impl::processCommands() {
    if (!cfg.connection) {
        return;
    }
    cfg.connection->poll();
    auto commands = cfg.connection->takeCommands();
    if (auto pending = event_session.resumePending()) {
        commands.emplace_back(std::move(*pending));
    }
    if (!commands.empty()) {
        last_activity_time = stm_now();
    }
    for (auto &command : commands) {
        if (const auto *set = std::get_if<commands::SetCamera>(&command)) {
            // A host may send its initial pose after the base is framed but
            // before the cut is ready. Present that pose in full on first draw.
            setCameraPose(set->pose, set->animate && scene_presented_);
        } else if (const auto *get = std::get_if<commands::GetCamera>(&command)) {
            cfg.connection->publish(events::CameraResponse{get->request_id, camera});
        } else if (const auto *end = std::get_if<commands::EndEvents>(&command)) {
            event_session.end(end->session);
        } else if (auto *lost = std::get_if<commands::EventDisconnected>(&command)) {
            if (!lost->message.empty()) {
                notifications.error(lost->message);
            }
            event_session.disconnect(std::move(lost->message));
        } else if (const auto *begin = std::get_if<commands::BeginEvent>(&command)) {
            const bool new_session = !event_session.continues(begin->step);
            const bool was_cycling = event_session.animation.cycling();
            if (event_session.begin(begin->step)) {
                cancelEventRead();
                if (was_cycling) {
                    // The resident event remains visible while the live step decodes.
                    ++scene_revision_;
                }
                undecided_json = {};
                if (new_session) {
                    ui_state.show_events = ui_state.focus_events = true;
                }
            } else if (begin->step && begin->step->status() == StepStatus::Failed) {
                notifications.error(begin->step->error());
            }
        } else if (auto *show = std::get_if<commands::ShowEvent>(&command)) {
            if (event_session.show(std::move(*show), eventOptions(eventScale()),
                                   [this](const auto &data) { event_renderer.upload(data); })) {
                eventInstalled();
            }
        }
    }
    cfg.connection->poll();
}

void App::Impl::publishPresentedFrame() {
    if (!cfg.connection || !scene || !scene_uploaded || !camera_framed) {
        return;
    }
    // With the Boolean cut enabled the base scene is drawn first with the shader
    // discard, and the capped cut bake replaces it a few frames later. Hold the
    // announcement (and, by returning before last_published_camera_ is set, any
    // CameraChanged) until the frame just rendered drew the settled cut scene, so
    // an embedding host does not fade into the interim preview and then see it
    // pop. If the cut has stalled (failed build/upload, nothing in flight) the
    // base frame is announced instead: a host left waiting forever is worse than
    // a shader-cut view.
    if (!scene_presented_ && !scenePresentable(booleanCutStatus(), last_shown_cut)) {
        return;
    }
    if (!scene_presented_) {
        cfg.connection->publish(events::ScenePresented{camera});
        scene_presented_ = true;
    } else if (!last_published_camera_ || camera.target != last_published_camera_->target ||
               camera.distance != last_published_camera_->distance ||
               camera.yaw != last_published_camera_->yaw ||
               camera.pitch != last_published_camera_->pitch ||
               camera.projection != last_published_camera_->projection) {
        cfg.connection->publish(events::CameraChanged{camera});
    }
    last_published_camera_ = camera;
    cfg.connection->poll();
}

void App::Impl::setCameraPose(const Camera &pose, bool animate) {
    // Take only the pose; keep fov and let dolly() re-derive the clip planes.
    Camera to = camera;
    to.target = pose.target;
    to.distance = pose.distance;
    to.yaw = pose.yaw;
    to.pitch = pose.pitch;
    to.projection = pose.projection;
    to.sanitize();
    if (!camera_framed) {
        // The scene has not been framed yet: framing would overwrite whatever we
        // set now, so route the pose through the initial-camera slot instead
        // (applyInitialCamera reapplies it right after frameBounds).
        cfg.initial_camera = to;
        // A later archive manifest must not replace an explicit camera request.
        startup_overrides.camera = to;
        camera_transition_.cancel();
        return;
    }
    if (animate) {
        camera_transition_.start(camera, to, CameraTransition::Clock::now());
    } else {
        camera_transition_.cancel();
        camera = to;
        camera.dolly(1.f, scene_radius);
    }
    // Wake the frame loop so an unfocused window renders the new pose.
    last_activity_time = stm_now();
}

void App::Impl::tickCameraTransition() {
    if (!camera_transition_.active()) {
        return;
    }
    // User input takes over immediately rather than fighting the transition.
#ifdef __EMSCRIPTEN__
    if (touch.navigating()) {
        camera_transition_.cancel();
        return;
    }
#endif
    const ImGuiIO &io = ImGui::GetIO();
    if (io.MouseDown[0] || io.MouseDown[2] || pending_scroll_x != 0.f || pending_scroll_y != 0.f ||
        !platform_gesture_events.empty()) {
        camera_transition_.cancel();
        return;
    }
    camera_transition_.update(camera, scene_radius, CameraTransition::Clock::now());
    last_activity_time = stm_now();
}

void App::Impl::addProjectPath(const std::filesystem::path &path) {
    using enum ProjectDropDecision::Kind;
    if (pending_change_) {
        notifications.warning("Finish the project change, then add the file again.");
        return;
    }
    if (path.empty() || project_ == nullptr || viewer_locked_) {
        return; // viewer mode is a locked presentation — no ingestion
    }
    auto decision = project_->planAddPath(path);
    if (decision.kind == Accept) {
        project_->addPath(path);
        if (path.filename().string() == kProjectManifestKey) {
            projectSettingsChanged();
        }
        build_controller_.clearError();
        return;
    }

    if (decision.kind == Confirm) {
        enqueueProjectDropModal(std::move(decision), [this, path = path]() {
            if (project_ == nullptr) {
                return;
            }
            const auto generation = project_->generation();
            project_->addPath(path);
            if (project_->generation() != generation) {
                projectMemberChanged(path.filename().string());
            }
            build_controller_.clearError();
        });
    } else {
        enqueueProjectDropModal(std::move(decision), {});
    }
}

void App::Impl::addProjectBytes(const std::string &filename, std::span<const std::byte> bytes) {
    using enum ProjectDropDecision::Kind;
    if (pending_change_) {
        notifications.warning("Finish the project change, then add " + filename + " again.");
        return;
    }
    if (filename.empty() || project_ == nullptr || viewer_locked_) {
        return; // viewer mode is a locked presentation — no ingestion
    }
    // A dropped/picked `.nhproj` is a whole project, not a file to add: open it.
    if (isProjectArchive(filename)) {
        openArchiveFromBytes(bytes);
        return;
    }
    auto decision = project_->planAddBytes(filename, bytes);
    if (decision.kind == Accept) {
        project_->addBytes(filename, bytes);
        if (filename == kProjectManifestKey) {
            projectSettingsChanged();
        }
        build_controller_.clearError();
        return;
    }

    if (decision.kind == Confirm) {
        enqueueProjectDropModal(
            std::move(decision),
            [this, filename, bytes = std::vector<std::byte>(bytes.begin(), bytes.end())]() {
                if (project_ == nullptr) {
                    return;
                }
                const auto generation = project_->generation();
                project_->addBytes(filename,
                                   std::span<const std::byte>{bytes.data(), bytes.size()});
                if (project_->generation() != generation) {
                    projectMemberChanged(filename);
                }
                build_controller_.clearError();
            });
    } else {
        enqueueProjectDropModal(std::move(decision), {});
    }
}

std::string App::Impl::publicationUnitsNotice(const ProjectManifest &manifest) const {
    if (!cfg.published_world_scale || manifest.world_scale == cfg.published_world_scale) {
        return {};
    }
    return std::format("\n\nThis site uses {:.6g} detector units per mm. The archive alone "
                       "does not include this override. {}",
                       *cfg.published_world_scale,
                       viewer_locked_ ? "Download a published package to keep it."
                                      : "Use Project > Event settings to save these units.");
}

void App::Impl::includeCurrentEvent() {
    const auto *archive = dynamic_cast<const ArchiveProjectFs *>(project_.get());
    if (!archive || viewer_locked_ || pending_change_ || !events.current.source.valid()) {
        return;
    }
    // Pin exactly the displayed event, independent of filters or later live
    // samples. Do not retain the recording, connection or producer step.
    const auto snapshot = events.current.source;
    const auto manifest = archive->manifest();
    RetainedModal modal;
    modal.title = "Include current event in project";
    modal.message = std::format(
        "Include event {} as the opening event? The project will contain all collections, "
        "hidden rows, associations and event metadata.",
        snapshot.key());
    if (!manifest.event_error.empty()) {
        modal.message += "\n\nThe project has invalid event settings (" + manifest.event_error +
                         "). Including this event replaces the opening event selection.";
    }
    if (!manifest.event_source.empty()) {
        modal.message += "\n\nThe previous default file will stay in the project (" +
                         manifest.event_source + ").";
    }
    if (cfg.event_world_scale_explicit && manifest.world_scale != events.current.world_scale) {
        modal.message += "\n\nThe current detector units override applies to this session only. "
                         "To save units, use Project > Event settings.";
    } else {
        modal.message += publicationUnitsNotice(manifest);
    }
    modal.confirm_label = "Include event";
    modal.show_cancel = true;
    modal.on_confirm = [this, snapshot, project_id = upload_target,
                        generation = archive->generation()]() {
        auto *target = dynamic_cast<ArchiveProjectFs *>(project_.get());
        if (!target || viewer_locked_ || pending_change_ || project_id != upload_target ||
            generation != target->generation()) {
            notifications.warning("The project changed. Include the event again.");
            return;
        }
        try {
            auto example = nodehammer::detail::encodeEventExample(snapshot);
            target->initializeManifest(build_controller_.rootConfigKey(),
                                       build_controller_.rootGeometryKey());
            const auto prior = target->manifest().event_source;
            const auto key = target->includeEvent(std::move(example));
            projectSettingsChanged();
            notifications.info(key == prior ? "This event is already included in " + key
                                            : "Project will open with " + key);
        } catch (const std::exception &error) {
            notifications.error(std::format("Could not include event: {}", error.what()));
        }
    };
    enqueueModal(std::move(modal));
}

void App::Impl::bindEventAuthoring(ui::UiActions &actions, const ProjectManifest &manifest) {
    auto *archive = dynamic_cast<ArchiveProjectFs *>(project_.get());
    if (!archive || viewer_locked_ || pending_change_ ||
        (manifest.config_key.empty() &&
         !archive->canInitializeManifest(build_controller_.rootConfigKey(),
                                         build_controller_.rootGeometryKey()))) {
        return;
    }
    actions.include_event = [this]() { includeCurrentEvent(); };
    actions.set_default_events = [this, archive](std::string_view key) {
        try {
            archive->initializeManifest(build_controller_.rootConfigKey(),
                                        build_controller_.rootGeometryKey());
            archive->setEventSource(key);
            projectSettingsChanged();
            notifications.info(key.empty() ? "Cleared the default event. The file is unchanged."
                                           : "Project will open with " + std::string(key));
        } catch (const std::exception &error) {
            notifications.error(error.what());
        }
    };
    actions.set_project_scale = [this, archive](std::optional<float> scale) {
        try {
            archive->initializeManifest(build_controller_.rootConfigKey(),
                                        build_controller_.rootGeometryKey());
            archive->setWorldScale(scale);
            // An explicit project edit (including Auto) supersedes the
            // publication's starting scale. A session override still wins.
            cfg.published_world_scale.reset();
            projectSettingsChanged();
            if (cfg.event_world_scale_explicit && cfg.event_world_scale != scale) {
                notifications.info("Project units updated. The session override is still active.");
            }
        } catch (const std::exception &error) {
            notifications.error(error.what());
        }
    };
}

void App::Impl::removeProjectKey(const std::string &key) {
    using enum ProjectDropDecision::Kind;
    if (key.empty() || project_ == nullptr || viewer_locked_ || pending_change_) {
        return; // viewer mode is a locked presentation — no edits
    }
    auto decision = project_->planRemove(key);
    if (decision.kind == Reject) {
        enqueueProjectDropModal(std::move(decision), {});
        return;
    }
    auto commit = [this, key]() {
        if (project_ == nullptr) {
            return;
        }
        try {
            project_->removeKey(key);
        } catch (const std::exception &error) {
            notifications.error(error.what());
            return;
        }
        projectMemberChanged(key);
        // A removed build root can't build; clear the selection so we fall back
        // to manifest/extension recognition rather than erroring on a missing
        // file. (Persisted web root keys re-derive from these on the next save.)
        if (build_controller_.rootConfigKey() == key) {
            build_controller_.setRootConfigKey({});
        }
        if (build_controller_.rootGeometryKey() == key) {
            build_controller_.setRootGeometryKey({});
        }
        build_controller_.clearError();
    };
    if (decision.kind == Confirm) {
        enqueueProjectDropModal(std::move(decision), std::move(commit));
    } else { // Accept — no backend removes without confirming today, but honor it.
        commit();
    }
}

void App::Impl::moveProjectKey(const std::string &from_key, const std::string &dest_dir_key) {
    using enum ProjectDropDecision::Kind;
    if (from_key.empty() || project_ == nullptr || viewer_locked_ || pending_change_) {
        return; // viewer mode is a locked presentation — no edits
    }
    const std::string basename = std::filesystem::path{from_key}.filename().string();
    if (basename.empty()) {
        return;
    }
    const std::string to_key = dest_dir_key.empty() ? basename : dest_dir_key + "/" + basename;
    if (to_key == from_key) {
        return; // dropped onto its own folder — nothing to do
    }
    auto decision = project_->planMove(from_key, to_key);
    if (decision.kind == Reject) {
        // Silent no-op decisions carry no title; only surface real rejections.
        if (!decision.title.empty()) {
            enqueueProjectDropModal(std::move(decision), {});
        }
        return;
    }
    auto commit = [this, from_key, to_key]() {
        if (project_ == nullptr) {
            return;
        }
        try {
            project_->moveKey(from_key, to_key);
        } catch (const std::exception &error) {
            notifications.error(error.what());
            return;
        }
        projectMemberChanged(from_key, to_key);
        // A moved file keeps its identity: re-point any build-root selection so
        // the same file stays selected at its new key.
        if (build_controller_.rootConfigKey() == from_key) {
            build_controller_.setRootConfigKey(to_key);
        }
        if (build_controller_.rootGeometryKey() == from_key) {
            build_controller_.setRootGeometryKey(to_key);
        }
        build_controller_.clearError();
    };
    if (decision.kind == Confirm) {
        enqueueProjectDropModal(std::move(decision), std::move(commit));
    } else { // Accept — destination is free, move immediately.
        commit();
    }
}

void App::Impl::requestProjectChange(ProjectChange action, std::unique_ptr<ProjectFs> next,
                                     bool locked, std::function<void()> after_install) {
    if (pending_change_) {
        if (action == ProjectChange::Replace) {
            notifications.warning("Finish the project change, then open the project again.");
        }
        return;
    }
    if (action == ProjectChange::Replace &&
        (!next || (initialized && next->status() == ProjectFsStatus::Error))) {
        if (next) {
            next->setLogSink(&notifications);
        }
        notifications.error("Could not open project. The current project is unchanged.");
        return;
    }
    pending_change_.emplace(
        PendingChange{action, std::move(next), locked, std::move(after_install)});
    // Close an idle Publish window first. A worker can finish writing the
    // current snapshot before a replacement or quit is allowed to proceed.
    if (!publication) {
        promptProjectChange();
    }
}

void App::Impl::promptProjectChange() {
    const auto action = pending_change_->action;
    // Host-controlled surfaces have no dialog layer and accept no file drops.
    const auto prompt =
        cfg.presentation == PresentationMode::Surface
            ? SavePrompt::None
            : projectSavePrompt(*project_, action, platform::kIsWeb, initial_generation_);
    if (prompt == SavePrompt::None) {
        finishProjectChange();
        return;
    }

    RetainedModal modal;
    switch (action) {
    case ProjectChange::Close:
        modal.title = "Close project?";
        break;
    case ProjectChange::Replace:
        modal.title = "Replace current project?";
        break;
    case ProjectChange::Quit:
        modal.title = "Quit Nodehammer?";
        break;
    }
    modal.message = "Save your changes before continuing?";
    modal.confirm_label = "Discard";
    modal.show_cancel = true;
    modal.on_confirm = [this]() { finishProjectChange(); };
    modal.on_cancel = [this]() { pending_change_.reset(); };
    if (prompt == SavePrompt::Download) {
        modal.message = "Download a copy before discarding this project. Check that the download "
                        "finished, then choose Discard to continue.";
        modal.first_label = "Download archive...";
        modal.keep_after_first = true;
        modal.on_first = [this]() {
            try {
                const auto &archive = static_cast<const ArchiveProjectFs &>(*project_);
                platform_->downloadArchive("project.nhproj", archive.serialize());
            } catch (const std::exception &error) {
                notifications.error(std::format("Could not download archive: {}", error.what()));
            }
        };
    } else if (prompt == SavePrompt::Save) {
        modal.first_label = "Save";
        modal.on_first = [this]() {
            const auto &archive = static_cast<const ArchiveProjectFs &>(*project_);
            saveActiveArchiveTo(archive.path());
        };
    } else {
        modal.first_label = "Save archive as...";
        modal.on_first = [this]() { platform_->saveArchivePicker(); };
    }
    if (const auto *archive = dynamic_cast<const ArchiveProjectFs *>(project_.get())) {
        modal.event_files = archiveEventFiles(*archive);
        modal.message += publicationUnitsNotice(archive->manifest());
    } else {
        // Loose bags are flat and save every member, including ordinary files.
        for (const auto &file : project_->list()) {
            if (!file.is_directory && mayContainEvents(file.key)) {
                modal.event_files.push_back(file.key);
            }
        }
    }
    enqueueModal(std::move(modal));
}

void App::Impl::finishProjectChange() {
    if (!pending_change_) {
        return;
    }
    auto change = std::move(*pending_change_);
    pending_change_.reset();
#ifndef __EMSCRIPTEN__
    auto *bag =
        dynamic_cast<NativeBagProjectFs *>(promoted_bag_ ? promoted_bag_.get() : project_.get());
    if (bag && !bag->discardSession()) {
        notifications.error("Could not clear the recovery session. The project is still open.");
        return;
    }
    promoted_bag_.reset();
#endif
    switch (change.action) {
    case ProjectChange::Close:
        closeProject();
        break;
    case ProjectChange::Replace:
        installProject(std::move(change.replacement), change.locked);
        if (change.after_install) {
            change.after_install();
        }
        break;
    case ProjectChange::Quit:
        savePersistentState(true);
        quit = true;
        sapp_quit();
        break;
    }
}

void App::Impl::closeProject() {
    event_drops.clear();
    archive_fetch_pending = false;
    scene_uploaded = false;
    cfg.published_world_scale.reset();
    project_world_scale.reset();
    clearEvents();
    resetGeometry();
    scene_renderer.clearScene();
    cut_renderer.clearScene();
    scene.reset();
    cut_scene.reset();
    // Web application mode: closing clears the persisted IDB slot so the empty
    // project doesn't get restored on the next reload.
    const bool clear_slot = webAppModeProject() && web_persistence_.writable();
    project_.reset(); // release any old recovery lock before opening a fresh slot
    ++upload_target;
    project_ = emptyProject();
    web_root_keys_applied_ = true;
    initial_generation_ = project_->generation();
    quality.background_override = startup_overrides.background;
    project_->setLogSink(&notifications);
    web_persistence_.reset(clear_slot ? 0 : initial_generation_);
    if (clear_slot) {
        flushWebProjectPersistence();
    }
    // Drops the pristine cache, root keys, session keys, the pending-cut
    // flag, and the persistent error in one shot.
    build_controller_.reset();
    active_modals.clear();
    cut_uploaded = false;
    camera_framed = false;
    scene_presented_ = false;
    scene_radius = 0.f;
    notifications.info("Project closed");
}

void App::Impl::installProject(std::unique_ptr<ProjectFs> proj, bool locked) {
    ++upload_target;
    project_ = std::move(proj);
    initial_generation_ = project_->generation();
    project_->setLogSink(&notifications);
    build_controller_.setRootKeys({}, {});
    active_modals.clear();
    viewer_locked_ = locked;
    archive_fetch_pending = false;
    // Reset IDB persistence bookkeeping; the debounce re-evaluates from the new set.
    web_persistence_.reset();
    // An explicit open (or viewer-mode install) is a distinct project: honor its
    // own manifest and suppress the persisted-selection safety net so a previous
    // session's choice isn't imposed on it.
    web_root_keys_applied_ = true;
    applyProjectManifest();
}

void App::Impl::projectMemberChanged(std::string_view key, std::string_view destination) {
    if (key == kProjectManifestKey || destination == kProjectManifestKey) {
        projectSettingsChanged();
    }
    const auto affected = [&](std::string_view member) {
        return !member.empty() && (member == key || member == destination);
    };
    if (project_event_request && event_session.current(*project_event_request) &&
        affected(requested_project_key)) {
        // A late result still holds the old immutable member and its old name.
        requestEvents();
        undecided_json.clear();
    }
    if (!event_session.attached() && affected(events.source.project_key)) {
        if (!destination.empty() && events.source.project_key == key) {
            if (events.loading_index) {
                requestEvents();
            }
            events.source.project_key = destination;
        } else {
            expireFile();
        }
    }
}

void App::Impl::projectSettingsChanged() {
    settings_generation_ = project_ ? project_->generation() : 0;
    const auto previous = project_world_scale;
    const auto *archive = dynamic_cast<const ArchiveProjectFs *>(project_.get());
    project_world_scale = cfg.published_world_scale;
    if (!project_world_scale && archive) {
        project_world_scale = archive->manifest().world_scale;
    } else if (!archive && project_) {
        const auto file = project_->resolve(kProjectManifestKey);
        if (file.status == ResolveStatus::Ready) {
            const auto manifest = parseProjectManifest(file.file.bytes.span());
            if (manifest) {
                project_world_scale = manifest->world_scale;
            }
        }
    }
    if (previous == project_world_scale && !archive) {
        return;
    }
    if (initialized && events.current.source.valid()) {
        prepareEventGeometry();
        ++scene_revision_;
    } else if (cfg.connection) {
        cfg.connection->setEventOptions(eventOptions(configuredEventScale()));
    }
}

void App::Impl::openProjectEvent(const ArchiveProjectFs &archive, const ProjectManifest &manifest) {
    // A sidecar recording can arrive before OR after the archive, or fail.
    // Its selector belongs to that source alone. Honor a pending private
    // picker, an explicit native launch file and live producers as well.
    if (manifest.event_source.empty() || cfg.live_events || event_session.attached() ||
        events.current.source.valid() || browser_file_pending || pending_recording ||
        !undecided_json.empty() ||
        (cfg.published_events && archive.provenance() == ArchiveProjectFs::Provenance::Remote)) {
        return;
    }
#ifndef __EMSCRIPTEN__
    if (event_load.pending()) {
        return;
    }
#endif
    try {
        auto member = archive.eventMember(manifest.event_source);
        const auto request = requestEvents();
        project_event_request = request;
        requested_project_key = manifest.event_source;
#ifndef __EMSCRIPTEN__
        // CLI selectors are launch-only. Never transfer one to the next project.
        const auto key = initialized ? std::string{} : cfg.event_key;
        auto index = initialized ? std::optional<std::size_t>{} : cfg.event_index;
        if (key.empty() && !index) {
            index = manifest.initial_index;
        }
        event_load.start({.request = request,
                          .input = std::move(member),
                          .options = eventOptions(configuredEventScale()),
                          .index = index,
                          .key = key,
                          .project_key = manifest.event_source});
        ui_state.show_events = ui_state.focus_events = true;
#else
        EventSource source;
        source.project_key = manifest.event_source;
        source.recording = std::make_shared<EventRecording>(projectRecording(std::move(member)));
        const auto index = source.find({}, manifest.initial_index);
        openEvents(request, std::move(source), index);
#endif
    } catch (const std::exception &error) {
        if (!initialized && (!cfg.event_key.empty() || cfg.event_index ||
                             startup_screenshot_pending || bench_pending_)) {
            throw Error(codes::kFatalEventRecording, error.what(), manifest.event_source);
        }
        notifications.error(std::format("Cannot open project event: {}", error.what()));
    }
}

void App::Impl::applyProjectManifest() {
    // The first remote archive and its independent event fetch can land in
    // either order. Opening a local project ends ownership of both.
    const auto *installed = dynamic_cast<const ArchiveProjectFs *>(project_.get());
    const bool remote =
        installed && installed->provenance() == ArchiveProjectFs::Provenance::Remote;
    if (!remote) {
        cfg.published_world_scale.reset();
    }
    if ((!remote && reading_publication) ||
        (project_event_request && event_session.current(*project_event_request))) {
        requestEvents();
        undecided_json.clear();
    }
    if (!event_session.attached() &&
        (!events.source.project_key.empty() || (!remote && events.source.published))) {
        expireFile();
    }
    project_event_request.reset();
    projectSettingsChanged();
    // Discard the previous archive's background even if the new one has no manifest.
    quality.background_override = startup_overrides.background;
    events.dark_background = !quality.background_override;
    // A self-describing archive carries a root `nodehammer.toml` with a [project]
    // section naming the entry config + geometry; honoring it makes the archive
    // "just build" on open (native, app mode, viewer mode). Absent or malformed →
    // fall back to extension-based recognition (leaves root keys empty).
    if (!project_) {
        return;
    }
    auto r = project_->resolve("nodehammer.toml");
    if (r.status != ResolveStatus::Ready) {
        return;
    }
    const auto sp = r.file.bytes.span();
    if (auto m = parseProjectManifest(sp)) {
        build_controller_.setRootKeys(m->config_key, m->geometry_key);
        if (const auto *archive = dynamic_cast<const ArchiveProjectFs *>(project_.get())) {
            if (!m->event_error.empty()) {
                notifications.warning(m->event_error);
            }
            openProjectEvent(*archive, *m);
        }
    }
    // Archive [view] is the archive layer of the steer cascade. URL/sidecar
    // startup overrides already landed on `cfg` at construction, so apply the
    // archive's view only for keys the URL didn't pin — a shared posed link (URL)
    // still wins over the archive's default view.
    const std::string_view toml_sv{reinterpret_cast<const char *>(sp.data()), sp.size()};
    if (auto ov = parseManifestViewSteer(toml_sv)) {
        ConfigStartupOverrides eff;
        if (!startup_overrides.cull) {
            eff.cull = ov->cull;
        }
        if (!startup_overrides.pause_when_unfocused) {
            eff.pause_when_unfocused = ov->pause_when_unfocused;
        }
        if (!startup_overrides.auto_orbit) {
            eff.auto_orbit = ov->auto_orbit;
        }
        if (!startup_overrides.auto_orbit_speed_deg) {
            eff.auto_orbit_speed_deg = ov->auto_orbit_speed_deg;
        }
        if (!startup_overrides.angle_cut) {
            eff.angle_cut = ov->angle_cut;
            // A launch-time angleCut already chose a method. If only the
            // method was pinned, keep it when the archive enables its cut.
            eff.boolean_cut = startup_overrides.boolean_cut ? cfg.boolean_cut : ov->boolean_cut;
        }
        eff.shader_angle_cut =
            startup_overrides.shader_angle_cut ? cfg.shader_angle_cut : ov->shader_angle_cut;
        if (!startup_overrides.angle_cut_start_deg) {
            eff.angle_cut_start_deg = ov->angle_cut_start_deg;
        }
        if (!startup_overrides.angle_cut_end_deg) {
            eff.angle_cut_end_deg = ov->angle_cut_end_deg;
        }
        if (!startup_overrides.enable_pbr) {
            eff.enable_pbr = ov->enable_pbr;
        }
        if (!startup_overrides.background && ov->background) {
            quality.background_override = ov->background;
            events.dark_background = false;
        }
        if (!startup_overrides.camera) {
            eff.camera = ov->camera;
        }
        applyViewerStartupOverrides(eff, cfg, &camera);
    }
}

void App::Impl::openArchiveFromBytes(std::span<const std::byte> bytes) {
    std::unique_ptr<ProjectFs> proj;
    try {
        proj = std::make_unique<ArchiveProjectFs>(ZipWorkingSet::openFromBytes(bytes),
                                                  ArchiveProjectFs::Provenance::Local);
    } catch (const std::exception &e) {
        notifications.error(std::string{"Failed to open archive: "} + e.what());
        return;
    }
    requestProjectChange(ProjectChange::Replace, std::move(proj));
}

void App::Impl::openArchiveRemote(std::span<const std::byte> bytes, bool locked) {
    // A local replacement can win while the initial detector is downloading.
    if (!archive_fetch_pending) {
        return;
    }
    platform::webStartupStatus("Opening project");
    std::unique_ptr<ProjectFs> proj;
    try {
        proj = std::make_unique<ArchiveProjectFs>(ZipWorkingSet::openFromBytes(bytes),
                                                  ArchiveProjectFs::Provenance::Remote);
    } catch (const std::exception &e) {
        reportArchiveError(std::string{"Failed to load viewer project: "} + e.what());
        return;
    }
    // The download is complete even if the user cancels the replacement.
    archive_fetch_pending = false;
    requestProjectChange(ProjectChange::Replace, std::move(proj), locked);
}

void App::Impl::reportArchiveError(std::string message) {
    archive_fetch_pending = false;
    // Status owns the persistent message. A second sticky toast would obscure
    // progress and errors from the next project even after recovery.
    if (ui_state.mode != ui::DesktopMode::Advanced || !ui_state.show_status || displayReady()) {
        notifications.error(message, ui::Notifications::kDefaultDuration);
    }
    build_controller_.setProjectError(std::move(message));
}

void App::Impl::applyRestoredRootKeys() {
    if (!project_) {
        return;
    }
    // Archive manifest preconfig is the fallback; apply it first so any root the
    // user never explicitly picked keeps the archive's default, then let the
    // persisted selection win over it.
    applyProjectManifest();
    applyPersistedRootKeyOverride();
}

void App::Impl::applyPersistedRootKeyOverride() {
    // Latch even when we don't apply anything: the selection is a property of
    // this project session and shouldn't be re-imposed after the user changes
    // it. The stash comes from localStorage (reliable), so this restores the
    // choice whether or not the async IDB working-set load ran.
    web_root_keys_applied_ = true;
    if (!project_ || !webAppModeProject()) {
        return;
    }
    const auto keyResolves = [this](const std::string &key) {
        return !key.empty() && project_->resolve(key).status == ResolveStatus::Ready;
    };
    if (keyResolves(persisted_roots_.config_key)) {
        build_controller_.setRootConfigKey(persisted_roots_.config_key);
    }
    if (keyResolves(persisted_roots_.geometry_key)) {
        build_controller_.setRootGeometryKey(persisted_roots_.geometry_key);
    }
}

bool App::Impl::webAppModeProject() const {
    // A publication starts with an empty bag while its remote archive loads.
    // Even then it must leave the app's IndexedDB project alone.
    if (!platform::kIsWeb || cfg.live_events || cfg.published_events ||
        cfg.presentation == PresentationMode::Surface || !cfg.web_archive_url.empty()) {
        return false;
    }
    // The working set persists in application mode (Empty scratch or a Local
    // opened `.nhproj`); web viewer mode is Remote and must never touch IDB.
    auto *ar = dynamic_cast<ArchiveProjectFs *>(project_.get());
    return ar != nullptr && ar->provenance() != ArchiveProjectFs::Provenance::Remote;
}

void App::Impl::tickWebProjectPersistence() {
    if (!webAppModeProject()) {
        return;
    }
    // Restore the persisted root selection once the project has content, whether
    // it arrived via the IDB blob restore or any other path. Decoupled from
    // onProjectBlobLoaded so a stale/missed IDB write can't strand the choice
    // (the keys themselves live in localStorage, which is reliable).
    if (!web_root_keys_applied_ && project_ != nullptr && !project_->list("").empty()) {
        applyPersistedRootKeyOverride();
    }
    if (web_persistence_.due(project_->generation(), WebProjectPersistence::Clock::now())) {
        flushWebProjectPersistence();
    }
}

void App::Impl::flushWebProjectPersistence() {
    if (!webAppModeProject()) {
        return;
    }
    const auto request = web_persistence_.beginWrite(project_->generation());
    if (!request) {
        return;
    }
    try {
        auto *ar = static_cast<ArchiveProjectFs *>(project_.get());
        if (ar->provenance() == ArchiveProjectFs::Provenance::Empty && !ar->dirty() &&
            ar->list().empty()) {
            platform_->saveProjectBlob({}, request);
        } else {
            platform_->saveProjectBlob(ar->serialize(), request);
        }
    } catch (const std::exception &) {
        onProjectBlobSaved(request, false);
    }
}

void App::Impl::onProjectBlobSaved(std::uint32_t request, bool success) {
    if (web_persistence_.complete(request, success) && !success) {
        notifications.error("Browser storage update failed. Download the project before leaving.");
    }
}

void App::Impl::onProjectBlobLoaded(std::span<const std::byte> bytes, bool success) {
    if (!success) {
        web_persistence_.finishRestore(false);
        notifications.error("Could not read browser storage. Autosave paused to protect your "
                            "previous project. Download changes before leaving.");
        return;
    }
    if (bytes.empty()) {
        web_persistence_.finishRestore(true);
        return; // IDB miss — keep the fresh empty project
    }
    // Only restore if the user hasn't already started working while the async load
    // was in flight: the current project must still be a pristine empty scratch
    // working set (Empty provenance, nothing dropped yet).
    auto *ar = dynamic_cast<ArchiveProjectFs *>(project_.get());
    if (web_root_keys_applied_ || ar == nullptr || ar->dirty() ||
        ar->provenance() != ArchiveProjectFs::Provenance::Empty || !project_->list("").empty()) {
        notifications.warning("A saved project was found after you started working. Autosave "
                              "paused. Download your changes, then reload to restore it.");
        return;
    }
    std::unique_ptr<ProjectFs> proj;
    try {
        proj = std::make_unique<ArchiveProjectFs>(ZipWorkingSet::openFromBytes(bytes),
                                                  ArchiveProjectFs::Provenance::Empty);
    } catch (const std::exception &e) {
        web_persistence_.finishRestore(false);
        notifications.warning(std::string{"Autosave paused. Could not restore saved project: "} +
                              e.what());
        return;
    }
    ++upload_target;
    project_ = std::move(proj);
    project_->setLogSink(&notifications);
    build_controller_.setRootKeys({}, {});
    // Reproduce the user's persisted root selection (double-clicked config +
    // geometry), falling back to the archive manifest for anything unset.
    applyRestoredRootKeys();
    // The restored set already matches IDB, so seed the flushed generation so the
    // debounce doesn't immediately re-write identical bytes.
    web_persistence_.reset(project_->generation());
    web_persistence_.finishRestore(true);
    notifications.info("Restored your saved project");
}

void App::Impl::stashPersistedRootKeys() {
    auto bytes = platform_->loadPersistentText(viewer_state_key);
    if (!bytes || bytes->empty()) {
        return;
    }
    if (auto state = viewerConfigStateFromToml(*bytes)) {
        persisted_roots_ = {state->root_config_key, state->root_geometry_key};
    }
}

void App::Impl::restoreWebProjectFromIdb() {
    if (!platform::kIsWeb || cfg.presentation == PresentationMode::Surface) {
        return;
    }
    // Load the persisted root selection synchronously *before* the async blob
    // load: onProjectBlobLoaded applies it, and it can fire before onInit runs
    // loadViewerConfigState. Without this the override would see an empty stash,
    // apply nothing, and latch out the real keys (blank scene on reload).
    // A slow or failed read must never let the initial empty project
    // overwrite the stored one, even if the tab closes during startup.
    web_persistence_.beginRestore(project_->generation());
    stashPersistedRootKeys();
    platform_->loadProjectBlob();
}

void App::Impl::beginPublish() try {
    const auto *archive = dynamic_cast<const ArchiveProjectFs *>(project_.get());
    if (!project_ || archive_fetch_pending || publication || pending_change_ ||
        !active_modals.empty()) {
        return;
    }
    ui::PublishDialog draft;
    draft.project_id = upload_target;
    draft.generation = project_->generation();
    if (archive && !archive->list().empty()) {
        draft.archive_files = archiveEventFiles(*archive);
        draft.project = "the current project";
        if (archive->isBound()) {
            const auto name = archive->path().filename().u8string();
            draft.project.assign(name.begin(), name.end());
        }
    }
#ifdef __EMSCRIPTEN__
    // A replacement local project must never silently pick up a previous
    // deployment's recording. The same applies to a private live session.
    if ((archive && archive->provenance() == ArchiveProjectFs::Provenance::Remote) ||
        (upload_target == 1 && cfg.web_archive_url.empty() && cfg.published_events)) {
        auto site = platform_->publishedSite();
        draft.published = std::move(site.events);
        draft.locked_copy = viewer_locked_;
        draft.lock = site.lock;
        draft.title = std::move(site.title);
        draft.view_defaults = std::move(site.view_defaults);
        draft.omitted_settings = site.omitted_settings;
        if (!draft.published.source.empty()) {
            draft.source = ui::PublishSource::Published;
        }
    }
#endif
    if (draft.project.empty() && draft.source == ui::PublishSource::Project) {
        draft.source = ui::PublishSource::File;
    }
    draft.setUnits(project_world_scale, cfg.event_world_scale_explicit
                                            ? std::optional{cfg.event_world_scale}
                                            : std::nullopt);
    publication = std::move(draft);
} catch (const std::exception &error) {
    notifications.error(std::format("Cannot prepare publication: {}", error.what()));
}

void App::Impl::publishFailed(std::string_view error) {
#ifdef __EMSCRIPTEN__
    web_package.reset();
#endif
    publication->busy = false;
    publication->error = std::format("Could not publish package: {}", error);
    if (pending_change_ || !active_modals.empty()) {
        notifications.error(publication->error);
    }
}

void App::Impl::publishPackage() try {
    auto &draft = *publication;
    const auto *archive = dynamic_cast<const ArchiveProjectFs *>(project_.get());
    if (!project_ || (!draft.project.empty() && !archive) || upload_target != draft.project_id ||
        draft.generation != project_->generation() || pending_change_) {
        draft.error = "Project changed. Cancel and reopen Publish to review the updated files.";
        return;
    }
    draft.error.clear();
    const auto options = draft.selection();
    draft.busy = true;
    auto bytes = draft.project.empty() ? std::vector<std::byte>{} : archive->serialize();
#ifdef __EMSCRIPTEN__
    const bool reuse = draft.source == ui::PublishSource::Published;
    std::optional<bool> nhe;
    if (draft.source != ui::PublishSource::Project) {
        nhe = !draft.isJson();
    }
    web_package.emplace(std::move(bytes), draft.outputLocked(), options, nhe, draft.title,
                        draft.view_defaults);
    platform_->fetchRuntimeForPublish(nhe.has_value(), reuse);
#else
    const auto path = [](std::string_view text) {
        return std::filesystem::path{std::u8string(text.begin(), text.end())};
    };
    // Only the working-set snapshot needs the viewer thread. Validation,
    // copying a large run and writing the site use an independent worker.
    const auto recording =
        draft.source == ui::PublishSource::File ? path(draft.recording) : std::filesystem::path{};
    web::LadderInputs runtime{.explicitDir = path(draft.runtime)};
    if (cfg.desktop_app) {
        runtime.embedderDir = platform::bundledWebRuntime();
    }
    publish_job.start([bytes = std::move(bytes), target = path(draft.destination), recording,
                       options, lock = draft.lock, runtime = std::move(runtime)] {
        publishNative(bytes, target, recording, options, lock, runtime);
    });
#endif
} catch (const std::exception &error) {
    publishFailed(error.what());
}

void App::Impl::drawPublishDialog(const ui::UiActions &actions) {
#ifndef __EMSCRIPTEN__
    if (publication->busy && publish_job.poll()) {
        try {
            publish_job.take();
            publication->finished = true;
            notifications.info("Web package published to " + publication->destination);
        } catch (const std::exception &error) {
            publishFailed(error.what());
        }
    }
#endif
    if (publication->yieldsToPrompt(pending_change_.has_value() || !active_modals.empty())) {
        publication->finished = true;
    }
    if (!ui::renderPublishDialog(*publication, actions)) {
#ifdef __EMSCRIPTEN__
        platform_->clearPublishFile();
#endif
        ++publish_picker_request;
        publication.reset();
        if (pending_change_) {
            promptProjectChange();
        }
    }
}

void App::Impl::createArchiveFromScene() try {
    if (!project_ || pending_change_ || dynamic_cast<ArchiveProjectFs *>(project_.get())) {
        return;
    }
    // Snapshot the root keys before we walk/replace the project: rootConfigKey()
    // hands back a reference into the controller we are about to re-seed.
    const std::string config_key = build_controller_.rootConfigKey();
    const std::string geometry_key = build_controller_.rootGeometryKey();

    std::vector<std::string> skipped;
    bool roots_omitted = false;
    bool events_omitted = false;
    auto ws = project_->name() == "bag"
                  ? buildLooseArchive(*project_, config_key, geometry_key, &roots_omitted)
                  : buildArchiveWorkingSet(*project_, config_key, geometry_key, &skipped,
                                           &events_omitted);

    // The scene can be non-null while the build roots are empty (e.g. after
    // setProject()/setScene() before roots are re-established): the closure walk
    // then collects nothing. Bail before replacing the live project so we never
    // strand the user on an empty archive that Save would write out blank.
    if (ws.listAtPrefix("").empty()) {
        notifications.warning("Nothing to archive — no build roots for the current scene");
        return;
    }

    // Swap in a live, unbound archive seeded with the collected content, then
    // re-seed the same root keys so the identical scene rebuilds from the bundle.
    auto archive = std::make_unique<ArchiveProjectFs>(std::move(ws));
#ifndef __EMSCRIPTEN__
    if (auto *bag = dynamic_cast<NativeBagProjectFs *>(project_.get()); bag && bag->persistent()) {
        promoted_bag_ = std::move(project_);
    }
#endif
    project_ = std::move(archive);
    ++upload_target;
    project_->setLogSink(&notifications);
    projectSettingsChanged();
    active_modals.clear();
    build_controller_.setRootKeys(config_key, geometry_key);

    if (roots_omitted) {
        notifications.warning(kRootsOmittedWarning);
    }
    if (events_omitted) {
        notifications.warning("The folder's default recording was not copied. Include an event "
                              "explicitly to open it with this archive.");
    }
    if (!skipped.empty()) {
        notifications.warning("Archive bundle: " + std::to_string(skipped.size()) +
                              " file(s) could not be read and were omitted");
    }
    notifications.info("Archive bundle created — drop files to add, then Save");
} catch (const std::exception &error) {
    notifications.error(std::format("Could not create archive: {}", error.what()));
}

void App::Impl::saveActiveArchiveTo(const std::filesystem::path &path) {
#ifndef __EMSCRIPTEN__
    if (path.empty()) {
        pending_change_.reset(); // picker cancelled or unavailable
        return;
    }
    try {
        auto *archive = dynamic_cast<ArchiveProjectFs *>(project_.get());
        auto *bag = dynamic_cast<NativeBagProjectFs *>(promoted_bag_ ? promoted_bag_.get()
                                                                     : project_.get());
        if (bag && path.has_parent_path() &&
            (std::filesystem::equivalent(path.parent_path(), bag->storageDir()) ||
             (bag->persistent() &&
              std::filesystem::equivalent(path.parent_path(), bag->storageDir().parent_path())))) {
            notifications.error("Choose a save location outside the loose project storage.");
            pending_change_.reset();
            return;
        }
        bool roots_omitted = false;
        std::optional<ArchiveProjectFs> exported;
        if (!archive) {
            // A loose project can be incomplete. Export it without promoting
            // or changing the active project if the write fails.
            auto ws = buildLooseArchive(*project_, build_controller_.rootConfigKey(),
                                        build_controller_.rootGeometryKey(), &roots_omitted);
            exported.emplace(std::move(ws));
            exported->setLogSink(&notifications);
            archive = &*exported;
        }
        if (!archive->saveTo(path)) {
            pending_change_.reset();
            return;
        }
        notifications.info("Saved archive to " + path.filename().string());
        if (roots_omitted) {
            notifications.warning(kRootsOmittedWarning);
        }
        if (pending_change_) {
            // The incoming archive was read before we saved. Reopening the
            // same file must present the saved contents, never its old bytes.
            auto &next = pending_change_->replacement;
            auto *incoming = dynamic_cast<ArchiveProjectFs *>(next.get());
            std::error_code ec;
            if (incoming && incoming->isBound() &&
                std::filesystem::equivalent(incoming->path(), path, ec)) {
                next = std::make_unique<ArchiveProjectFs>(path);
                if (next->status() == ProjectFsStatus::Error) {
                    next->setLogSink(&notifications);
                    notifications.error("Could not reopen the saved archive");
                    pending_change_.reset();
                    return;
                }
            }
            finishProjectChange();
        } else if (promoted_bag_) {
            if (static_cast<NativeBagProjectFs &>(*promoted_bag_).discardSession()) {
                promoted_bag_.reset();
            } else {
                notifications.warning("Saved the archive but could not clear loose-file recovery");
            }
        }
    } catch (const std::exception &error) {
        notifications.error(std::format("Could not save archive: {}", error.what()));
        pending_change_.reset();
    }
#else
    (void)path;
#endif
}

void App::Impl::enqueueProjectDropModal(ProjectDropDecision decision,
                                        std::function<void()> on_confirm) {
    RetainedModal modal;
    modal.title = decision.title.empty() ? "Project file drop" : std::move(decision.title);
    modal.message = std::move(decision.message);
    modal.confirm_label = decision.confirm_label.empty() ? "OK" : std::move(decision.confirm_label);
    modal.cancel_label =
        decision.cancel_label.empty() ? "Cancel" : std::move(decision.cancel_label);
    modal.show_cancel = decision.kind == ProjectDropDecision::Kind::Confirm;
    modal.on_confirm = std::move(on_confirm);
    enqueueModal(std::move(modal));
}

void App::Impl::enqueueModal(RetainedModal modal) {
    if (!active_modals.empty()) {
        active_modals.back().opened = false;
    }
    modal.id = next_modal_id++;
    active_modals.push_back(std::move(modal));
}

void App::Impl::promptEventDrop() {
    RetainedModal modal;
    modal.title = "Open file";
    modal.message =
        std::format("{}\n\nOpen events privately for this session.", event_drops.name());
    modal.show_cancel = true;
    modal.on_cancel = [this]() { event_drops.cancel(); };
    modal.confirm_label = "Open events";
    modal.on_confirm = [this]() {
        if (event_session.attached()) {
            event_drops.cancel();
            notifications.info("Stop the live event before opening a file.");
            return;
        }
        undecided_json.clear();
        requested_project_key.clear();
        picker_format = "auto";
        picker_energy_scale.reset();
        event_drops.openPrivately();
    };
    if (!viewer_locked_ && project_->listingIsComplete()) {
        modal.message += "\n\nAdding the file to the project copies the entire file, including "
                         "all events, into saved and shared copies.";
        modal.first_label = std::move(modal.confirm_label);
        modal.on_first = std::move(modal.on_confirm);
        modal.confirm_label = "Add file to project";
        modal.on_confirm = [this, target = upload_target]() {
            event_drops.addToProject(target, upload_target);
        };
    }
    enqueueModal(std::move(modal));
}

void App::Impl::renderActiveModal() {
    if (active_modals.empty()) {
        if (event_drops.empty() || pending_change_ || !project_) {
            return;
        }
        promptEventDrop();
    }

    const ImGuiViewport *viewport = ImGui::GetMainViewport();
    auto &modal = active_modals.back();
    const std::string popup_id = modal.title + "###modal_" + std::to_string(modal.id);
    if (!modal.opened) {
        ImGui::OpenPopup(popup_id.c_str());
        modal.opened = true;
    }

    const float max_width = std::min(640.f, viewport->WorkSize.x * 0.85f);
    const float min_width = std::min(360.f, max_width);
    ImGui::SetNextWindowPos(viewport->GetWorkCenter(), ImGuiCond_Appearing, {0.5f, 0.5f});
    ImGui::SetNextWindowSizeConstraints({min_width, 0.f},
                                        {max_width, viewport->WorkSize.y * 0.85f});
    if (ImGui::BeginPopupModal(popup_id.c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextWrapped("%s", modal.message.c_str());
        if (!modal.event_files.empty()) {
            ImGui::TextWrapped(
                "The archive includes the following files in full. They may contain events.");
            const auto rows = std::min<std::size_t>(modal.event_files.size(), 6);
            if (ImGui::BeginChild("##saved-files",
                                  {min_width, ImGui::GetTextLineHeightWithSpacing() *
                                                  static_cast<float>(rows)})) {
                for (const auto &key : modal.event_files) {
                    ImGui::TextWrapped("%s", key.c_str());
                }
            }
            ImGui::EndChild();
        }
        ImGui::Separator();

        // Some choices have three long labels. Use another row on narrow windows.
        bool first = true;
        auto button = [&](const std::string &label, const std::function<void()> &action,
                          bool keep_open = false) {
            const auto &style = ImGui::GetStyle();
            const auto right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
            if (!first && ImGui::GetItemRectMax().x + style.ItemSpacing.x +
                                  ImGui::CalcTextSize(label.c_str()).x +
                                  2.f * style.FramePadding.x <=
                              right) {
                ImGui::SameLine();
            }
            first = false;
            if (!ImGui::Button(label.c_str())) {
                return false;
            }
            // A browser download can be cancelled. Leave the decision open
            // until the user explicitly discards or cancels.
            auto run = action;
            if (!keep_open) {
                ImGui::CloseCurrentPopup();
                active_modals.pop_back();
            }
            if (run) {
                run();
            }
            return true;
        };
        // A callback can pop or replace the modal, so stop at the first click.
        if (!(modal.on_first &&
              button(modal.first_label, modal.on_first, modal.keep_after_first)) &&
            !button(modal.confirm_label, modal.on_confirm) && modal.show_cancel) {
            button(modal.cancel_label, modal.on_cancel);
        }

        ImGui::EndPopup();
    }
}

void App::Impl::onFrame() {
    // Drain before computing idle: external commands wake an unfocused viewer.
    processCommands();
    if (event_session.animation.cycling()) {
        const double now = stm_sec(stm_now());
        const bool hidden = !window_visible || platform_->windowState().occluded;
        event_session.animation.pauseCycle(hidden, now);
        if (exporter_.active() || bench_ || quality.debug_view != DebugView::Off) {
            stopCycling();
        } else if (const auto next = event_session.cycleTarget(now)) {
            selectEvent(*next, eventScale());
        }
    }
#ifndef __EMSCRIPTEN__
    pollOpenFiles();
    pollEventLoad();
#endif
    // Native toolbar and menu actions arrive outside Sokol's input stream.
    if (auto *menu = platform_->windowState().native_menu;
        menu && menu->pending != ui::MenuCommand::None) {
        last_activity_time = stm_now();
    }
    // Resolve idle-mode once per frame: shouldThrottleIdle reads
    // event-loop state (input timestamp, focus, drag hover) that
    // doesn't change during onFrame, so a single read is fine. Used
    // by the gate below to either throttle the visible frame to a
    // heartbeat (jobs running) or skip it entirely (truly idle).
    const bool idle = shouldThrottleIdle();

    // Procedural IBL bake — debounce, dirty-track, bake, install. Runs at the
    // top of onFrame (before the swapchain pass that draws the scene) because a
    // bake pass can't be issued from inside that pass; same-frame ordering is
    // fine — sokol guarantees images written by an earlier pass are sampleable
    // in a later pass within the same frame. The GPU bake + install + toast is
    // wired into ibl_baker_ in onInit().
    ibl_settings.sky_model = quality.sky_model;
    ibl_baker_.poll(ibl_settings, std::chrono::steady_clock::now());

    constexpr double kIdleInputSeconds = 0.2;
    const bool input_recent = last_activity_time != 0 &&
                              stm_sec(stm_diff(stm_now(), last_activity_time)) < kIdleInputSeconds;
    // Trackpad pinch-zoom arrives via the platform gesture queue, not as a
    // sokol input event, so it never bumps last_activity_time. Peek the
    // queue here so an in-flight gesture keeps full rate from its very first
    // frame; consuming the events below also bumps the activity clock, which
    // carries the full rate through the brief settle tail after it ends.
    const bool pending_gesture = platform_ && platform_->hasPendingGestures();
    const bool stationary = build_controller_.buildingCut() && quality.pause_when_static &&
                            !input_recent && !dyn_scale_.interacting() && !cfg.auto_orbit &&
                            !camera_transition_.active() && !event_session.animation.playing() &&
                            !pending_gesture;

    // Drive the CPU build orchestration: the in-flight tessellation job, the
    // project walk / session, and any queued Boolean-cut rebuild. Completed
    // scenes route back to the App's GPU/scene state via the callbacks wired in
    // onInit(). The project is long-lived (drops/picks accumulate into the bag),
    // so the controller keeps polling it every frame.
    build_controller_.poll(
        project_.get(),
        BuildController::AngleCut{cfg.boolean_cut, cfg.angle_cut_start_deg, cfg.angle_cut_end_deg},
        cut_uploaded, stationary ? frame_interval_ms : 0.);

    // The build controller pumps filesystem watches. A manifest edit can
    // change event units without changing any tessellation input.
    if (project_ && !project_->listingIsComplete() &&
        project_->generation() != settings_generation_) {
        const std::string manifest[]{std::string{kProjectManifestKey}};
        if (project_->inputsChangedSince(settings_generation_, manifest)) {
            projectSettingsChanged();
        } else {
            settings_generation_ = project_->generation();
        }
    }

    // Web application mode: debounce-flush the working set to IndexedDB so edits
    // survive a reload. No-op on native and in web viewer mode.
    tickWebProjectPersistence();

    // Continuous URL steer sync (Sync-to-URL window): keep the address bar equal to
    // the current screen when enabled. No-op otherwise.
    tickUrlSync();

    // Benchmark mode takes over the frame entirely: it drives the camera/state
    // sequence and renders at full rate, bypassing the idle/UI/input path below.
    // The async polls above still run, so builds/bakes (incl. the cut rebuild the
    // sequence triggers) progress normally.
    if (bench_) {
        benchFrame();
        return;
    }

    // A failed cut can clear the last job during poll(). Give an idle host
    // one frame to receive the fallback, even if the base was already drawn.
    const bool present_fallback = cfg.connection && !scene_presented_ && scene_uploaded &&
                                  camera_framed && booleanCutStalled(booleanCutStatus());
    // Screenshot exports span several frames and must also bypass idle gates.
    const bool exporting = exporter_.active();
    // Events can arrive before the detector. Keep a single loading surface until
    // the first usable detector frame, then let the capped cut finish interactively.
    // Wait only for active work so errors and requests for missing files stay reachable.
    const bool loading_project =
        web_starting && active_modals.empty() && !pending_change_ &&
        (archive_fetch_pending ||
         (cfg.web_archive_url.empty() && cfg.published_events && eventReadPending()) ||
         (!cfg.web_archive_url.empty() && !scene_uploaded &&
          (build_controller_.inProgress() || (scene && scene_renderer.uploadError().empty()))));
    const bool keep_loop_awake = exporting || startup_screenshot_pending || present_fallback ||
                                 (ui_state.showingPresentationLoader() && !jobsRunning()) ||
                                 pending_change_.has_value() || (web_starting && !loading_project);

    // Idle gate, with a dynamic cadence based on whether there's
    // anything that wants visible progress. Two cases:
    //
    //  • Jobs in flight (bake / build / GPU upload / config walk):
    //    redraw at ~30 Hz so progress toasts and the build → render
    //    transition update smoothly. The IBL/build polls already
    //    ran above with their default per-call budget; this gate
    //    only governs the visible frame.
    //
    //  • Nothing pending: skip the visible frame entirely. On a
    //    heavy ODD scene the render pass dominates idle GPU usage
    //    on native — this gives effectively 0% GPU when the viewer
    //    is parked in the background and there's nothing to show.
    //
    // Anything that wants full rate (input, drag hover, future
    // animations) bypasses this gate via shouldThrottleIdle. Field/
    // URL/CLI keep the `pauseWhenUnfocused` name for backwards
    // compatibility even though the rule no longer keys on focus
    // alone and the cadence is now dynamic.
    // Check the last rendered frame, not the current clock. The first frame
    // past the motion deadline still has to replace the preview at full detail.
    const bool restore_detail = progressive_aa_.motionPreview() && !cfg.auto_orbit;
    if (idle && !keep_loop_awake && !restore_detail) {
        if (!jobsRunning()) {
            return;
        }
        constexpr double kIdleFrameInterval = 1.0 / 30.0; // 30 Hz
        if (stm_sec(stm_diff(stm_now(), last_time)) < kIdleFrameInterval) {
            return;
        }
    }

    // Focused idle frame-rate cap. Once nothing is actively changing, the only
    // per-frame work is the cheap composite + ImGui — the scene is cached and
    // rendered on demand — so vsync is overkill. Cap to
    // a low rate to trim idle power while keeping the UI live (and self-updating,
    // so there's no stale-frame risk). Recent input, running jobs, a pending
    // rebake, auto-orbit, a file-drag, and live toasts all bypass the cap so
    // interaction and animations stay at the full refresh rate; input bypasses
    // it on the very next vsync, so first-interaction latency is unaffected.
    // (This is the focused counterpart to the unfocused idle gate above; that
    // one skips entirely / 30 Hz when backgrounded.)
    if (quality.pause_when_static && !keep_loop_awake) {
        // Animate the Explore welcome screen at 30 Hz while focused.
        const bool animate = ui_state.chamber && !platform_window_state.prefers_reduced_motion;
        const double idle_frame_interval = animate ? 1.0 / 30.0 : 1.0 / 12.0;
        const bool drag_hover = platform_ && platform_->windowState().drag_hover.active;
        // Toasts never render in surface mode, so they must not hold full rate there
        // (nothing expires them); the host camera animation does need it.
        const bool full_rate =
            input_recent || jobsRunning() || ibl_baker_.dirty(ibl_settings) || cfg.auto_orbit ||
            drag_hover || pending_gesture || restore_detail || progressive_aa_.pending() ||
            (cfg.presentation != PresentationMode::Surface && notifications.hasActiveToasts()) ||
            camera_transition_.active() || event_session.animation.playing();
        if (!full_rate && last_time != 0 &&
            stm_sec(stm_diff(stm_now(), last_time)) < idle_frame_interval) {
            // Re-present the last full frame with a cheap blit instead of an
            // early return. sokol issues a D3D11 Present() unconditionally after
            // this callback returns, and on the flip-model swapchain a frame we
            // didn't draw scans out a stale back buffer — which reads as the perf
            // plot jumping backward. The blit keeps every present valid and still
            // skips the expensive composite + ImGui rebuild. If no cache exists
            // yet, fall through and render a full frame to populate it.
            if (presentCachedFrame()) {
                return;
            }
        }
    }

    // Opt-in 60 FPS cap. sokol drives this callback at the display's vsync
    // rate, so on a high-refresh panel (120Hz+) skip the frames that would
    // push us past 60. The slack keeps a true 60Hz vsync — which may report a
    // hair under 16.67ms from timer jitter — from being mistaken as "too
    // early" and dropped to 30. When idle this never bites: the idle gate
    // above already throttles below 60.
    if (quality.cap_fps && !keep_loop_awake) {
        constexpr double kFpsCapInterval = 1.0 / 60.0;
        constexpr double kFpsCapSlack = kFpsCapInterval * 0.1;
        if (stm_sec(stm_diff(stm_now(), last_time)) < kFpsCapInterval - kFpsCapSlack) {
            // Blit the cached frame on the dropped vsync so it still presents a
            // valid frame on D3D11 rather than a stale flip buffer (see the pause
            // gate above); fall through to a real render if there's no cache yet.
            if (presentCachedFrame()) {
                return;
            }
        }
    }

    const float prior_margin = frameMargin(1.f);
    fb_width = static_cast<uint32_t>(sapp_width());
    fb_height = static_cast<uint32_t>(sapp_height());

    if (ui_state.compact && camera_framed && frameMargin(1.f) != prior_margin) {
        // Preserve the user's zoom relative to the shorter side on rotation.
        camera.dolly(frameMargin(1.f) / prior_margin, scene_radius);
    }

    delta_seconds = stm_sec(stm_laptime(&last_time));
    frame_interval_ms = delta_seconds * 1000.0;

    // FPS window: rolling once per second so the number is readable.
    ++frame_count;
    if (fps_window_start == 0) {
        fps_window_start = last_time;
    } else {
        const double window_secs = stm_sec(stm_diff(last_time, fps_window_start));
        if (window_secs >= 1.0) {
            fps = static_cast<float>(frame_count) / static_cast<float>(window_secs);
            frame_count = 0;
            fps_window_start = last_time;
        }
    }

    // Sample the rolling timing history once per rendered frame. The submit
    // timings still hold last frame's values here (they're measured during
    // render() further down), which is harmless for a scrolling graph.
    const GpuPassTimings &gpu_times = gpu_pass_timer_.results();
    perf_history.push(delta_seconds, frame_interval_ms, encode_ms, present_ms, gpu_wait_ms,
                      scene_submit_ms, gpu_times.valid ? gpu_times.total_ms : 0.0, fps);

    platform_->beginFrameWindowSync();
    platform_window_state = platform_->windowState();
    if constexpr (platform::kIsWeb) {
        ui_state.compact = cfg.presentation == PresentationMode::Interactive &&
                           cfg.compact_ui.value_or(platform_window_state.prefers_compact_ui);
        if (!ui_state.compact) {
            ui_state.sheet_open = ui_state.controls_hidden = false;
        }
    }

    // simgui_new_frame internally calls ImGui::NewFrame after configuring
    // io display size + delta time. Don't double-call NewFrame.
    ImGui_ImplSokol_NewFrame(static_cast<int>(fb_width), static_cast<int>(fb_height), delta_seconds,
                             sapp_dpi_scale());

    platform_gesture_events = platform_->takeGestureEvents();
    if (!platform_gesture_events.empty()) {
        // A platform gesture (trackpad pinch-zoom) is a user-input-class event
        // just like a scroll, but it bypasses onEvent — bump the activity clock
        // here so the idle gate keeps full rate through the settle tail.
        last_activity_time = stm_now();
    }

    tickCameraTransition();
    updateCameraInput();
    if (content().interactive() && cfg.auto_orbit) {
        camera.orbit(glm::radians(cfg.auto_orbit_speed_deg) * static_cast<float>(delta_seconds),
                     0.f);
    }

    // Archive mode is cross-platform. An unbound archive (created from a scene,
    // not yet written) reports archive_unbound so the menu can offer "Save
    // archive as…" / "Download archive" instead of an in-place "Save archive".
    bool is_archive_mode = false;
    bool archive_dirty = false;
    bool archive_unbound = false;
    bool download_published_copy = false;
    ProjectManifest archive_manifest;
    if (auto *archive = dynamic_cast<ArchiveProjectFs *>(project_.get())) {
        archive_manifest = archive->manifest();
        is_archive_mode = true;
        archive_dirty = archive->dirty();
        archive_unbound = !archive->isBound();
        if constexpr (platform::kIsWeb) {
            download_published_copy =
                viewer_locked_ && canDownloadPublishedCopy(*archive, archive_fetch_pending);
        }
    }
    const bool can_create_archive = static_cast<bool>(scene) && !is_archive_mode;

    ui::ViewerUiContext ui_ctx{
        .cfg = cfg,
        .quality = quality,
        .quality_defaults = quality_defaults,
        .export_settings = export_settings,
        .project = project_.get(),
        .build_session = build_controller_.session(),
        .build_job = build_controller_.job(),
        // Stats reflect the renderer drawn last frame (base or cut). active_
        // renderer is updated in render(); a one-frame lag here is harmless.
        .scene_renderer = (active_renderer != nullptr) ? *active_renderer : scene_renderer,
        .camera = camera,
        .notifications = &notifications,
        .platform_window_state = platform_window_state,
        .root_config_key = build_controller_.rootConfigKey(),
        .root_geometry_key = build_controller_.rootGeometryKey(),
        .build_error = build_controller_.error(),
        .project_tree_open = &project_tree_open_,
        .fb_width = fb_width,
        .fb_height = fb_height,
        .scene_width = scene_rt.width,
        .scene_height = scene_rt.height,
        .ao_width = ao_rt.width,
        .ao_height = ao_rt.height,
        .fps = fps,
        .frame_interval_ms = frame_interval_ms,
        .render_submit_ms = render_submit_ms,
        .encode_ms = encode_ms,
        .present_ms = present_ms,
        .gpu_wait_ms = gpu_wait_ms,
        .scene_submit_ms = scene_submit_ms,
        .call_stats =
            {
                .num_apply_pipeline = render_stats.num_apply_pipeline,
                .num_apply_bindings = render_stats.num_apply_bindings,
                .num_apply_uniforms = render_stats.num_apply_uniforms,
                .num_draw = render_stats.num_draw,
                .mtl_set_render_pipeline_state =
                    render_stats.metal.pipeline.num_set_render_pipeline_state,
                .mtl_set_vertex_buffer = render_stats.metal.bindings.num_set_vertex_buffer,
                .mtl_skip_vertex_buffer =
                    render_stats.metal.bindings.num_skip_redundant_vertex_buffer,
            },
        .perf_history = &perf_history,
        .gpu_pass_times = &gpu_pass_timer_.results(),
        .is_archive_mode = is_archive_mode,
        .archive_fetch_pending = archive_fetch_pending,
        .archive_dirty = archive_dirty,
        .archive_unbound = archive_unbound,
        .can_create_archive = can_create_archive,
        .can_close_project =
            !viewer_locked_ &&
            (scene || !project_->listingIsComplete() || !project_->progress().empty() ||
             (is_archive_mode && (archive_dirty || !archive_unbound || !project_->list().empty()))),
        .has_scene = content().interactive(),
        .scene_uploaded = displayReady(),
        .build_in_progress = build_controller_.inProgress(),
        .event_read_pending = eventReadPending(),
        .export_in_progress = exporting,
        .ibl_installed = ibl_baker_.installed(),
        .hdr_supported = hdrSupported(),
        .ibl_settings = &ibl_settings,
        .events = &events,
        .archive_manifest = is_archive_mode ? &archive_manifest : nullptr,
        .published_world_scale = cfg.published_world_scale,
        .outlines = &outlines,
        .pick_mode = &pick_mode,
        .event_step = event_session.step(),
        .event_stopping = event_session.stopping(),
        .events_paused = event_session.paused(),
        .collision_playing = event_session.animation.playing(),
        .collision_auto = event_session.animation.autoplay,
        .collision_hide_unlit = event_session.animation.hide_unlit,
        .collision_cycle = event_session.animation.cycling(),
        .collision_cycle_available = canStartCycling(),
        .event_connection_error = event_session.connectionError(),
        .has_detector = static_cast<bool>(scene),
        .event_draws = event_renderer.lastFrameStats().draw_calls,
        .event_instances = event_renderer.lastFrameStats().instances,
        .geometry = geometry ? &*geometry : nullptr,
        .viewer_locked = viewer_locked_,
        .menu_blocked = quit || pending_change_ || publication || !active_modals.empty(),
    };

    using ProjectRequest = ui::UiActions::ProjectRequest;
    auto project_request = ProjectRequest::None;
    ui::UiActions ui_actions;
    ui_actions.bindProjectRequests(project_request);
    bindEventAuthoring(ui_actions, archive_manifest);
    bindPlatformActions(ui_actions);
    if (!ui_actions.export_png) {
        ui_actions.export_png = [this]() {
            exporter_.request(export_settings, quality, displayReady());
        };
    }
    ui_actions.geometry_tree = [this]() { return geometryTree(); };
    ui_actions.geometry_action = [this](GeometryAction action, std::size_t index) {
        changeGeometry(action, index);
    };
    ui_actions.reveal_placement = [this](std::uint64_t ordinal) {
        auto *tree = geometryTree();
        const auto index = tree && tree->source() ? tree->find(ordinal) : DetectorTree::none;
        if (index == DetectorTree::none) {
            notifications.info("This element is absent from the current geometry build.");
            return;
        }
        ui_state.show_geometry = ui_state.focus_geometry = true;
        changeGeometry(GeometryAction::Reveal, index);
    };
    if (const auto &step = event_session.step()) {
        ui_actions.pause_events = [this](bool pause) { event_session.pause(pause); };
        ui_actions.next_step = [step] { step->next(); };
        ui_actions.stop_step = [this, step] { event_session.stop(step); };
    }
    ui_actions.demo_events = [this]() { openEvents(requestEvents(), demoEvents()); };
    if (!archive_manifest.event_source.empty() && !cfg.published_events) {
        ui_actions.open_default_events = [this]() {
            if (const auto *archive = dynamic_cast<const ArchiveProjectFs *>(project_.get())) {
                openProjectEvent(*archive, archive->manifest());
            }
        };
    }
    ui_actions.clear_events = [this]() { clearEvents(); };
    ui_actions.frame_event = [this]() { frameEvent(); };
    ui_actions.play_collision = [this](bool play) {
        stopCycling();
        event_session.animation.play(play);
        ++scene_revision_;
    };
    ui_actions.auto_collision = [this](bool enabled) {
        event_session.animation.autoplay = enabled;
    };
    ui_actions.hide_unlit = [this](bool hide) {
        event_session.animation.hide_unlit = hide;
        ++scene_revision_;
    };
    ui_actions.cycle_events = [this](bool enabled) {
        if (!enabled) {
            stopCycling();
        } else if (canStartCycling()) {
            event_session.animation.cycle();
        }
    };
    const auto rebuild_event = [this](const EventDisplayOptions &options) {
        try {
            // Reuse the resident snapshot even during a pending seek or live step.
            event_session.rebuild(options,
                                  [this](const auto &data) { event_renderer.upload(data); });
            if (cfg.connection) {
                cfg.connection->setEventOptions(options);
            }
            ++scene_revision_;
        } catch (const std::exception &error) {
            notifications.error(error.what());
        }
    };
    ui_actions.event_paths_changed = [this, rebuild_event](float field, bool all_states) {
        auto options = eventOptions(eventScale());
        options.field_z = field;
        options.all_states = all_states;
        rebuild_event(options);
    };
    ui_actions.event_calo_changed = [this, rebuild_event](const CaloStyle &calo) {
        auto options = eventOptions(eventScale());
        options.calo = calo;
        rebuild_event(options);
    };
    ui_actions.event_style_changed = [this]() { ++scene_revision_; };
    ui_actions.event_visibility_changed = [this]() {
        events.clearHiddenSelection();
        outlines_dirty = true;
        ++scene_revision_;
    };
    ui_actions.clear_event_selection = [this]() {
        events.select(std::nullopt);
        outlines_dirty = true;
        ++scene_revision_;
    };
    ui_actions.select_event = [this](std::size_t index, float scale) {
        if (index != events.index || (events.loading_index && scale == eventScale())) {
            stopCycling();
        }
        selectEvent(index, scale);
    };
    ui_actions.select_event_row = [this](std::size_t layer, std::size_t row, std::size_t state) {
        stopCycling();
        changeGeometry(GeometryAction::Clear, 0);
        ui_state.show_events = ui_state.focus_events = true;
        events.select(EventSelection{layer, row});
        events.selectState(state);
        outlines_dirty = true;
        ++scene_revision_;
    };
    ui_actions.pick_events = [this](std::string_view format, std::optional<double> scale) {
        undecided_json = {};
        picker_format = format;
        picker_energy_scale = scale;
        // Only a confirmed file choice supersedes an in-flight seek.
        platform_->openEventPicker();
    };
    if (!undecided_json.empty() && !ui_actions.cancel_event_load) {
        ui_actions.resolve_format = [this](std::string_view format, std::optional<double> scale) {
            if (format.empty()) {
                undecided_json = {};
            } else if (!undecided_json.empty()) {
                readEvents(requestEvents(), undecided_json, format, scale, requested_project_key);
            }
        };
    }
    ui_actions.open_events = [this](std::string_view key, std::string_view format,
                                    std::optional<double> scale) {
        if (event_session.attached()) {
            notifications.info("Stop the live event before opening a file.");
            return;
        }
        try {
            undecided_json = {};
            const auto resolved = project_->resolve(key);
            if (resolved.status != ResolveStatus::Ready) {
                notifications.error("Could not read " + std::string(key));
                return;
            }
            auto bytes = resolved.file.bytes.span();
            readEvents(requestEvents(),
                       {reinterpret_cast<const char *>(bytes.data()), bytes.size()}, format, scale,
                       std::string{key});
        } catch (const std::exception &error) {
            notifications.error(error.what());
        }
    };
    ui_actions.sync_browser_url = [this]() { syncBrowserUrl(); };
    ui_actions.open_url = [this](const std::string &url) { platform_->openUrl(url); };
    ui_actions.rebake_ibl = [this]() { ibl_baker_.requestRebake(); };
    ui_actions.request_scene_rebuild = [this]() { build_controller_.requestCutRebuild(); };
    ui_actions.reset_render_quality = [this]() {
        const bool had_override = quality.background_override.has_value();
        quality = quality_defaults;
        if (had_override) {
            // Keep the reset sky explicit when sharing a project with a solid backdrop.
            quality.background_override = quality.background;
        }
    };
    ui_actions.set_background = [this](const BackgroundSpec &background) {
        // An explicit choice also applies to subsequent events in this project.
        quality.background = background;
        quality.background_override = background;
        events.dark_background = false;
    };
    ui_actions.open_file_picker = [this]() { platform_->openFilePicker(); };
    ui_actions.open_folder_picker = [this]() { platform_->openFolderPicker(); };
    ui_actions.open_archive = [this]() { platform_->openArchivePicker(); };
    ui_actions.save_archive = [this]() {
        auto *archive = dynamic_cast<ArchiveProjectFs *>(project_.get());
        if (archive == nullptr) {
            return;
        }
        auto save = [this, archive, generation = archive->generation()] {
            if (project_.get() != archive || archive->generation() != generation ||
                pending_change_) {
                notifications.warning("The project changed. Review the files and save again.");
                return;
            }
#ifdef __EMSCRIPTEN__
            try {
                platform_->downloadArchive("project.nhproj", archive->serialize());
            } catch (const std::exception &error) {
                notifications.error(std::format("Could not download archive: {}", error.what()));
            }
#else
            if (!archive->isBound()) {
                platform_->saveArchivePicker();
            } else if (archive->save()) {
                notifications.info("Archive saved");
            }
#endif
        };
        RetainedModal modal;
        modal.event_files = archiveEventFiles(*archive);
        const auto units_notice = publicationUnitsNotice(archive->manifest());
        if (modal.event_files.empty() && units_notice.empty()) {
            save();
            return;
        }
        modal.title = platform::kIsWeb ? "Download archive?" : "Save archive?";
        modal.message = "All project files travel with the archive. Private overlays stay local.";
        modal.message += units_notice;
        modal.confirm_label = platform::kIsWeb ? "Download" : "Save";
        modal.show_cancel = true;
        modal.on_confirm = std::move(save);
        enqueueModal(std::move(modal));
    };
    // An empty native bag can publish a recording on its own. Loose detector
    // files or a watched directory need Create archive from scene first.
    const bool can_publish =
        !viewer_locked_ && !archive_fetch_pending &&
        (is_archive_mode || (!scene && project_->listingIsComplete() && project_->list().empty()));
    // The browser serializes a snapshot into a new ZIP. This grants no project
    // editing, save-in-place or replacement actions to the published viewer.
    if (can_publish || download_published_copy) {
        ui_actions.begin_publish = [this]() { beginPublish(); };
    }
    ui_actions.publish_package = [this]() { publishPackage(); };
    if (webAppModeProject() && web_persistence_.canReplaceSavedCopy()) {
        ui_actions.replace_saved_copy = [this]() {
            RetainedModal modal;
            modal.title = "Replace saved copy?";
            modal.message = "This browser could not restore the saved project. Replace it with "
                            "the open project and resume autosave? An empty project deletes the "
                            "saved copy. This cannot be undone.";
            modal.confirm_label = "Replace saved copy";
            modal.show_cancel = true;
            modal.on_confirm = [this]() {
                if (webAppModeProject() && web_persistence_.confirmReplacement()) {
                    flushWebProjectPersistence();
                }
            };
            enqueueModal(std::move(modal));
        };
    }
    ui_actions.frame_scene = [this]() {
        if (!scene || !events.show_detector) {
            frameEvent();
            return;
        }
        glm::vec3 bmin{0.f}, bmax{0.f};
        if (scene_renderer.worldBounds(bmin, bmax)) {
            scene_radius = camera.frameBounds(bmin, bmax, frameMargin(1.2f));
        }
    };
    ui_actions.rescan_project = [this]() {
        if (project_) {
            project_->rescan();
            build_controller_.clearError();
            notifications.info("Project rescan requested");
        }
    };
    ui_actions.select_config_key = [this](std::string key) {
        build_controller_.setRootConfigKey(std::move(key));
        persistViewerConfigState(true); // eager localStorage write; survives reload
    };
    ui_actions.select_geometry_key = [this](std::string key) {
        build_controller_.setRootGeometryKey(std::move(key));
        persistViewerConfigState(true);
    };
    ui_actions.remove_key = [this](std::string key) { removeProjectKey(key); };
    ui_actions.move_key = [this](std::string from_key, std::string dest_dir_key) {
        moveProjectKey(from_key, dest_dir_key);
    };

    if (loading_project || cfg.presentation == PresentationMode::Surface) {
        // Surface mode draws the scene only: no dockspace, panels, menu bar, drop
        // overlay, modals or toasts. The ImGui frame still runs (empty, like
        // bench mode) so render()'s ImGui draw has valid data, and with no
        // windows io.WantCaptureMouse stays false so camera input reaches
        // updateCameraInput unchanged.
    } else {
        ui::renderViewerUi(ui_state, ui_ctx, ui_actions);
        // No panel can read ui_ctx after this point. Keep the existing save
        // prompt and publishing coordination when a close is requested.
        if (project_request == ProjectRequest::Close) {
            requestProjectChange(ProjectChange::Close);
        } else if (project_request == ProjectRequest::CreateArchive) {
            createArchiveFromScene();
        }
        if (publication) {
            drawPublishDialog(ui_actions);
        } else {
            renderActiveModal();
        }
        notifications.render(ui_state.compact || ui_state.mode == ui::DesktopMode::Kiosk,
                             ui_state.showingPresentationLoader());
    }

    // Headless screenshot: once the scene is loaded, uploaded, lit and framed,
    // fire the one-shot export (which quits when the file is written).
    //
    // When a Boolean cut is enabled the base (uncut) scene lands first and the
    // cut bake follows asynchronously (see BuildController: base build is always
    // wedge=nullopt, then a pending cut rebuild re-tessellates the wedge). In
    // that interim the app draws the uncut base with the live *shader* discard —
    // which exposes raw interior faces and is not the intended capped cut view.
    // Gate the export on the cut bake being resident and matching the committed
    // angle so headless renders capture the finished Boolean-cut scene, not the
    // interim preview. (No-op when boolean_cut is off — nothing to wait for.)
    const bool cut_settled = content().eventOnly() || booleanCutSettled(booleanCutStatus());

    // A headless screenshot has no UI to surface a stuck build: without this
    // check, a missing/unresolvable config or geometry key (or a project/build
    // failure) would leave startup_screenshot_pending true forever and the
    // process would hang instead of ever producing the PNG. Fail loudly and
    // exit non-zero the moment any of those terminal error states appears.
    if (startup_screenshot_pending) {
        std::string fatal;
        if (!scene_renderer.uploadError().empty()) {
            fatal = scene_renderer.uploadError();
        } else if (!cut_renderer.uploadError().empty()) {
            fatal = cut_renderer.uploadError();
        } else if (project_ && project_->status() == ProjectFsStatus::Error) {
            fatal = "failed to load input project/geometry file";
        } else if (build_controller_.session().phase() == BuildPhase::Error) {
            fatal = "failed to resolve or parse the config/geometry";
        } else if (build_controller_.session().phase() == BuildPhase::WaitingForUser) {
            std::string missing_keys;
            for (const auto &key : build_controller_.session().missing()) {
                if (!missing_keys.empty()) {
                    missing_keys += ", ";
                }
                missing_keys += key;
            }
            fatal = std::format("missing required config/geometry: {}", missing_keys);
        } else if (!build_controller_.error().empty()) {
            fatal = build_controller_.error();
        }
        if (!fatal.empty()) {
            std::println(stderr, "viewer: --screenshot failed: {}", fatal);
            std::exit(1);
        }
    }

    if (startup_screenshot_pending && !exporter_.active() && displayReady() &&
        ibl_baker_.installed() && camera_framed && !build_controller_.inProgress() && cut_settled) {
        startup_screenshot_pending = false;
        exporter_.request(startup_screenshot_settings, quality, displayReady(),
                          startup_screenshot_path, /*quit_when_done=*/true);
    }

    // Set up any export-frame state (target allocation, dims/quality override
    // flags) before render() reads it; advance the export state machine after.
    exporter_.preRender();

    render(cfg.presentation != PresentationMode::Surface && (loading_project || ui_state.chamber));
    if (web_starting && !loading_project) {
        web_starting = false;
        platform::webStartupStatus("");
    }

    exporter_.postRender();

    publishPresentedFrame();

    // Drain any pending native picker modal. ImGui frame is ended,
    // sokol pass is committed; if NFD spawns a nested run loop and
    // re-enters frame_cb, it'll hit a clean self-contained frame
    // instead of overlapping with one already in progress. Web's
    // pickers dispatch inline at click-time, so this is a no-op
    // there — both platforms are reached through the same call.
    platform_->drainPickers();

    savePersistentState(false);
}

void App::Impl::onCleanup() {
    if (cfg.stop_event_server) {
        cfg.stop_event_server();
    }
    savePersistentState(true);
    event_session.clear();
    composite.release();
    blit_pass_.release();
    present_cache_.destroy();
    aa_history_.destroy();
    ao_denoise_pass.release();
    ao_pass.release();
    ao_rt.destroy();
    ao_rt_raw.destroy();
    exporter_.destroyTargets();
    bench_grab_rt_.destroy();
    bench_readback_.reset();
    scene_rt.destroy();
    display_rt.destroy();
    xray_rt.destroy();
    event_renderer.release();
    outline_renderer.release();
    geometry_outline.release();
    scene_renderer.release();
    cut_renderer.release();
    // simgui_shutdown destroys the ImGui context — don't call
    // ImGui::DestroyContext separately (double-free crash on macOS quit).
    ImGui_ImplSokol_Shutdown();
    sg_shutdown();
}

#ifndef __EMSCRIPTEN__
void App::startEventFile(std::optional<double> energy_scale) {
    auto &app = *impl_;
    const auto request = app.requestEvents();
    app.ui_state.show_events = app.ui_state.focus_events = true;
    app.event_load.start({.request = request,
                          .input = std::filesystem::path{app.cfg.event_file},
                          .options = app.eventOptions(app.configuredEventScale()),
                          .index = app.cfg.event_index,
                          .format = app.cfg.event_format,
                          .energy_scale = energy_scale,
                          .key = app.cfg.event_key});
}

void App::onEventPath(const std::filesystem::path &path) {
    if (impl_->event_session.attached()) {
        impl_->notifications.info("Stop the live event before opening a file.");
        return;
    }
    impl_->requested_project_key.clear();
    impl_->event_load.start({.request = impl_->requestEvents(),
                             .input = path,
                             .options = impl_->eventOptions(impl_->configuredEventScale()),
                             .format = impl_->picker_format,
                             .energy_scale = impl_->picker_energy_scale});
}

void App::onEventPickerError(std::string message) {
    impl_->notifications.error(std::move(message));
}
#endif

void App::onEventFile(std::uint32_t request_id, std::span<const std::byte> bytes) {
    impl_->readEvents(request_id, {reinterpret_cast<const char *>(bytes.data()), bytes.size()},
                      impl_->picker_format, impl_->picker_energy_scale);
}

void App::onEventFileError(std::uint32_t request_id, std::string message) {
    if (impl_->event_session.current(request_id)) {
        if (impl_->initialized) {
            impl_->last_activity_time = stm_now();
        }
        impl_->events.loading_index.reset();
        impl_->pending_recording.reset();
        impl_->browser_file_pending = false;
        impl_->reading_publication = false;
        impl_->stopCycling();
        impl_->notifications.error(message);
    }
}

std::uint32_t App::beginBrowserEvents(bool published) {
    const auto request = impl_->requestEvents();
    impl_->browser_file_pending = true;
    impl_->reading_publication = published;
    return request;
}

void App::onEventIndex(std::uint32_t request, std::shared_ptr<const BrowserRecording> recording,
                       std::string_view key, std::optional<std::size_t> ordinal) {
    if (!impl_->event_session.current(request)) {
        return;
    }
    EventSource source;
    source.browser = recording;
    impl_->fetchRecord(std::move(recording), source.find(key, ordinal));
}

void App::onPublishedEvent(std::uint32_t request, std::span<const std::byte> bytes,
                           std::string_view key, std::optional<std::size_t> ordinal, bool indexed,
                           bool published, bool worker_decoded) {
    auto &app = *impl_;
    if (!app.event_session.current(request)) {
        return;
    }
    app.browser_file_pending = false;
    app.reading_publication = false;
    EventSource source;
    if (indexed) {
        app.events.loading_index.reset();
        source.browser = std::move(app.pending_recording);
        if (!source.browser) {
            return;
        }
        source.ordinal = app.pending_ordinal;
    }
    if (worker_decoded) {
        // Only the dedicated worker supplies verified NHF2 bytes. Row expansion,
        // scene limits and semantic validation run once in the viewer's heap.
        auto remaining = nodehammer::detail::sceneBudget;
        auto scene = nodehammer::detail::materializeEvent(bytes, remaining);
        if (indexed) {
            nodehammer::detail::verifyEventIdentity(source.browser->index.at(source.ordinal),
                                                    scene);
        }
        source.events.push_back(std::move(scene));
    } else if (indexed) {
        source.events.push_back(
            decodeIndexedEvent(source.browser->index.at(source.ordinal), bytes));
    } else {
        const std::string_view input{reinterpret_cast<const char *>(bytes.data()), bytes.size()};
        const bool raw = input.starts_with("NHE1");
        source = loadEvents(input, raw ? "nhe" : app.cfg.event_format,
                            raw || app.cfg.event_energy_scale == 1.0
                                ? std::nullopt
                                : std::optional{app.cfg.event_energy_scale});
    }
    source.published = published;
    const auto selected = indexed ? source.ordinal : source.find(key, ordinal);
    app.openEvents(request, std::move(source), selected);
}

void App::setEvents(EventSource source) {
    const auto &cfg = impl_->cfg;
    const auto index = source.find(cfg.event_key, cfg.event_index);
    auto &session = impl_->event_session;
    // The GPU starts in onInit(), after the initial event has been prepared.
    session.open(session.request(), std::move(source), index,
                 impl_->eventOptions(impl_->configuredEventScale()), [](const auto &) {});
    impl_->ui_state.show_events = impl_->ui_state.focus_events = true;
}

void App::setScene(std::shared_ptr<const ir::render::Scene> scene) {
    impl_->resetGeometry();
    impl_->scene = std::move(scene);
    impl_->scene_uploaded = false;
    impl_->camera_framed = false;
    impl_->scene_presented_ = false;
}

void App::requestScreenshot(std::string path, PngExportSettings settings) {
    impl_->startup_screenshot_pending = true;
    impl_->startup_screenshot_session_ = true;
    impl_->startup_screenshot_path = std::move(path);
    impl_->startup_screenshot_settings = settings;
}

void App::requestBench(std::string json_out_path, std::string scene_label, float render_scale) {
    impl_->bench_pending_ = true;
    impl_->bench_json_path_ = std::move(json_out_path);
    impl_->bench_scene_label_ = std::move(scene_label);
    impl_->bench_render_scale_ = render_scale;
    // vsync feeds swap_interval, which run() reads before onInit — so it must be
    // forced here, before run(). The rest of the determinism knobs are asserted
    // in benchInit() (after persisted state loads and could clobber them).
    impl_->cfg.vsync = false;
}

void App::setProject(std::unique_ptr<ProjectFs> project) {
    impl_->requestProjectChange(ProjectChange::Replace, std::move(project));
}

#ifdef __EMSCRIPTEN__
std::unique_ptr<ProjectFs> App::Impl::emptyProject() { return platform::makeEmptyBag(); }

void App::Impl::bindPlatformActions(ui::UiActions &actions) {
    actions.pick_publish_path = [this](ui::PublishPath) {
        platform_->choosePublishFile(++publish_picker_request);
    };
}
#else
std::unique_ptr<ProjectFs> App::Impl::emptyProject() {
    if (auto bag = NativeBagProjectFs::openSession(recovery_slot_, /*restore=*/false)) {
        return bag;
    }
    notifications.warning("Loose files are temporary. Save an archive before quitting.");
    return platform::makeEmptyBag();
}

void App::Impl::startDesktopProject() {
    // Finder delivers launch documents before the first frame. Only a plain
    // launch may resume a saved session. An explicit archive owns its own files.
    if (open_requests_.empty()) {
        if (App::instance()->restoreNativeProject()) {
            return;
        }
    } else {
        recovery_slot_ = platform::nativeRecoverySlot();
        if (desktop_launch_.deferForArchive(open_requests_.front(), upload_target)) {
            return;
        }
    }
    installProject(emptyProject(), false);
}

void App::Impl::pollOpenFiles() {
    // Keep each Open event together. Never interrupt a Save/Discard/Cancel
    // decision, even if another event arrives during a nested AppKit run loop.
    if (open_requests_.empty() || pending_change_ || !active_modals.empty() || quit) {
        return;
    }
    auto files = std::move(open_requests_.front());
    open_requests_.pop_front();
    last_activity_time = stm_now();
    try {
        platform::openNativeFiles(*App::instance(), files);
    } catch (const std::exception &error) {
        notifications.error(std::format("Could not open files: {}", error.what()));
    }
    if (desktop_launch_.needsEmptyProject(upload_target)) {
        installProject(emptyProject(), false);
    }
}

void App::Impl::bindPlatformActions(ui::UiActions &actions) {
    if (event_load.pending() && !events.loading_index) {
        actions.cancel_event_load = [this]() {
            requestEvents();
            undecided_json.clear();
        };
    }
    if (cfg.desktop_app) {
        actions.export_png = [this]() {
            platform_->pickPngPath(
                makeScreenshotFilename(), [this](std::string path, std::string error) {
                    if (path.empty()) {
                        notifications.error(error);
                        return;
                    }
                    exporter_.request(export_settings, quality, displayReady(), std::move(path));
                });
        };
    }
#ifdef NH_VIEWER_NATIVE_DIALOG
    actions.pick_publish_path = [this](ui::PublishPath field) {
        const auto request = ++publish_picker_request;
        platform_->pickPublishPath(
            field != ui::PublishPath::Recording,
            [this, field, request](std::filesystem::path path) {
                if (!publication || publication->busy || request != publish_picker_request) {
                    return;
                }
                auto &draft = *publication;
                auto &dest = field == ui::PublishPath::Recording ? draft.recording
                             : field == ui::PublishPath::Runtime ? draft.runtime
                                                                 : draft.destination;
                const auto text = path.u8string();
                dest.assign(text.begin(), text.end());
                if (field == ui::PublishPath::Recording) {
                    draft.recordingChanged();
                }
                draft.error.clear();
            });
    };
#endif
}

void App::queueOpenFiles(std::vector<std::filesystem::path> files) {
    if (!files.empty()) {
        impl_->open_requests_.push_back(std::move(files));
    }
}

void App::addProjectPaths(std::span<std::filesystem::path> paths) {
    if (!orderProjectDrop(paths)) {
        onEventPickerError("Open one project archive at a time.");
        return;
    }
    if (!paths.empty() && isProjectArchive(paths.front().filename().string())) {
        auto archive = std::make_unique<ArchiveProjectFs>(paths.front());
        if (paths.size() == 1) {
            setProject(std::move(archive));
            return;
        }
        // A cancelled replacement or failed save drops the companions with it.
        std::vector<std::filesystem::path> companions(paths.begin() + 1, paths.end());
        impl_->requestProjectChange(ProjectChange::Replace, std::move(archive), false,
                                    [this, files = std::move(companions)]() mutable {
                                        impl_->open_requests_.push_front(std::move(files));
                                    });
        return;
    }
    for (const auto &path : paths) {
        const auto filename = path.filename().string();
        if (possibleEventFile(filename)) {
            offerEventFile(
                filename, [this, path]() { onEventPath(path); },
                [this, path](std::uint32_t) { impl_->addProjectPath(path); });
        } else {
            impl_->addProjectPath(path);
        }
    }
}

bool App::restoreNativeProject() {
    impl_->recovery_slot_ = platform::nativeRecoverySlot();
    std::string warning;
    auto bag = NativeBagProjectFs::openSession(impl_->recovery_slot_, /*restore=*/true, &warning);
    if (!bag) {
        if (!warning.empty()) {
            impl_->notifications.warning(std::move(warning));
        }
        return false;
    }
    const auto roots = bag->roots();
    setProject(std::move(bag));
    if (!roots.config_key.empty() && !roots.geometry_key.empty()) {
        setRootKeys(roots.config_key, roots.geometry_key);
    }
    impl_->notifications.info("Restored loose files");
    return true;
}
#endif

void App::setRootKeys(std::string config_key, std::string geometry_key) {
    impl_->build_controller_.setRootKeys(std::move(config_key), std::move(geometry_key));
}

ProjectFs *App::project() const noexcept { return impl_->project_.get(); }

void App::offerEventFile(std::string_view filename, std::function<void()> open_private,
                         std::function<void(std::uint32_t)> add) {
    impl_->event_drops.offer({std::string{filename}, std::move(open_private), std::move(add)});
}

void App::addApprovedEventFile(std::uint32_t project_id, std::string_view filename,
                               std::span<const std::byte> bytes) {
    if (impl_->upload_target != project_id) {
        impl_->notifications.warning("The project changed. Add the file again.");
    } else if (bytes.empty()) {
        impl_->notifications.error("Cannot read the event file into memory. Try Open events.");
    } else {
        impl_->addProjectBytes(std::string{filename}, bytes);
    }
}

void App::addProjectBytes(const std::string &filename, std::span<const std::byte> bytes) {
    // Fallback for hosts that provide upload bytes without a browser File.
    if (possibleEventFile(filename)) {
        auto copy = std::make_shared<std::vector<std::byte>>(bytes.begin(), bytes.end());
        offerEventFile(
            filename, [this, copy]() { onEventFile(beginBrowserEvents(false), *copy); },
            [this, filename, copy](std::uint32_t target) {
                addApprovedEventFile(target, filename, *copy);
            });
        return;
    }
    impl_->addProjectBytes(filename, bytes);
}

void App::openArchiveFromBytes(std::span<const std::byte> bytes) {
    impl_->openArchiveFromBytes(bytes);
}

void App::openArchiveRemote(std::span<const std::byte> bytes, bool locked) {
    impl_->openArchiveRemote(bytes, locked);
}

void App::onArchiveFetchError(int status) {
    if (impl_->archive_fetch_pending) {
        impl_->reportArchiveError(std::format("Failed to fetch viewer project (HTTP {})", status));
    }
}

#ifdef __EMSCRIPTEN__
bool App::onPublishFile(std::uint32_t request, std::string_view name, std::string_view error) {
    auto &draft = impl_->publication;
    if (!draft || draft->busy || request != impl_->publish_picker_request) {
        return false;
    }
    draft->recording = error.empty() ? name : std::string_view{};
    draft->recordingChanged();
    draft->error = error;
    return true;
}

void App::addPackageFile(const std::string &name, std::span<const std::byte> bytes) try {
    if (impl_->web_package) {
        impl_->web_package->add(name, bytes);
    }
} catch (const std::exception &error) {
    impl_->publishFailed(error.what());
}

void App::finalizePackage(std::string_view error) try {
    if (!impl_->web_package) {
        return;
    }
    if (!error.empty()) {
        impl_->publishFailed(error);
        return;
    }
    auto zip = impl_->web_package->finish();
    impl_->web_package.reset();
    impl_->platform_->downloadArchive("nodehammer-package.zip", zip);
    impl_->publication->finished = true;
    impl_->notifications.info("Package download started. Unzip it onto any static host.");
} catch (const std::exception &e) {
    impl_->publishFailed(e.what());
}
#endif

void App::onProjectBlobLoaded(std::span<const std::byte> bytes, bool success) {
    impl_->onProjectBlobLoaded(bytes, success);
}

void App::onProjectBlobSaved(std::uint32_t request, bool success) {
    impl_->onProjectBlobSaved(request, success);
}

bool App::flushWebProjectPersistence() {
    if (!platform::kIsWeb || !impl_->project_ || impl_->viewer_locked_ ||
        impl_->cfg.presentation == PresentationMode::Surface) {
        return false;
    }
    impl_->flushWebProjectPersistence();
    return webProjectNeedsWarning(*impl_->project_,
                                  impl_->webAppModeProject() ? &impl_->web_persistence_ : nullptr);
}

void App::restoreWebProjectFromIdb() { impl_->restoreWebProjectFromIdb(); }

void App::createArchiveFromScene() { impl_->createArchiveFromScene(); }

void App::setCameraPose(const Camera &camera, bool animate) {
    impl_->setCameraPose(camera, animate);
}

#ifndef __EMSCRIPTEN__
void App::saveActiveArchiveTo(const std::filesystem::path &path, std::string_view error) {
    if (!error.empty()) {
        impl_->notifications.error(std::format("Could not save archive: {}", error));
    }
    impl_->saveActiveArchiveTo(path);
}
#endif

void App::savePersistentState() { impl_->savePersistentState(true); }

namespace {
// Function-local-static slot that owns the singleton App. `App::Handle`
// constructs into the slot; on native its dtor resets the slot, on web
// it leaves the App in place so sokol's frame callbacks (which fire from
// the JS event queue after main returns) keep dispatching against a live
// instance. Either way the static unique_ptr's own destructor runs at
// program exit and is the eventual teardown.
std::unique_ptr<App> &slot() {
    static std::unique_ptr<App> p;
    return p;
}
} // namespace

App *App::instance() { return slot().get(); }

App::App(PrivateTag /*tag*/, Config cfg) : impl_(std::make_unique<Impl>(std::move(cfg))) {
    // Construct Platform after the App body is in place so it can
    // hold a back-reference to *this. The Platform pImpl is defined
    // per-TU (platform_macos.mm / platform_native_default.cpp / platform_web.cpp); whichever TU
    // is linked into this executable supplies the matching ctor.
    impl_->platform_ = std::make_unique<platform::Platform>(*this);
}

App::~App() = default;

App::Handle::Handle(Config cfg) {
    if (slot()) {
        throw std::logic_error("App::Handle constructed while another is alive");
    }
    slot() = std::make_unique<App>(App::PrivateTag{}, std::move(cfg));
}

App::Handle::~Handle() {
    if constexpr (!platform::kIsWeb) {
        slot().reset();
    }
    // Web: leave the App alive in the slot. The static unique_ptr's own
    // dtor (program exit) is the eventual teardown — necessary because
    // sapp_run returned immediately after registering the main loop and
    // sokol will keep firing frame callbacks against impl_ from the JS
    // event queue.
}

App *App::Handle::operator->() const noexcept { return slot().get(); }
App &App::Handle::operator*() const noexcept { return *slot(); }

int App::run() {
#ifndef __EMSCRIPTEN__
    // Report explicit CLI errors here because the macOS event loop never
    // returns to its caller. A broken optional example leaves the detector usable.
    if (auto result = impl_->event_load.wait()) {
        if (result->error) {
            try {
                std::rethrow_exception(result->error);
            } catch (const std::exception &error) {
                if (result->request != impl_->project_event_request ||
                    !impl_->cfg.event_key.empty() || impl_->cfg.event_index ||
                    impl_->startup_screenshot_pending || impl_->bench_pending_) {
                    throw;
                }
                impl_->notifications.error(
                    std::format("Cannot open project event: {}", error.what()));
            }
        } else {
            impl_->event_session.open(
                result->request, std::move(result->source), result->index, result->options,
                [](const auto &) {}, std::move(result->data));
        }
    }
#endif
    sapp_desc desc{};
    desc.user_data = impl_.get();
    desc.init_userdata_cb = &Impl::initCb;
    desc.frame_userdata_cb = &Impl::frameCb;
    desc.event_userdata_cb = &Impl::eventCb;
    desc.cleanup_userdata_cb = &Impl::cleanupCb;
    desc.width = static_cast<int>(impl_->cfg.width);
    desc.height = static_cast<int>(impl_->cfg.height);
    desc.window_title = impl_->cfg.title.c_str();
    desc.high_dpi = true;
    desc.swap_interval = impl_->cfg.vsync ? 1 : 0;
    // Default canvas selector for emscripten: matches the <canvas id="canvas">
    // in web/index.html.
    desc.html5.canvas_selector = "#canvas";
    desc.logger.func = slog_func;
    // Enable drag-and-drop file events. The buffer size needs to be at
    // least the longest path we'd ever see; 1 KiB is safe for typical
    // scene+config drops.
    desc.enable_dragndrop = true;
    desc.max_dropped_files = 8;
    desc.max_dropped_file_path_length = 1024;
    impl_->window_customization.use_native_menu =
        impl_->cfg.presentation == PresentationMode::Interactive &&
        !impl_->startup_screenshot_pending && !impl_->bench_pending_;
    impl_->platform_->configureWindowDesc(desc, impl_->cfg, impl_->window_customization);
#if defined(SOKOL_METAL)
    if (impl_->startup_screenshot_pending) {
        platform::watchScreenshotFrames();
    }
#endif
    // sapp_run on emscripten registers the main loop and returns (older
    // sokol versions did a stack-unwind, current ones don't). The Impl
    // outlives the unwind anyway because App lives in the static slot()
    // and impl_ is its member — both heap-resident, both survive stack
    // unwinding. Don't release impl_ here: doing so leaves
    // App::project() / App::setProject() (which dereference impl_)
    // pointing at a null unique_ptr, which silently returns 0 on web.
    sapp_run(&desc);
    return impl_->event_render_failed ? 1 : 0;
}

} // namespace nodehammer::viewer
