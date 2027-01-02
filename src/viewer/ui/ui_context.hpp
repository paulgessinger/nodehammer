#pragma once

#include "../gpu_pass_timer.hpp"
#include "cloud_chamber.hpp"

#include <viewer/config.hpp>
#include <viewer/platform.hpp>
#include <viewer/png_export.hpp>
#include <viewer/render_quality.hpp>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>

namespace nodehammer::viewer {

class BuildSession;
class ProjectFs;
class SceneBuildJob;
class SceneRenderer;
struct Camera;
struct IblSettings;
struct EventView;
struct ProjectManifest;
struct CaloStyle;
class EventStep;
class DetectorTree;
class EventOutlines;
enum class GeometryAction;
enum class PickMode;

namespace ui {

class Notifications;
struct PerfHistory;
enum class PublishPath;

// Desktop chrome is independent of both the archive lock and the mobile overlay.
// Choose it once, before the asynchronous publication fetch, so a late result
// never closes panels the user has already opened.
enum class DesktopMode { Kiosk, Basic, Advanced };
enum class ExploreTab { Project, Events, Detector };

inline DesktopMode initialDesktopMode(const Config &cfg) {
    const bool published = !cfg.web_archive_url.empty() || cfg.published_events;
    return (published || cfg.start_in_present) && !cfg.live_events ? DesktopMode::Kiosk
                                                                   : DesktopMode::Basic;
}

struct TreeStyle {
    int height{22};
    int indent{16};
    bool guides{true};
    bool eyes_right{true};
};

struct UiState {
    DesktopMode mode{DesktopMode::Basic};
    ExploreTab tab{ExploreTab::Project};
    double last_activity{-1.};
    DesktopMode previous_mode{DesktopMode::Basic};
    std::optional<CloudChamber> chamber;
    int droplet_sprite{-1};
    bool show_project{true};
    bool focus_project{};
    bool show_status{false};
    bool show_view{true};
    bool focus_view{};
    bool show_debug{false};
    bool show_events{true};
    bool focus_events{false};
    bool show_geometry{true};
    bool focus_geometry{};
    char geometry_search[128]{};
    TreeStyle tree_style;
    bool inspect_event{};
    bool focus_selection{};
    bool reset_selection_layout{};
    bool dockspace_built{false};

    // Transient controls. Leave the user's desktop panel configuration intact.
    bool compact{};
    bool sheet_open{};
    bool controls_hidden{};

    // Sync-to-URL window (web): which steer to write to the address bar and
    // whether to do it continuously. Persisted with the viewer config state.
    bool show_sync{false};
    bool url_sync_continuous{false};
    bool url_sync_camera{true};
    bool url_sync_view{true};

    // Only Present draws its own progress bar over the chamber.
    [[nodiscard]] bool showingPresentationLoader() const {
        return mode == DesktopMode::Kiosk && chamber.has_value();
    }

    void setMode(DesktopMode next) {
        if (mode != DesktopMode::Kiosk) {
            previous_mode = mode;
        }
        last_activity = -1.;
        if (mode == DesktopMode::Basic && next == DesktopMode::Advanced) {
            focus_geometry = show_geometry && tab == ExploreTab::Detector;
            focus_events = show_events && tab == ExploreTab::Events;
        }
        mode = next;
    }

    // Keep controls visible during loading. Once the scene is ready, fade to a
    // truly empty viewport and stop submitting the invisible hit targets.
    float presentationAlpha(double now, bool ready, bool active) {
        if (!ready || last_activity < 0.) {
            last_activity = now + 1.;
        } else if (active) {
            last_activity = now;
        }
        return static_cast<float>(std::clamp((last_activity + 3.25 - now) * 4., 0., 1.));
    }

