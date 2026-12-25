#pragma once

#include <array>
#include <optional>
#include <string>
#include <string_view>

namespace nodehammer::viewer {

enum class DebugView : int {
    Off = 0,
    Depth = 1,
    LinearDepth = 2,
    /// Overdraw heatmap: re-renders the scene with additive blending and no
    /// depth test so each pixel accumulates the number of fragments that
    /// cover it, then the composite maps that count through a jet ramp.
    /// Diagnoses where geometry stacks up in depth (dense calorimeter /
    /// tracker plane stacks) -- the density that drives moire aliasing.
    Overdraw = 3,
};

enum class TonemapMode : int {
    ACES = 0,
    Reinhard = 1,
    AgX = 2,
};

/// Values are persisted in the viewer state and passed to the IBL bake shader.
enum class SkyModel : int {
    Gradient = 0,
    Nishita = 1,
    Studio = 2,
};

/// GTAO sample-count preset. Drives (NUM_SLICES, NUM_STEPS) in the AO FS:
///   Low    = 4×3 = 12 taps per pixel  (cheap, more residual jitter)
///   Medium = 4×4 = 16 taps per pixel  (default; the previous hard-coded value)
///   High   = 6×6 = 36 taps per pixel  (visibly cleaner on uniform surfaces)
///   Ultra  = 8×8 = 64 taps per pixel  (diminishing returns; for hero screenshots)
/// The AO shader caps the loop bounds at the Ultra values (compile-time
/// constants for the runtime loops) and uses uniforms to bail early.
enum class AoQualityPreset : int {
    Low = 0,
    Medium = 1,
    High = 2,
    Ultra = 3,
};

/// FXAA edge-search quality. Caps how many steps the PC-quality edge walk
/// takes before giving up; longer walks resolve longer near-axis edges at
/// linear cost. The FS loops to the Ultra step count (a compile-time bound)
/// and bails early via a uniform, mirroring the GTAO loop approach.
///   Low = 4, Medium = 8, High = 10, Ultra = 12 search steps.
enum class FxaaQualityPreset : int {
    Low = 0,
    Medium = 1,
    High = 2,
    Ultra = 3,
};

/// Visible backdrop painted on pixels where no scene geometry wrote depth.
///   Sky   = sample the IBL prefilter cubemap along the view ray (tonemapped)
///   Solid = constant display-space RGB color, applied
///           directly after tonemapping so pure white stays #FFFFFF regardless
///           of exposure/tonemap/AO while metallic IBL reflections stay active.
enum class BackgroundMode : int {
    Sky = 0,
    Solid = 1,
};

/// Default solid background color (neutral dark slate #202830).
inline constexpr std::array<float, 3> kDefaultSolidBackgroundColor{0.125f, 0.157f, 0.188f};

/// Parsed background specification (for CLI `--background`, URL steer, and
/// archive `[view]` manifests).
struct BackgroundSpec {
    BackgroundMode mode{BackgroundMode::Sky};
    std::array<float, 3> color{kDefaultSolidBackgroundColor};
    bool operator==(const BackgroundSpec &) const = default;
};

/// Parse `"sky"`, `"white"`, `"black"`, `"dark"`/`"gray"`/`"grey"`, or a 6-digit
/// hex color (`"#RRGGBB"` / `"RRGGBB"`, case-insensitive). Returns `std::nullopt`
/// on unrecognized input.
[[nodiscard]] std::optional<BackgroundSpec> parseBackgroundSpec(std::string_view spec);

/// Format a background setting into its canonical string (`"sky"` or `"#rrggbb"`).
[[nodiscard]] std::string formatBackgroundSpec(BackgroundMode mode,
                                               const std::array<float, 3> &color);

/// Runtime visual-quality controls for the viewer's render stack. Kept
/// separate from `Config` because Config is the user/CLI-facing persisted
/// surface; quality settings are runtime tunables that grow as more
/// rendering features land. HDR, tonemap, AO, FXAA, render scale and the
/// "look" knobs are live.
struct RenderQualitySettings {
    float render_scale{1.0f};
    /// Dynamic render scale: when on (the default), the offscreen scale drops to
    /// `render_scale_min` while the camera is moving and jumps up to
    /// `render_scale_max` once it settles — trading transient sharpness for a
    /// steady framerate during interaction, then a high-fidelity still. Paired
    /// with `pause_when_static`, the settled view is cached after refinement.
    /// When off, the static `render_scale` above is used throughout.
    bool dynamic_render_scale{false};
    /// When dynamic scaling is on, run a closed-loop controller while the camera
    /// moves: hold the highest scale in [render_scale_min, render_scale_max]
    /// that meets `render_scale_target_fps`. Off = always render at
    /// render_scale_min while moving (a fixed in-motion resolution rather than a
    /// floor). Settled always jumps to render_scale_max regardless.
    bool adaptive_render_scale{true};
    /// Frame-time budget for the adaptive controller, in frames per second.
    float render_scale_target_fps{60.0f};
    /// Lowest scale used while the camera moves. With adaptive scaling on it's
    /// the floor the controller won't drop below; with it off it's the fixed
    /// in-motion resolution.
    float render_scale_min{0.66f};
    /// Resolution the scale jumps to once the camera settles (quality target).
    /// 1.0 = native; >1 supersamples the still image (up to 4x). The transition
    /// is a single step, not a ramp through intermediate resolutions — stepping
    /// reallocates the offscreen targets and resets the AO history each time,
    /// which reads as flicker.
    float render_scale_max{4.0f};
    /// Memory budget (in MB) for the resolution-scaling offscreen targets: the
    /// scene color + depth, the AO targets (at ao_resolution_scale² of the
    /// scene area) and a window-sized progressive AA image when enabled.
    /// The effective maximum render scale is
    /// lowered so these targets fit the budget — this keeps a large window times
    /// a high `render_scale_max` (up to 4x = 16x the pixels) from OOMing
    /// memory-constrained backends (WebGL/WebGPU, mobile, integrated GPUs). The
    /// derived cap never drops below 0.25x; 0 disables the budget cap entirely.
    /// Fixed-size resources (IBL cubemaps, swapchain) are not counted.
    /// Defaults are platform-keyed: 2 GB on native (discrete-GPU headroom),
    /// 1 GB on web where the browser/WebGL context is tighter.
#ifdef __EMSCRIPTEN__
    float render_scale_memory_budget_mb{1024.0f};
#else
    float render_scale_memory_budget_mb{2048.0f};
#endif
    /// Cap the render rate at 60 FPS. sokol drives the frame callback at the
    /// display's vsync rate; on a high-refresh panel (120Hz+) this skips frames
    /// to hold the visible rate at ~60. Off = render at the full refresh rate.
    bool cap_fps{false};
    /// Render the scene on demand. Progressive AA always holds the final
    /// average once complete. The cheap composite or blit and ImGui run on every
    /// frame the loop ticks, so the UI stays live (hover, panels, graphs), but
    /// the expensive scene + AO passes only re-run when the view actually
    /// changes (camera, a held widget such as the wedge cut, a build/bake job)
    /// plus a settle window for AO, dynamic scale and progressive AA.
    /// Moving the cursor or working the panels reuses the cached scene instead
    /// of re-rendering geometry. On top of that, when nothing is changing the
    /// loop caps to a low idle rate (~12 Hz) to trim power — full refresh
    /// resumes the instant anything happens, so interaction is unaffected. Most
    /// valuable with an expensive supersampled settled frame.
    bool pause_when_static{true};
    bool enable_hdr{true};
    bool enable_tonemap{true};
    /// Material-stack prefilter: band-limit the cycling-material pattern on
    /// merged sampling stacks (calorimeter absorber/scintillator layers) by
    /// blending each stack mesh's albedo toward its area-weighted average as
    /// the pixel footprint outgrows the band width -- kills the moire those
    /// thin high-contrast layers produce at distance. Only affects meshes the
    /// tessellation pass tagged with a StackAverage; a no-op elsewhere.
    bool enable_material_prefilter{true};
    /// Start-distance dial: the blend begins once the pixel footprint reaches
    /// `scale * featureSize` (the stack's baked-in feature size, from its
    /// thinnest slab). >1 needs a bigger footprint — i.e. farther away or a
    /// more grazing angle — before blending starts; <1 starts blending
    /// closer. A global multiplier on top of the per-stack feature size baked
    /// at tessellation time. On a fine-grained stack (thin slabs, small
    /// featureSize) this dial's whole range covers only a short physical
    /// distance, so it can look like a no-op there — see
    /// material_prefilter_band for the width of the transition itself.
    float material_prefilter_scale{1.0f};
    /// Band-width dial: how many feature-size widths the blend spans, from 0%
    /// to 100% average color, starting at `scale * featureSize` above. Lower
    /// = sharper/faster transition; higher = more gradual. Independent of
    /// material_prefilter_scale, which only moves *where* the transition
    /// starts, not how wide it is.
    float material_prefilter_band{3.0f};
    /// PBR only. As layers become too small to resolve, reduce metallic
    /// reflections with the same blend used for stack color and roughness.
    /// 0 preserves each layer's metallic factor. At 1 a fully filtered stack
    /// matches the matte hull material.
    float material_prefilter_metallic{0.0f};
    /// Per-distance hull LOD: merged stacks (with an LOD proxy) pick between
    /// their detailed slabs and the coarse convex-hull proxy per instance by
    /// projected screen size, screen-door cross-fading through a transition
    /// band so there is no pop. Kills the geometric coverage moire at zoom-out
    /// (the hull is gap-free) and buys back geometry-density perf. Off = detail
    /// everywhere.
    bool lod_hull_enable{true};
    /// Debug: force every proxy-tagged stack to its hull regardless of distance
    /// (the old global preview swap) for eyeballing the proxy look.
    bool lod_hull_force{false};
    /// Screen size (px, ~projected bounding diameter) at the middle of the
    /// detail<->hull cross-fade. Larger on screen -> detailed; smaller -> hull.
    float lod_hull_screen_px{64.f};
    /// Half-width (px) of the cross-fade band around lod_hull_screen_px.
    float lod_hull_band_px{24.f};
    static constexpr int kMaxProgressiveSamples = 32;
    /// Number of subpixel samples to average when the view is stationary.
    /// One sample disables progressive AA.
    int progressive_aa_samples{8};
    bool enable_fxaa{true};
    /// FXAA (PC-quality variant) tunables. Only consulted when enable_fxaa.
    /// Sub-pixel aliasing removal: blends the pixel toward the local 3×3
    /// lowpass. 0 = edge-only AA (sharpest, but thin features can still
    /// shimmer); 1 = maximum softening. 0.75 is the classic FXAA default.
    float fxaa_subpix{0.75f};
    /// Minimum local luma contrast (relative to the brighter neighbor) for a
    /// pixel to count as an edge. Lower = catch fainter edges (smoother, can
    /// soften texture); higher = only strong edges. FXAA "quality" default is
    /// ~0.166 (1/6); 0.125 is a touch more aggressive.
    float fxaa_edge_threshold{0.166f};
    /// Absolute luma floor below which edges are ignored as noise — keeps FXAA
    /// off near-black regions where relative contrast is meaningless.
    float fxaa_edge_threshold_min{0.0833f};
    /// Edge-search step budget — see FxaaQualityPreset.
    FxaaQualityPreset fxaa_quality{FxaaQualityPreset::High};
    bool enable_ao{true};
    float ao_intensity{1.0f};
    float ao_radius{0.44f};
    /// Multiplier on `ao_radius` defining the maximum length of a
    /// horizon-sample offset from the center pixel before the sample is
    /// rejected as a different surface (kills silhouette fringe). 1.0 ≈
    /// "samples up to one radius away count"; smaller values are stricter.
    float ao_thickness{1.0f};
    /// Drives the GTAO sample count. More samples = less per-pixel jitter
    /// (and less load on the bilateral denoise downstream) at the obvious
    /// linear cost. Defaults to Medium = 4×4 = 16 taps per pixel, which is
    /// where the original implementation was hard-coded.
    AoQualityPreset ao_quality{AoQualityPreset::Medium};
    /// Fraction of the scene resolution at which the GTAO + denoise passes
    /// render. AO is low-frequency, so half-res (0.5 → ¼ the pixels) reclaims
    /// most of the fullscreen AO cost for little visible loss; the result is
    /// bilinearly upsampled when the scene shader / composite sample it.
    /// 1.0 = full res. Independent of (and multiplied on top of) render_scale.
    float ao_resolution_scale{1.0f};
    /// Run the bilateral denoise pass on the raw GTAO output. Strict
    /// quality win when on — exposed as a toggle so you can A/B raw GTAO
    /// jitter vs the denoised version without rebuilding. Off = scene
    /// shader / composite sample the raw target directly.
    bool enable_ao_denoise{true};
    DebugView debug_view{DebugView::Off};
    /// Overdraw heatmap (DebugView::Overdraw) scale: the per-pixel fragment
    /// count that maps to the hot end of the ramp. Pixels covered more than
    /// this many times clamp to white to flag the worst hotspots. Raise it
    /// for very dense scenes (calorimeter / tracker stacks) where the
    /// interesting depth-complexity range runs higher.
    float overdraw_range{16.0f};
    float exposure_stops{1.6f};
    /// AgX has more contrast than the Narkowicz ACES fit at neutral
    /// exposure, so diffuse-lit interior scenes (typical detector views)
    /// look less flat out of the box. Users can switch back via the UI.
    TonemapMode tonemap_mode{TonemapMode::AgX};
    /// Pre-tonemap "look" knobs applied in linear HDR space, after
    /// exposure and before the tonemap curve. Defaults are no-ops.
    /// Contrast pivots around perceptual mid-gray (0.18); >1 increases
    /// contrast, <1 flattens. Saturation lerps between rec.709 luma and
    /// color; 0 = grayscale, 1 = identity, >1 boosts.
    float contrast{1.9f};
    float saturation{1.0f};

