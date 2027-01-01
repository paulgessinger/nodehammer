#pragma once

#include <viewer/camera.hpp>
#include <viewer/render_quality.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace nodehammer::viewer {

/// Backface-cull override. `Auto` lets per-material `doubleSided` decide;
/// the two `Force*` variants are debug knobs that ignore the material flag.
enum class CullOverride : uint8_t {
    Auto = 0,
    ForceCull = 1,
    ForceNoCull = 2,
};

struct ConfigStartupOverrides {
    std::optional<CullOverride> cull;
    std::optional<bool> pause_when_unfocused;
    std::optional<bool> auto_orbit;
    std::optional<float> auto_orbit_speed_deg;
    std::optional<bool> angle_cut;
    std::optional<bool> shader_angle_cut;
    std::optional<bool> boolean_cut;
    std::optional<float> angle_cut_start_deg;
    std::optional<float> angle_cut_end_deg;
    std::optional<bool> enable_pbr;
    std::optional<BackgroundSpec> background;
    std::optional<Camera> camera;
};

class ViewerConnection;

/// Surface mode gives presentation and persistence ownership to the caller.
enum class PresentationMode { Interactive, Surface };

/// Which event objects to reveal through detector material.
enum class EventXray { Off, Selected, All };

struct Config {
    std::string title{"nodehammer viewer"};
    uint32_t width{1280};
    uint32_t height{720};
    bool vsync{true};
    CullOverride cull{CullOverride::Auto};
    bool pause_when_unfocused{true};
    bool auto_orbit{false};
    float auto_orbit_speed_deg{15.f};
    bool angle_cut{false};
    bool shader_angle_cut{true};
    /// Analytical Boolean wedge cut. Unlike the render-time shader/instance
    /// cut, this rebuilds the scene with watertight cut faces; toggling it or
    /// committing a new cut angle triggers an async re-tessellation.
    bool boolean_cut{false};
    float angle_cut_start_deg{0.f};
    float angle_cut_end_deg{90.f};
    bool enable_pbr{true};
    PresentationMode presentation{PresentationMode::Interactive};
    /// A desktop launcher owns file opens and save panels independently of the CLI.
    bool desktop_app{};
    /// Start the interactive desktop in Present without locking the project.
    bool start_in_present{};
    /// Web only. With no override, follow the viewport and primary pointer.
    std::optional<bool> compact_ui;
    /// Optional upper bound on AO resolution during camera motion, relative to scene size.
    std::optional<float> motion_ao_scale;
    /// Use a four-sided mesh for distant groups of intact tubes during navigation.
    bool motion_tube_lod{false};
    /// Explicit viewer override for archives. Otherwise follow each placement's rule.
    std::optional<bool> tube_occlusion;
    /// Optional external control; independent of presentation and platform.
    std::shared_ptr<ViewerConnection> connection;
    std::optional<Camera> initial_camera;
    ConfigStartupOverrides startup_overrides;
    /// Optional startup event source. The native path is independent of the
    /// detector project. An empty key selects the first event in file order.
    std::string event_file;
    std::string event_format{"auto"};
    std::optional<std::size_t> event_index;
    bool live_events{};
    bool published_events{};
    /// Sidecar units apply only to the detector in that publication.
    std::optional<float> published_world_scale;
    /// Cancel held HTTP requests from the window cleanup callback, including
    /// on platforms where the application main loop never returns.
    std::function<void()> stop_event_server;
    std::string event_key;
    bool event_demo{};
    EventXray event_xray{EventXray::Off};
    bool event_outline_xray{};      ///< Legacy --event-outline-xray affects outlines alone.
    bool event_full_azimuth{true};  ///< Keep event geometry when cutting away the detector.
    double event_energy_scale{1.0}; ///< GeV per Phoenix input energy unit.
    bool event_world_scale_explicit{};
    float event_world_scale{1.f}; ///< Detector world units per mm.
    float event_cut{};            ///< Minimum absolute cell energy in GeV.
    /// Resolved before the asynchronous fetch, even for unlocked publications.
    std::string web_archive_url;
};

} // namespace nodehammer::viewer