    void updateExploreTab(bool has_detector) {
        if (focus_events) {
            tab = ExploreTab::Events;
        } else if (focus_geometry && has_detector) {
            tab = ExploreTab::Detector;
        } else if (!has_detector && tab == ExploreTab::Detector) {
            tab = ExploreTab::Project;
        }
        focus_events = focus_geometry = false;
    }
};

struct UiActions {
    // Both commands can destroy the project and scene borrowed by every panel.
    // Record the request in the caller's frame and apply it after rendering.
    enum class ProjectRequest { None, Close, CreateArchive };
    void bindProjectRequests(ProjectRequest &request) {
        close_project = [&request] { request = ProjectRequest::Close; };
        create_archive_from_scene = [&request] { request = ProjectRequest::CreateArchive; };
    }

    std::function<void()> sync_browser_url;
    std::function<void(const std::string &)> open_url;
    std::function<void()> open_file_picker;
    std::function<void()> open_folder_picker;
    /// Open a `.nhproj` project as a live archive mode (cross-platform).
    std::function<void()> open_archive;
    /// Promote the current project into a live, unbound archive bundle seeded
    /// with its archivable content. Gated by `can_create_archive`.
    std::function<void()> create_archive_from_scene;
    /// Persist the current archive: write in place if bound, else save-as
    /// (native) / download (web). Gated by `is_archive_mode`.
    std::function<void()> save_archive;
    /// Begin a fresh publishing draft, select paths or submit it.
    std::function<void()> begin_publish;
    std::function<void(PublishPath)> pick_publish_path;
    std::function<void()> publish_package;
    std::function<void()> replace_saved_copy;
    std::function<void()> frame_scene;
    std::function<DetectorTree *()> geometry_tree;
    std::function<void(GeometryAction, std::size_t)> geometry_action;
    std::function<void(std::uint64_t)> reveal_placement;
    std::function<void()> demo_events, open_default_events, clear_events, frame_event;
    std::function<void()> include_event;
    std::function<void(std::string_view)> set_default_events;
    std::function<void(std::optional<float>)> set_project_scale;
    std::function<void()> cancel_event_load;
    std::function<void()> next_step, stop_step;
    std::function<void(bool)> pause_events, play_collision, auto_collision;
    std::function<void(bool)> hide_unlit, cycle_events;
    std::function<void(std::string_view, std::optional<double>)> pick_events, resolve_format;
    std::function<void(float, bool)> event_paths_changed;
    std::function<void(const CaloStyle &)> event_calo_changed;
    std::function<void()> event_style_changed, event_visibility_changed;
    std::function<void()> clear_event_selection;
    std::function<void(std::string_view, std::string_view, std::optional<double>)> open_events;
    std::function<void(std::size_t, float)> select_event;
    std::function<void(std::size_t, std::size_t, std::size_t)> select_event_row;
    std::function<void()> close_project;
    std::function<void()> rescan_project;
    std::function<void()> rebake_ibl;
    /// Request an async scene re-tessellation (e.g. the Boolean angle cut was
    /// toggled or its angle committed). Coalesced and serviced by the App's
    /// build-drive loop from the cached pristine scene.
    std::function<void()> request_scene_rebuild;
    /// Kick off a high-resolution PNG export using the current
    /// `ViewerUiContext::export_settings`. Coalesced — ignored while another
    /// export is already in flight.
    std::function<void()> export_png;
    std::function<void()> reset_render_quality;
    std::function<void(const BackgroundSpec &)> set_background;
    std::function<void(std::string)> select_config_key;
    std::function<void(std::string)> select_geometry_key;
    /// Request removal of a project file by key. The App consults the backend's
    /// planRemove and, on Confirm, shows a confirmation modal before committing.
    std::function<void(std::string)> remove_key;
    /// Request moving a project file (first arg: source key) into a directory
    /// (second arg: destination directory key, "" for the root). The App
    /// computes the target key, consults planMove, and confirms on collision.
    std::function<void(std::string, std::string)> move_key;
};

/// Per-frame sokol draw-submission counters for the Debug panel. Plain ints so
/// this header (pulled into every UI TU) stays free of sokol_gfx.h; the App
/// copies the fields out of sg_frame_stats. `mtl_*` are Metal-backend specific
/// and 0 on other backends. set/skip vertex-buffer counts show how many binds
/// actually hit the driver vs. were deduplicated by sokol's state cache.
struct RenderCallStats {
    std::uint32_t num_apply_pipeline{0};
    std::uint32_t num_apply_bindings{0};
    std::uint32_t num_apply_uniforms{0};
    std::uint32_t num_draw{0};
    std::uint32_t mtl_set_render_pipeline_state{0};
    std::uint32_t mtl_set_vertex_buffer{0};
    std::uint32_t mtl_skip_vertex_buffer{0};
};

struct ViewerUiContext {
    Config &cfg;
    RenderQualitySettings &quality;
    const RenderQualitySettings &quality_defaults;
    PngExportSettings &export_settings;
    ProjectFs *project;
    BuildSession &build_session;
    SceneBuildJob &build_job;
    SceneRenderer &scene_renderer;
    Camera &camera;
    Notifications *notifications;
    const platform::PlatformWindowState &platform_window_state;