    SkyModel sky_model{SkyModel::Nishita};
    /// Studio controls rotate and scale the baked light at lookup time.
    float studio_rotation_deg{0.f};
    float studio_tilt_deg{0.f};
    float studio_intensity{1.f};
    /// Optional directional light aimed through the active wedge opening.
    bool wedge_light{false};
    float wedge_light_intensity{4.f};
    float wedge_light_tilt_deg{12.f};
    /// Each active light (studio key and wedge) casts its own shadows.
    bool cast_shadows{true};

    /// Only the user's chosen background belongs in the shared render profile.
    BackgroundSpec background;
    std::optional<BackgroundSpec> background_override;

    [[nodiscard]] BackgroundSpec visibleBackground() const {
        return background_override.value_or(background);
    }

    struct Fxaa {
        bool enabled;
        float subpix;
    };

    /// Direct draws (including navigation and exports) use the configured FXAA.
    /// A single opposite pair, with or without a center sample, covers only
    /// one diagonal. Keep some smoothing there. With two or more pairs, let
    /// the coverage average resolve thin features without filtering them twice.
    [[nodiscard]] Fxaa compositeFxaa(bool accumulating) const {
        if (!accumulating) {
            return {enable_fxaa, fxaa_subpix};
        }
        return {enable_fxaa && progressive_aa_samples < 4, 0.5f * fxaa_subpix};
    }

    bool operator==(const RenderQualitySettings &) const = default;
};

} // namespace nodehammer::viewer
