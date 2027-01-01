#include "view_panel.hpp"

#include "../ibl.hpp"
#include "../scene_renderer.hpp"
#include <viewer/backend_caps.hpp>
#include <viewer/camera.hpp>
#include <viewer/render_quality.hpp>

#include <glm/geometric.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace nodehammer::viewer::ui {
namespace {

float wrapDegrees(float angle) {
    angle = std::fmod(angle, 360.f);
    if (angle < 0.f) {
        angle += 360.f;
    }
    return angle;
}

// Toward-sun direction from azimuth/elevation in degrees. Y is up; azimuth
// rotates around Y from +Z (north) toward +X (east).
glm::vec3 sphericalToDir(float az_deg, float el_deg) {
    const float az = glm::radians(az_deg);
    const float el = glm::radians(el_deg);
    const float ce = std::cos(el);
    return {ce * std::sin(az), std::sin(el), ce * std::cos(az)};
}

void dirToSpherical(const glm::vec3 &dir, float &az_deg, float &el_deg) {
    const glm::vec3 d = glm::length(dir) > 0.f ? glm::normalize(dir) : glm::vec3{0.f, 1.f, 0.f};
    el_deg = glm::degrees(std::asin(std::clamp(d.y, -1.f, 1.f)));
    az_deg = glm::degrees(std::atan2(d.x, d.z));
}

} // namespace