    std::string &root_config_key;
    std::string &root_geometry_key;
    std::string &build_error;

    /// Set of project-tree directory keys the user has expanded. The Project
    /// panel drives each directory's open state from this set and writes toggles
    /// back into it; the App persists it across sessions via a custom ImGui .ini
    /// settings handler (ImGui itself does not serialize tree-node open state).
    std::unordered_set<std::string> *project_tree_open{nullptr};

    std::uint32_t fb_width{0};
    std::uint32_t fb_height{0};
    /// Actual offscreen render-target resolution (window size × render_scale).
    /// Differs from fb_width/height when render_scale != 1.
    std::uint32_t scene_width{0};
    std::uint32_t scene_height{0};
    /// Actual AO-pass resolution (scene size × ao_resolution_scale). 0 when AO
    /// is off.
    std::uint32_t ao_width{0};
    std::uint32_t ao_height{0};
    float fps{0.f};
    double frame_interval_ms{0.0};
    double render_submit_ms{0.0};
    double encode_ms{0.0};
    double present_ms{0.0};
    double gpu_wait_ms{0.0};
    double scene_submit_ms{0.0};
    RenderCallStats call_stats{};
    /// Rolling timing history for the Debug panel's live perf graphs. Owned by
    /// the App; null only in contexts that don't track frame timings.
    PerfHistory *perf_history{nullptr};
    /// Most recent completed frame's per-pass GPU times. `valid` is false on
    /// backends without timestamp support (everything but D3D11 today). Owned by
    /// the App; null in contexts that don't render.
    const GpuPassTimings *gpu_pass_times{nullptr};

    /// The active project is an `ArchiveProjectFs` (enables the archive Save
    /// action). Derived by the App from the current backend.
    bool is_archive_mode{false};
    bool archive_fetch_pending{false};
    /// The archive has unsaved working-set edits.
    bool archive_dirty{false};
    /// The archive has no bound filesystem path yet (created from a scene, not
    /// saved). Save becomes "Save archive as…" (native) / "Download" (web).
    bool archive_unbound{false};
    /// The current project can be promoted to an archive bundle (has a scene and
    /// isn't already in archive mode).
    bool can_create_archive{false};
    /// Also true for a folder or loose files before a scene has built.
    bool can_close_project{false};

    bool has_scene{false};
    bool scene_uploaded{false};
    bool build_in_progress{false};
    bool event_read_pending{false};
    /// A high-resolution PNG export is currently rendering / reading back.
    bool export_in_progress{false};
    bool ibl_installed{false};
    bool hdr_supported{false};
    IblSettings *ibl_settings{nullptr};
    EventView *events{nullptr};
    const ProjectManifest *archive_manifest{};
    std::optional<float> published_world_scale{};
    const std::optional<EventOutlines> *outlines{};
    PickMode *pick_mode{};
    std::shared_ptr<const EventStep> event_step;
    bool event_stopping{false};
    bool events_paused{};
    bool collision_playing{}, collision_auto{};
    bool collision_hide_unlit{}, collision_cycle{}, collision_cycle_available{};
    std::string_view event_connection_error;
    bool has_detector{false};
    std::uint32_t event_draws{}, event_instances{};
    const DetectorTree *geometry{};
    bool viewer_locked{};
    bool menu_blocked{};
};

} // namespace ui
} // namespace nodehammer::viewer