void renderViewPanel(bool *open, const ViewerUiContext &ctx, const UiActions &actions) {
    if (!ImGui::Begin("View", open)) {
        ImGui::End();
        return;
    }

    if (!ctx.has_scene) {
        ImGui::TextDisabled("(no scene loaded)");
        ImGui::End();
        return;
    }

    if (ctx.has_detector) {
        ImGui::Text("Meshes: %u", ctx.scene_renderer.meshAssetCount());
        ImGui::Text("Nodes: %u", ctx.scene_renderer.nodeCount());
        ImGui::Text("Tris (scene): %llu",
                    static_cast<unsigned long long>(ctx.scene_renderer.triangleCount()));
        const auto fs = ctx.scene_renderer.lastFrameStats();
        if (fs.indirect_draw_calls) {
            ImGui::Text("Draw calls: %u (%u indirect)", fs.draw_calls, fs.indirect_draw_calls);
            ImGui::Text("Before occlusion: %u instances, %llu tris", fs.instances,
                        static_cast<unsigned long long>(fs.triangles));
        } else {
            ImGui::Text("Draw calls: %u  Instances: %u  Tris/frame: %llu", fs.draw_calls,
                        fs.instances, static_cast<unsigned long long>(fs.triangles));
        }
    } else {
        ImGui::Text("Event draws: %u  Instances: %u", ctx.event_draws, ctx.event_instances);
    }

    if (ImGui::Button("Frame scene") && actions.frame_scene) {
        actions.frame_scene();
    }
    if (ctx.can_close_project) {
        ImGui::SameLine();
        if (ImGui::Button("Close project") && actions.close_project) {
            actions.close_project();
        }
    }

    ImGui::Separator();
    {
        // Tri-state cull control. `Auto` is the correct-behavior default
        // (per-material `doubleSided` decides); `ForceCull` / `ForceNoCull`
        // are debug overrides that ignore the material flag globally.
        const char *items[] = {"auto (per material)", "force on", "force off"};
        int current = static_cast<int>(ctx.cfg.cull);
        if (ImGui::Combo("backface cull", &current, items, IM_ARRAYSIZE(items))) {
            ctx.cfg.cull = static_cast<CullOverride>(current);
        }
    }
    ImGui::Checkbox("auto orbit", &ctx.cfg.auto_orbit);
    ImGui::SliderFloat("orbit speed", &ctx.cfg.auto_orbit_speed_deg, -90.f, 90.f, "%.1f deg/s");
    auto request_rebuild = [&]() {
        if (actions.request_scene_rebuild) {
            actions.request_scene_rebuild();
        }
    };

    // The Boolean cut produces real watertight cut faces but needs a full
    // re-tessellation, so toggling it (or committing a new angle below) kicks
    // off an async rebuild rather than updating live like the shader cut.
    if (ImGui::Checkbox("boolean cut", &ctx.cfg.boolean_cut)) {
        request_rebuild();
    }
    ImGui::SameLine();
    ImGui::TextDisabled("(rebuilds)");

    // When the Boolean cut is on, the shader cut is driven automatically (it
    // previews while dragging, then the bake takes over once the angle settles),
    // so the manual shader-cut toggles don't apply — grey them out.
    ImGui::BeginDisabled(ctx.cfg.boolean_cut);
    ImGui::Checkbox("angle cut", &ctx.cfg.angle_cut);
    ImGui::Checkbox("shader angle cut", &ctx.cfg.shader_angle_cut);
    ImGui::EndDisabled();

    // Mid-drag the shader cut previews the angle; on release/commit we rebuild
    // the Boolean cut at the committed angle (only when boolean cut is enabled).
    bool cut_committed = false;
    ImGui::SliderFloat("cut start", &ctx.cfg.angle_cut_start_deg, 0.f, 360.f, "%.1f deg");
    cut_committed |= ImGui::IsItemDeactivatedAfterEdit();
    ImGui::SameLine();
    ImGui::SetNextItemWidth(80.f);
    if (ImGui::InputFloat("##cut_start_input", &ctx.cfg.angle_cut_start_deg, 1.f, 15.f, "%.1f")) {
        ctx.cfg.angle_cut_start_deg = wrapDegrees(ctx.cfg.angle_cut_start_deg);
    }
    cut_committed |= ImGui::IsItemDeactivatedAfterEdit();
    ImGui::SliderFloat("cut end", &ctx.cfg.angle_cut_end_deg, 0.f, 360.f, "%.1f deg");
    cut_committed |= ImGui::IsItemDeactivatedAfterEdit();
    ImGui::SameLine();
    ImGui::SetNextItemWidth(80.f);
    if (ImGui::InputFloat("##cut_end_input", &ctx.cfg.angle_cut_end_deg, 1.f, 15.f, "%.1f")) {
        ctx.cfg.angle_cut_end_deg = wrapDegrees(ctx.cfg.angle_cut_end_deg);
    }
    cut_committed |= ImGui::IsItemDeactivatedAfterEdit();

    if (ctx.cfg.boolean_cut && cut_committed) {
        request_rebuild();
    }

    ImGui::Separator();
    ImGui::Checkbox("PBR / IBL", &ctx.cfg.enable_pbr);
    int projection_idx = ctx.camera.projection == ProjectionMode::Orthographic ? 1 : 0;
    if (ImGui::RadioButton("perspective", &projection_idx, 0)) {
        ctx.camera.projection = ProjectionMode::Perspective;
    }
    ImGui::SameLine();
    if (ImGui::RadioButton("orthographic", &projection_idx, 1)) {
        ctx.camera.projection = ProjectionMode::Orthographic;
    }
    ImGui::Text("Camera: yaw=%.1f pitch=%.1f dist=%.2f", glm::degrees(ctx.camera.yaw),
                glm::degrees(ctx.camera.pitch), ctx.camera.distance);
    ImGui::Text("        near=%.3f far=%.1f", ctx.camera.near_plane, ctx.camera.far_plane);

    ImGui::Separator();
    if (ImGui::CollapsingHeader("Render Quality")) {
        if (ImGui::Button("Reset render quality defaults") && actions.reset_render_quality) {
            actions.reset_render_quality();
        }
        const char *kDebugViewLabels[] = {"off", "depth (raw)", "depth (linear)", "overdraw"};
        int debug_idx = static_cast<int>(ctx.quality.debug_view);
        if (ImGui::Combo("debug view", &debug_idx, kDebugViewLabels,
                         IM_ARRAYSIZE(kDebugViewLabels))) {
            ctx.quality.debug_view = static_cast<DebugView>(debug_idx);
        }

        // Overdraw heatmap range: only meaningful in the overdraw view, so
        // it's shown only when that view is active.
        if (ctx.quality.debug_view == DebugView::Overdraw) {
            ImGui::SliderFloat("overdraw range", &ctx.quality.overdraw_range, 2.0f, 128.0f, "%.0f");
            ImGui::SetItemTooltip("Fragment count mapped to the hot (red) end of the ramp.\n"
                                  "Blue = few layers deep, red = many; white = above range.\n"
                                  "Raise for dense calorimeter / tracker plane stacks.");
        }

        // Debug views bypass both forms of antialiasing.
        {
            ImGui::BeginDisabled(ctx.quality.debug_view != DebugView::Off);
            int &samples = ctx.quality.progressive_aa_samples;
            ImGui::SliderInt("progressive AA", &samples, 1,
                             RenderQualitySettings::kMaxProgressiveSamples,
                             samples == 1 ? "Off" : "%d samples", ImGuiSliderFlags_AlwaysClamp);
            ImGui::SetItemTooltip(
                "Average fresh samples after the view is still for 0.2 seconds.\n"
                "The default is 8 scene redraws, one per frame. Motion uses one sample.\n"
                "Set to 1 to turn off progressive AA.");

            ImGui::Checkbox("FXAA", &ctx.quality.enable_fxaa);
            ImGui::SetItemTooltip("Fast Approximate Anti-Aliasing runs normally while moving\n"
                                  "or with progressive AA off. Stills use half the subpixel\n"
                                  "blending at 2-3 samples and skip FXAA at 4 or more.");

            // Quality knobs only bite when FXAA is on.
            ImGui::BeginDisabled(!ctx.quality.enable_fxaa);
            const char *kFxaaQualityLabels[] = {"low", "medium", "high", "ultra"};
            int fxaa_q = static_cast<int>(ctx.quality.fxaa_quality);
            if (ImGui::Combo("FXAA quality", &fxaa_q, kFxaaQualityLabels,
                             IM_ARRAYSIZE(kFxaaQualityLabels))) {
                ctx.quality.fxaa_quality = static_cast<FxaaQualityPreset>(fxaa_q);
            }
            ImGui::SetItemTooltip("Edge-search step budget. Higher resolves longer "
                                  "near-horizontal/vertical edges at linear cost.");
            ImGui::SliderFloat("FXAA subpix", &ctx.quality.fxaa_subpix, 0.0f, 1.0f, "%.2f");
            ImGui::SetItemTooltip("Sub-pixel softening. 0 = edge-only (sharpest, thin "
                                  "features can shimmer); 1 = max smoothing. 0.75 = default.");
            ImGui::SliderFloat("FXAA edge", &ctx.quality.fxaa_edge_threshold, 0.063f, 0.333f,
                               "%.3f");
            ImGui::SetItemTooltip("Relative contrast needed to treat a pixel as an edge. "
                                  "Lower catches fainter edges (can soften texture).");
            ImGui::SliderFloat("FXAA edge min", &ctx.quality.fxaa_edge_threshold_min, 0.0312f,
                               0.0833f, "%.4f");
            ImGui::SetItemTooltip("Absolute luma floor — ignore edges in near-black regions.");
            ImGui::EndDisabled();

            ImGui::EndDisabled();
        }

        // The studio backdrop stays fixed while the lighting rotates.
        {
            const bool depth_debug = (ctx.quality.debug_view != DebugView::Off);
            ImGui::BeginDisabled(depth_debug);
            const char *sky =
                ctx.quality.sky_model == SkyModel::Studio ? "Studio backdrop" : "Sky (IBL)";
            auto background = ctx.quality.visibleBackground();
            bool edited = false;
            const bool show_sky = background.mode == BackgroundMode::Sky;
            if (ImGui::BeginCombo("background", show_sky ? sky : "Solid color")) {
                // Re-selecting the current mode also dismisses the dark event backdrop.
                if (ImGui::Selectable(sky, show_sky)) {
                    background.mode = BackgroundMode::Sky;
                    edited = true;
                }
                if (ImGui::Selectable("Solid color", !show_sky)) {
                    background.mode = BackgroundMode::Solid;
                    edited = true;
                }
                ImGui::EndCombo();
            }
            ImGui::SetItemTooltip("Show the sky or studio backdrop, or choose a solid color "
                                  "unaffected by exposure or tonemapping.");
            if (background.mode == BackgroundMode::Solid) {
                edited |= ImGui::ColorEdit3("background color", background.color.data());
                if (ImGui::SmallButton("White")) {
                    background.color = {1.0f, 1.0f, 1.0f};
                    edited = true;
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("Dark")) {
                    background.color = kDefaultSolidBackgroundColor;
                    edited = true;
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("Black")) {
                    background.color = {0.0f, 0.0f, 0.0f};
                    edited = true;
                }
            }
            if (edited && actions.set_background) {
                actions.set_background(background);
            }
            ImGui::EndDisabled();
        }

        // Material-stack prefilter: band-limits the cycling-material moire on
        // merged sampling stacks (calo layers) by blending toward each stack's
        // average color as the pixel footprint outgrows the band width. No-op
        // on meshes the tessellation pass didn't tag with a StackAverage.
        {
            const bool depth_debug = (ctx.quality.debug_view != DebugView::Off);
            ImGui::BeginDisabled(depth_debug);
            ImGui::Checkbox("stack prefilter (AA)", &ctx.quality.enable_material_prefilter);
            ImGui::SetItemTooltip("Anti-alias sampling-stack moire: blend cycling slab colors "
                                  "toward the stack average once the pixel can't resolve the "
                                  "bands. Affects stacks tagged average_material_stack in config.");
            if (ctx.quality.enable_material_prefilter) {
                ImGui::SliderFloat("prefilter start distance x",
                                   &ctx.quality.material_prefilter_scale, 0.25f, 8.0f, "%.2f",
                                   ImGuiSliderFlags_Logarithmic);
                ImGui::SetItemTooltip(
                    "Multiplies each stack's baked-in feature size (from its thinnest "
                    "slab) before comparing to the on-screen pixel footprint. >1 needs a "
                    "bigger footprint -- farther away or a more grazing angle -- before "
                    "blending starts; <1 starts blending closer. On a fine-grained stack "
                    "(thin slabs -> tiny feature size, e.g. ECal) this dial's whole range "
                    "covers only a short physical distance, so it can look like a no-op "
                    "there; see the band-width dial below for the width of the "
                    "transition itself.");
                ImGui::SliderFloat("prefilter band width x", &ctx.quality.material_prefilter_band,
                                   1.1f, 8.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
                ImGui::SetItemTooltip(
                    "How many feature-size widths the blend spans, from 0%% detail to "
                    "100%% stack-average color, starting at the distance set above. "
                    "Lower = sharper/faster transition; higher = more gradual. "
                    "Independent of the start-distance dial: that one moves where the "
                    "transition begins, this one changes how long it takes.");
                ImGui::BeginDisabled(!ctx.cfg.enable_pbr);
                ImGui::SliderFloat("calorimeter filter", &ctx.quality.material_prefilter_metallic,
                                   0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
                ImGui::SetItemTooltip(
                    "Reduce shimmer from metallic reflections in distant stack layers (PBR only).\n"
                    "0 keeps the original reflections. 1 makes unresolved layers fully matte.");
                ImGui::EndDisabled();
            }
            ImGui::Checkbox("hull LOD", &ctx.quality.lod_hull_enable);
            ImGui::SetItemTooltip("Per-distance LOD: tagged stacks draw detailed slabs up close "
                                  "and their coarse convex hull (stack average) far away, "
                                  "screen-door cross-fading between the two -- gap-free, no moire, "
                                  "no pop. Off = detailed slabs everywhere.");
            if (ctx.quality.lod_hull_enable) {
                ImGui::Indent();
                ImGui::SliderFloat("hull switch (px)", &ctx.quality.lod_hull_screen_px, 8.f, 512.f,
                                   "%.0f", ImGuiSliderFlags_Logarithmic);
                ImGui::SetItemTooltip("Projected on-screen size at the middle of the cross-fade. "
                                      "Larger than this -> detailed; smaller -> hull.");
                ImGui::SliderFloat("hull fade band (px)", &ctx.quality.lod_hull_band_px, 1.f, 128.f,
                                   "%.0f");
                ImGui::SetItemTooltip("Half-width of the detail<->hull cross-fade band around the "
                                      "switch size. Wider = smoother, longer dither zone.");
                ImGui::Checkbox("force hull (debug)", &ctx.quality.lod_hull_force);
                ImGui::SetItemTooltip("Pin every tagged stack to its hull regardless of distance, "
                                      "to eyeball the proxy look.");
                ImGui::Unindent();
            } else {
                // Force-hull only applies while hull LOD is enabled; clear it here so
                // it doesn't linger active-but-hidden if the user re-enables hull LOD
                // later expecting "Off = detailed slabs everywhere" to hold in between.
                ctx.quality.lod_hull_force = false;
            }
            ImGui::EndDisabled();
        }

        // GTAO. Sub-controls collapse entirely when the master AO toggle
        // is off — saves panel real estate and makes "is this knob active?"
        // unambiguous (vs the BeginDisabled grey-out pattern, which leaves
        // sliders visible but un-clickable). Hidden entirely on GLES3/WebGL2,
        // where AO is dropped (aoSupported()).
        if (aoSupported()) {
            const bool depth_debug = (ctx.quality.debug_view != DebugView::Off);
            ImGui::BeginDisabled(depth_debug);
            ImGui::Checkbox("AO", &ctx.quality.enable_ao);
            ImGui::SetItemTooltip("Screen-space ambient occlusion (GTAO, depth-only)");
            if (ctx.quality.enable_ao) {
                ImGui::Indent();
                ImGui::SliderFloat("intensity", &ctx.quality.ao_intensity, 0.f, 2.f, "%.2f");
                ImGui::SliderFloat("radius", &ctx.quality.ao_radius, 0.f, 1.f, "%.2f");
                if (ctx.quality.sky_model == SkyModel::Studio) {
                    ImGui::SetItemTooltip("Studio scales the contact radius with the view height.");
                }
                ImGui::SliderFloat("thickness", &ctx.quality.ao_thickness, 0.1f, 4.f, "%.2f");
                ImGui::SetItemTooltip("Reject horizon samples farther than this many radii away "
                                      "(reduces silhouette fringe)");
                // Sample-count preset. Drives (slices, steps) in the GTAO
                // FS; see AoPass::draw for the per-preset values. Higher =
                // less jitter at linear cost.
                static const char *kAoQualityLabels[] = {"Low (4×3)", "Medium (4×4)", "High (6×6)",
                                                         "Ultra (8×8)"};
                int ao_quality_idx = static_cast<int>(ctx.quality.ao_quality);
                if (ImGui::Combo("samples", &ao_quality_idx, kAoQualityLabels,
                                 IM_ARRAYSIZE(kAoQualityLabels))) {
                    ctx.quality.ao_quality = static_cast<AoQualityPreset>(ao_quality_idx);
                }
                ImGui::SetItemTooltip("GTAO sample count per pixel — slices × steps. More samples\n"
                                      "= less per-pixel jitter before the denoise pass eats it.");
                // AO render resolution. The GTAO + denoise passes are fullscreen
                // and were the single biggest GPU cost at full res; AO is
                // low-frequency so half-res reclaims most of it. Bilinearly
                // upsampled by the scene shader / composite.
                ImGui::SliderFloat("resolution", &ctx.quality.ao_resolution_scale, 0.25f, 1.0f,
                                   "%.2fx");
                ImGui::SetItemTooltip(
                    "Fraction of scene resolution for the GTAO + denoise passes.\n"
                    "0.5 = quarter the pixels — big GPU win for little visible\n"
                    "loss (AO is low-frequency). 1.0 = full res.");
                // Denoise toggle. Strict quality win when on; exposed so
                // the user can A/B the raw GTAO jitter vs the denoised
                // result.
                ImGui::Checkbox("denoise", &ctx.quality.enable_ao_denoise);
                ImGui::SetItemTooltip("Bilateral 5×5 depth-aware denoise on the raw GTAO\n"
                                      "(off = composite samples the raw noisy AO)");
                ImGui::Unindent();
            }
            ImGui::EndDisabled();
        }

        // HDR + tonemap are live. HDR greys out on backends that don't
        // expose RGBA16F as render+blend (e.g. WebGL2 without
        // EXT_color_buffer_half_float).
        {
            ImGui::BeginDisabled(!ctx.hdr_supported);
            ImGui::Checkbox("HDR", &ctx.quality.enable_hdr);
            ImGui::SetItemTooltip(ctx.hdr_supported
                                      ? "Render scene into RGBA16F for higher highlight range"
                                      : "RGBA16F not renderable on this backend");
            ImGui::EndDisabled();
        }
        ImGui::SameLine();
        ImGui::Checkbox("tonemap", &ctx.quality.enable_tonemap);
        ImGui::SetItemTooltip("Apply exposure + curve in composite (most useful with HDR on)");

        ImGui::SliderFloat("exposure", &ctx.quality.exposure_stops, -4.f, 4.f, "%+.1f stops");

        // Tonemap curve combo only makes sense when tonemap is enabled —
        // collapse the row when off rather than grey-greying out, matching
        // the AO/advanced-AO pattern above.
        if (ctx.quality.enable_tonemap) {
            const bool studio = ctx.quality.sky_model == SkyModel::Studio;
            const char *kTonemapLabels[] = {"ACES", "Reinhard", studio ? "Studio" : "AgX"};
            int tm_idx = static_cast<int>(ctx.quality.tonemap_mode);
            ImGui::Indent();
            if (ImGui::Combo("tonemap curve", &tm_idx, kTonemapLabels,
                             IM_ARRAYSIZE(kTonemapLabels))) {
                ctx.quality.tonemap_mode = static_cast<TonemapMode>(tm_idx);
            }
            ImGui::Unindent();
        }

        // Pre-tonemap "look" knobs. Apply in linear HDR space regardless
        // of whether the tonemap is on, so they remain useful for raw
        // passthrough viewing too. Defaults of 1.0 are no-ops.
        ImGui::SliderFloat("contrast", &ctx.quality.contrast, 0.5f, 2.0f, "%.2f");
        ImGui::SetItemTooltip("Adjust contrast around middle gray before tone mapping.");
        ImGui::SliderFloat("saturation", &ctx.quality.saturation, 0.0f, 2.0f, "%.2f");
        ImGui::SetItemTooltip("0 = grayscale, 1 = identity, >1 boosts color.");
        ImGui::SameLine();
        if (ImGui::SmallButton("reset##look")) {
            ctx.quality.contrast = 1.0f;
            ctx.quality.saturation = 1.0f;
        }

        // Render scale is implemented: it sizes the offscreen scene/AO/denoise
        // targets and the composite upsamples to the window — the primary
        // fragment-cost lever. <1 trades sharpness for speed; >1 supersamples.
        ImGui::Checkbox("dynamic resolution", &ctx.quality.dynamic_render_scale);
        ImGui::SetItemTooltip("Drop render resolution while the camera moves, then ramp it\n"
                              "back up once the view settles. Keeps interaction smooth on\n"
                              "heavy scenes; the still image is unaffected.");
        if (ctx.quality.dynamic_render_scale) {
            ImGui::Checkbox("adaptive (GPU-driven)", &ctx.quality.adaptive_render_scale);
            ImGui::SetItemTooltip("While moving, hold the highest scale in the min..max\n"
                                  "range that meets the target framerate. Off = always use\n"
                                  "the min scale while moving.");
            if (ctx.quality.adaptive_render_scale) {
                ImGui::SliderFloat("target FPS", &ctx.quality.render_scale_target_fps, 30.f, 120.f,
                                   "%.0f");
                ImGui::SetItemTooltip("Frame-time budget the adaptive scaler aims for while the\n"
                                      "camera moves. It coarsens to hold this, and refines when\n"
                                      "there's headroom.");
            }
            ImGui::SliderFloat(ctx.quality.adaptive_render_scale ? "scale min (floor)"
                                                                 : "scale min (moving)",
                               &ctx.quality.render_scale_min, 0.25f, 1.0f, "%.2fx");
            ImGui::SetItemTooltip(ctx.quality.adaptive_render_scale
                                      ? "Lowest scale the adaptive scaler will drop to."
                                      : "Resolution while the camera is in motion.");
            ImGui::SliderFloat("scale max (settled)", &ctx.quality.render_scale_max, 0.5f, 4.0f,
                               "%.2fx");
            ImGui::SetItemTooltip("Resolution the scale jumps to once the camera settles (and\n"
                                  "the adaptive ceiling while moving). >1 supersamples the\n"
                                  "still image (4x = 16x the pixels — sharp, but heavy).");
            // Keep min <= max so the pair can't invert.
            if (ctx.quality.render_scale_min > ctx.quality.render_scale_max) {
                ctx.quality.render_scale_min = ctx.quality.render_scale_max;
            }
        } else {
            ImGui::SliderFloat("render scale", &ctx.quality.render_scale, 0.5f, 4.0f, "%.2fx");
            ImGui::SetItemTooltip("Offscreen render resolution = window x scale. Lower = fewer "
                                  "fragments across every pass (scene, AO, denoise);\n"
                                  "the composite upsamples to the window.");
        }

        // Memory ceiling on the resolution-scaling targets. The effective max
        // scale is lowered so scene+depth (and the AO targets) fit this budget,
        // which prevents a large window x high scale from OOMing constrained
        // GPUs. Logarithmic so the low end (where it bites) has resolution.
        ImGui::SliderFloat("scale memory budget", &ctx.quality.render_scale_memory_budget_mb, 64.f,
                           4096.f, "%.0f MB", ImGuiSliderFlags_Logarithmic);
        ImGui::SetItemTooltip("Caps the render scale to fit the scene, depth, AO and progressive\n"
                              "AA buffers. The viewer skips progressive AA if its buffer cannot\n"
                              "fit alongside the scene at minimum scale.");

        ImGui::Checkbox("cap FPS to 60", &ctx.quality.cap_fps);
        ImGui::SetItemTooltip("Skip frames to hold the render rate at ~60 FPS.\n"
                              "Useful on high-refresh (120Hz+) displays to save power.");

        ImGui::Checkbox("pause when static", &ctx.quality.pause_when_static);
        ImGui::SetItemTooltip("Slow down when idle to save power. The UI stays live.\n"
                              "Progressive AA always reuses its finished image. Turn both\n"
                              "settings off to redraw the scene on every frame.");
    }

    if (ImGui::CollapsingHeader("Screenshot")) {
        // High-res PNG export: render the frame at output × supersample with all
        // quality settings maxed, then box-downscale to the output size. The
        // output dimensions also set the exported frame's aspect ratio.
        PngExportSettings &ex = ctx.export_settings;
        int w = static_cast<int>(ex.out_width);
        int h = static_cast<int>(ex.out_height);
        if (ImGui::InputInt("width", &w, 16, 256)) {
            ex.out_width = static_cast<std::uint32_t>(std::clamp(w, 16, 16384));
        }
        if (ImGui::InputInt("height", &h, 16, 256)) {
            ex.out_height = static_cast<std::uint32_t>(std::clamp(h, 16, 16384));
        }
        int ss = static_cast<int>(ex.supersample);
        if (ImGui::SliderInt("supersample", &ss, 1,
                             static_cast<int>(PngExportSettings::kMaxSupersample), "%dx")) {
            ex.supersample = static_cast<std::uint32_t>(
                std::clamp(ss, 1, static_cast<int>(PngExportSettings::kMaxSupersample)));
        }
        ImGui::SetItemTooltip("Antialiasing: render at output size × this, then average down.\n"
                              "Internal resolution is capped to the GPU's max texture size.");
        ImGui::TextDisabled("renders at %u × %u", ex.out_width * ex.supersample,
                            ex.out_height * ex.supersample);

        const bool can_export = ctx.has_scene && ctx.scene_uploaded && !ctx.export_in_progress;
        ImGui::BeginDisabled(!can_export);
        if (ImGui::Button("Export PNG") && actions.export_png) {
            actions.export_png();
        }
        ImGui::EndDisabled();
        if (ctx.export_in_progress) {
            ImGui::SameLine();
            ImGui::TextDisabled("exporting...");
        }
    }

    if (ctx.ibl_settings != nullptr && ImGui::CollapsingHeader("Lighting")) {
        IblSettings &s = *ctx.ibl_settings;
        auto &q = ctx.quality;
        // The default web dock is narrow. Leave room for complete slider labels.
        const float label_width =
            ImGui::CalcTextSize("intensity").x + ImGui::GetStyle().ItemInnerSpacing.x;
        const char *kSkyModelLabels[] = {"gradient (legacy)", "Nishita (atmospheric)", "Studio"};
        int sky_idx = static_cast<int>(q.sky_model);
        ImGui::SetNextItemWidth(-label_width);
        if (ImGui::Combo("sky model", &sky_idx, kSkyModelLabels, IM_ARRAYSIZE(kSkyModelLabels))) {
            q.sky_model = static_cast<SkyModel>(sky_idx);
        }

        if (q.sky_model == SkyModel::Studio) {
            // Rotate the baked environment at shading time so the controls respond
            // immediately without triggering the debounced sky bake.
            ImGui::BeginDisabled(!ctx.cfg.enable_pbr);
            ImGui::PushItemWidth(-label_width);
            ImGui::SliderFloat("rotation##studio", &q.studio_rotation_deg, -180.f, 180.f,
                               "%.1f deg", ImGuiSliderFlags_AlwaysClamp);
            ImGui::SetItemTooltip("Rotate the studio lights around the beam axis (Z).");
            ImGui::SliderFloat("tilt##studio", &q.studio_tilt_deg, -90.f, 90.f, "%.1f deg",
                               ImGuiSliderFlags_AlwaysClamp);
            ImGui::SliderFloat("intensity##studio", &q.studio_intensity, 0.f, 4.f, "%.2fx",
                               ImGuiSliderFlags_AlwaysClamp);
            ImGui::PopItemWidth();
            ImGui::EndDisabled();
        } else {
            float az_deg = 0.f, el_deg = 0.f;
            dirToSpherical(s.sun_dir, az_deg, el_deg);
            bool sun_changed = false;
            sun_changed |= ImGui::SliderFloat("sun azimuth", &az_deg, -180.f, 180.f, "%.1f deg");
            sun_changed |= ImGui::SliderFloat("sun elevation", &el_deg, -10.f, 90.f, "%.1f deg");
            if (sun_changed) {
                s.sun_dir = sphericalToDir(az_deg, el_deg);
            }
            ImGui::SliderFloat("sun intensity", &s.sun_intensity, 0.f, 20.f, "%.2f");

            const bool nishita = (q.sky_model == SkyModel::Nishita);
            ImGui::BeginDisabled(!nishita);
            ImGui::SliderFloat("turbidity", &s.turbidity, 1.5f, 10.f, "%.2f");
            ImGui::SetItemTooltip(
                "Atmospheric haze. ~2 = clear sky, ~6 = hazy. Drives Mie scattering.");
            ImGui::ColorEdit3("ground albedo", &s.ground_albedo.x);
            ImGui::EndDisabled();
        }

        // Reset only the sky/sun-related fields; preserve user-tuned bake
        // sample counts (those live under "IBL bake" in the debug panel).
        if (ImGui::Button("Reset sky")) {
            const IblSettings def{};
            const auto &defaults = ctx.quality_defaults;
            q.sky_model = defaults.sky_model;
            q.studio_rotation_deg = defaults.studio_rotation_deg;
            q.studio_tilt_deg = defaults.studio_tilt_deg;
            q.studio_intensity = defaults.studio_intensity;
            s.sun_dir = def.sun_dir;
            s.sun_color = def.sun_color;
            s.sun_intensity = def.sun_intensity;
            s.sun_sharpness = def.sun_sharpness;
            s.zenith_color = def.zenith_color;
            s.horizon_color = def.horizon_color;
            s.ground_color = def.ground_color;
            s.turbidity = def.turbidity;
            s.ground_albedo = def.ground_albedo;
        }

        if (ctx.has_detector) {
            const bool cut = ctx.cfg.boolean_cut || ctx.cfg.angle_cut;
            ImGui::BeginDisabled(!ctx.cfg.enable_pbr || !cut);
            ImGui::Checkbox("wedge light", &q.wedge_light);
            ImGui::SetItemTooltip(
                "Shine light through the middle of the opening as the cut moves.");
            if (q.wedge_light) {
                ImGui::PushItemWidth(-label_width);
                ImGui::SliderFloat("intensity##wedge", &q.wedge_light_intensity, 0.f, 10.f, "%.2f",
                                   ImGuiSliderFlags_AlwaysClamp);
                ImGui::SliderFloat("tilt##wedge", &q.wedge_light_tilt_deg, -60.f, 60.f, "%.1f deg",
                                   ImGuiSliderFlags_AlwaysClamp);
                ImGui::SetItemTooltip("Tilt the light toward either end of the detector.");
                ImGui::PopItemWidth();
            }
            ImGui::EndDisabled();
            if (!ctx.cfg.enable_pbr || !cut) {
                ImGui::TextDisabled("Wedge light needs PBR and an angle or boolean cut.");
            }
            if (q.sky_model == SkyModel::Studio || (cut && q.wedge_light)) {
                ImGui::BeginDisabled(!ctx.cfg.enable_pbr);
                ImGui::Checkbox("cast shadows", &q.cast_shadows);
                ImGui::SetItemTooltip("The studio key and wedge light each cast shadows when "
                                      "active. Reflections stay lit.");
                ImGui::EndDisabled();
            }
        }
    }

    ImGui::End();
}

} // namespace nodehammer::viewer::ui
