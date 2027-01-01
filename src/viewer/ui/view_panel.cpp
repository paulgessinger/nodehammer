#include "view_panel.hpp"

#include "../ibl.hpp"
#include "../scene_renderer.hpp"
#include "controls.hpp"
#include <viewer/backend_caps.hpp>
#include <viewer/camera.hpp>
#include <viewer/event_source.hpp>
#include <viewer/render_quality.hpp>

#include <glm/geometric.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <format>
#include <string>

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

void readout(const char *label, const std::string &value) {
    const float value_x = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x -
                          ImGui::CalcTextSize(value.c_str()).x;
    const float min_x =
        ImGui::GetCursorPosX() + ImGui::CalcTextSize(label).x + ImGui::GetStyle().ItemSpacing.x;
    ImGui::TextDisabled("%s", label);
    if (value_x >= min_x) {
        ImGui::SameLine(value_x);
    }
    ImGui::TextUnformatted(value.c_str());
}

void cameraPresets(const ViewerUiContext &ctx) {
    const float width =
        (ImGui::GetContentRegionAvail().x - 2.f * ImGui::GetStyle().ItemSpacing.x) / 3.f;
    const auto preset = [&](const char *name, float yaw, float pitch) {
        if (ImGui::Button(name, {width, 0.f})) {
            ctx.cfg.auto_orbit = false;
            ctx.camera.yaw = glm::radians(yaw);
            ctx.camera.pitch = glm::radians(pitch);
            ctx.camera.sanitize();
        }
    };
    preset("Front", 0.f, 0.f);
    ImGui::SameLine();
    preset("Side", 90.f, 0.f);
    ImGui::SameLine();
    preset("Top", 0.f, 89.f);
}

void cameraControls(const ViewerUiContext &ctx, bool advanced) {
    heading("Camera");
    const char *projections[] = {"Perspective", "Orthographic"};
    int projection = ctx.camera.projection == ProjectionMode::Orthographic ? 1 : 0;
    if (segmented("projection", projection, projections)) {
        ctx.camera.projection =
            projection == 0 ? ProjectionMode::Perspective : ProjectionMode::Orthographic;
    }
    if (!advanced) {
        cameraPresets(ctx);
    }
    toggle("Auto orbit", ctx.cfg.auto_orbit);
    if (advanced || ctx.cfg.auto_orbit) {
        slider("Speed", ctx.cfg.auto_orbit_speed_deg, -90.f, 90.f, "%.1f°/s");
    }
}

void cameraDetails(const ViewerUiContext &ctx, const UiActions &actions) {
    const bool can_close = ctx.can_close_project && actions.close_project;
    const float half = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * .5f;
    const bool split = can_close && half >= ImGui::CalcTextSize("Close project").x +
                                                2.f * ImGui::GetStyle().FramePadding.x;
    const ImVec2 size{split ? half : -1.f, 30.f};
    if (primaryButton("Frame scene", size) && actions.frame_scene) {
        actions.frame_scene();
    }
    if (can_close) {
        if (split) {
            ImGui::SameLine();
        }
        if (ImGui::Button("Close project", size)) {
            actions.close_project();
        }
    }

    if (ImGui::TreeNode("Camera details")) {
        readout("Yaw", std::format("{:.1f}°", glm::degrees(ctx.camera.yaw)));
        readout("Pitch", std::format("{:.1f}°", glm::degrees(ctx.camera.pitch)));
        readout("Distance", std::format("{:.2f}", ctx.camera.distance));
        readout("Near plane", std::format("{:.3f}", ctx.camera.near_plane));
        readout("Far plane", std::format("{:.1f}", ctx.camera.far_plane));
        ImGui::TreePop();
    }
}

// Negative widths reserve room for the label as the dock is resized.
float fieldWidth(const char *widest_label) {
    return -ImGui::CalcTextSize(widest_label).x - ImGui::GetStyle().ItemInnerSpacing.x;
}

bool angleInput(const char *label, float &angle) {
    ImGui::SetNextItemWidth(fieldWidth("Start (deg)"));
    if (ImGui::InputFloat(label, &angle, 1.f, 15.f, "%.1f")) {
        angle = wrapDegrees(angle);
    }
    return ImGui::IsItemDeactivatedAfterEdit();
}

// The detector's azimuth increases from +X toward +Y. Screen Y points down.
ImVec2 dialPoint(ImVec2 center, float radius, float degrees) {
    const float angle = glm::radians(degrees);
    return {center.x + radius * std::cos(angle), center.y - radius * std::sin(angle)};
}

bool dragCutDial(ImVec2 center, float radius, float &start, float &end) {
    // Keep the original angles with the popup. A drag can cross zero repeatedly
    // without accumulating rounding error or switching handles.
    auto &state = *ImGui::GetStateStorage();
    const auto start_id = ImGui::GetID("##dialStart");
    const auto end_id = ImGui::GetID("##dialEnd");
    if (ImGui::IsItemActivated()) {
        state.SetFloat(start_id, start);
        state.SetFloat(end_id, end);
    }
    const bool released = ImGui::IsItemDeactivated();
    if (!ImGui::IsItemActive() && !released) {
        return false;
    }
    const float a = state.GetFloat(start_id, start);
    const float b = state.GetFloat(end_id, end);
    const ImVec2 mouse = ImGui::GetMousePos();
    const ImVec2 delta = ImGui::GetMouseDragDelta(ImGuiMouseButton_Left, 1.f);
    const ImVec2 origin{mouse.x - delta.x, mouse.y - delta.y};
    const auto distance = [origin](ImVec2 p) { return std::hypot(origin.x - p.x, origin.y - p.y); };
    const auto angle = [center](ImVec2 p) {
        return glm::degrees(std::atan2(center.y - p.y, p.x - center.x));
    };
    if (delta.x == 0.f && delta.y == 0.f) {
        // Returning to the exact press position cancels the edit.
        start = a;
        end = b;
    } else if (std::hypot(mouse.x - center.x, mouse.y - center.y) > 4.f) {
        const float to_start = distance(dialPoint(center, radius, a));
        const float to_end = distance(dialPoint(center, radius, b));
        if (std::min(to_start, to_end) <= 15.f) {
            const float value = angle(mouse);
            const float snap = 15.f * std::round(value / 15.f);
            float &handle = to_start < to_end ? start : end;
            handle = wrapDegrees(std::abs(value - snap) < 3.f ? snap : value);
        } else if (distance(center) <= radius && distance(center) > 4.f) {
            const float rotation = angle(mouse) - angle(origin);
            start = wrapDegrees(a + rotation);
            end = wrapDegrees(b + rotation);
        }
    }
    return released && (start != a || end != b);
}

bool cutDial(float &start, float &end, bool enabled) {
    const float width = ImGui::GetContentRegionAvail().x;
    const float radius = std::clamp(width * .28f, 32.f, 68.f);
    const float height = 2.f * (radius + 11.f + ImGui::GetFontSize());
    const auto pos = ImGui::GetCursorScreenPos();
    const ImVec2 center{pos.x + width * .5f, pos.y + height * .5f};
    bool committed = false;
    if (enabled) {
        ImGui::InvisibleButton("##azimuth", {width, height});
        committed = dragCutDial(center, radius, start, end);
        ImGui::SetItemTooltip("Drag a handle to change the opening, or drag inside to rotate it.");
    } else {
        ImGui::Dummy({width, height});
    }

    auto &draw = *ImGui::GetWindowDrawList();
    const auto accent = ImGui::GetColorU32(ImGuiCol_CheckMark);
    const float opening = enabled ? wrapDegrees(end - start) : 0.f;
    // Draw the retained material clockwise from the start boundary, leaving
    // the counterclockwise sector empty. Equal angles mean no material is cut.
    const auto ring = [&](float r, float thickness, ImU32 color) {
        if (opening == 0.f) {
            draw.AddCircle(center, r * radius, color, 0, thickness * radius);
        } else {
            draw.PathArcTo(center, r * radius, glm::radians(-start),
                           glm::radians(360.f - opening - start));
            draw.PathStroke(color, thickness * radius);
        }
    };
    ring(.16f, .18f, IM_COL32(91, 134, 176, 255));
    ring(.35f, .12f, IM_COL32(123, 129, 180, 255));
    ring(.57f, .23f, IM_COL32(166, 142, 136, 255));
    ring(.84f, .20f, IM_COL32(138, 128, 106, 255));
    if (enabled) {
        if (opening > 0.f) {
            draw.PathArcTo(center, radius, glm::radians(-end), glm::radians(opening - end));
            draw.PathStroke(accent, 2.f);
        }
        for (const float degrees : {start, end}) {
            const auto handle = dialPoint(center, radius, degrees);
            draw.AddLine(dialPoint(center, 4.f, degrees), handle, accent, 1.5f);
            draw.AddCircleFilled(handle, 7.f, accent);
            draw.AddCircleFilled(handle, 4.5f, ImGui::GetColorU32(ImGuiCol_Text));
        }
    }
    const auto label = [&](const char *text, float x, float y) {
        const auto size = ImGui::CalcTextSize(text);
        const ImVec2 p{center.x + x * (radius + 11.f + size.x * .5f) - size.x * .5f,
                       center.y + y * (radius + 11.f + size.y * .5f) - size.y * .5f};
        draw.AddText(p, ImGui::GetColorU32(ImGuiCol_TextDisabled), text);
    };
    label("0°", 1.f, 0.f);
    label("90°", 0.f, -1.f);
    label("180°", -1.f, 0.f);
    label("270°", 0.f, 1.f);
    return committed;
}

void wedgeControls(Config &cfg, const UiActions &actions, bool advanced) {
    const bool was_boolean = cfg.boolean_cut;
    // An instance cut rejects complete objects. Shader clipping additionally
    // slices objects crossing the boundary. Preserve this choice across modes.
    const char *open = advanced ? (cfg.shader_angle_cut ? "Shader" : "Instances") : "Open";
    const char *methods[] = {"Off", advanced ? "Boolean" : "Capped", open};
    int method = cfg.boolean_cut ? 1 : cfg.angle_cut ? 2 : 0;
    if (segmented("cut", method, methods)) {
        cfg.boolean_cut = method == 1;
        cfg.angle_cut = method == 2;
        if (!advanced && cfg.angle_cut) {
            cfg.shader_angle_cut = true;
        }
    }
    ImGui::SetItemTooltip("%s rebuilds the detector with closed cut faces.",
                          advanced ? "Boolean" : "Capped");

    bool committed = false;
    if (!advanced) {
        committed = cutDial(cfg.angle_cut_start_deg, cfg.angle_cut_end_deg, method != 0);
    }
    if (advanced || method != 0) {
        ImGui::BeginDisabled(method == 0);
        slider("Start", cfg.angle_cut_start_deg, 0.f, 360.f, "%.1f°");
        committed |= ImGui::IsItemDeactivatedAfterEdit();
        slider("End", cfg.angle_cut_end_deg, 0.f, 360.f, "%.1f°");
        committed |= ImGui::IsItemDeactivatedAfterEdit();
        ImGui::EndDisabled();
    } else {
        ImGui::TextDisabled("Choose Capped to cut away a wedge.");
    }

    if (advanced && ImGui::TreeNode("Exact angles and clipping")) {
        committed |= angleInput("Start (deg)", cfg.angle_cut_start_deg);
        committed |= angleInput("End (deg)", cfg.angle_cut_end_deg);
        ImGui::BeginDisabled(cfg.boolean_cut);
        toggle("Shader clipping", cfg.shader_angle_cut);
        ImGui::SetItemTooltip("Clip objects crossing the cut boundary. When off, only whole "
                              "instances inside the wedge are hidden.");
        ImGui::EndDisabled();
        ImGui::TreePop();
    }

    // The shader previews a Boolean cut while dragging. Only bake on commit.
    if ((was_boolean != cfg.boolean_cut || (cfg.boolean_cut && committed)) &&
        actions.request_scene_rebuild) {
        actions.request_scene_rebuild();
    }
}

void sceneReadouts(const ViewerUiContext &ctx) {
    heading("Scene");
    if (ctx.has_detector) {
        readout("Meshes", std::to_string(ctx.scene_renderer.meshAssetCount()));
        readout("Nodes", std::to_string(ctx.scene_renderer.nodeCount()));
        readout("Triangles", std::to_string(ctx.scene_renderer.triangleCount()));
        if (ImGui::TreeNode("Frame statistics")) {
            const auto fs = ctx.scene_renderer.lastFrameStats();
            readout("Draw calls", std::to_string(fs.draw_calls));
            if (fs.indirect_draw_calls) {
                readout("Indirect draws", std::to_string(fs.indirect_draw_calls));
                readout("Instances before occlusion", std::to_string(fs.instances));
                readout("Triangles before occlusion", std::to_string(fs.triangles));
            } else {
                readout("Instances", std::to_string(fs.instances));
                readout("Triangles per frame", std::to_string(fs.triangles));
            }
            ImGui::TreePop();
        }
    } else {
        readout("Event draws", std::to_string(ctx.event_draws));
        readout("Instances", std::to_string(ctx.event_instances));
    }
}

void backgroundPresets(const ViewerUiContext &ctx, const UiActions &actions) {
    const auto current = ctx.quality.visibleBackground();
    const bool event_dark =
        ctx.events && ctx.events->current.source.valid() && ctx.events->dark_background;
    const char *sky = ctx.quality.sky_model == SkyModel::Studio ? "Studio" : "Sky";
    const char *labels[] = {sky, "Dark", "White"};
    constexpr BackgroundSpec dark{BackgroundMode::Solid, kDefaultSolidBackgroundColor};
    constexpr BackgroundSpec white{BackgroundMode::Solid, {1.f, 1.f, 1.f}};
    // A custom solid color set in Advanced has no matching preset.
    int choice = -1;
    if (event_dark || current == dark) {
        choice = 1;
    } else if (current == white) {
        choice = 2;
    } else if (current.mode == BackgroundMode::Sky) {
        choice = 0;
    }
    ImGui::BeginDisabled(ctx.quality.debug_view != DebugView::Off);
    heading("Background");
    if (segmented("background", choice, labels)) {
        const BackgroundSpec presets[] = {{BackgroundMode::Sky, current.color}, dark, white};
        actions.set_background(presets[choice]);
    }
    ImGui::EndDisabled();
}

} // namespace

void renderBasicView(const ViewerUiContext &ctx, const UiActions &actions) {
    if (!ctx.has_scene) {
        ImGui::TextDisabled("No scene loaded");
        return;
    }

    cameraControls(ctx, false);
    ImGui::Separator();
    if (actions.set_background) {
        backgroundPresets(ctx, actions);
    }
    toggle("PBR lighting", ctx.cfg.enable_pbr);
}

void renderBasicCut(const ViewerUiContext &ctx, const UiActions &actions) {
    if (ctx.has_detector) {
        wedgeControls(ctx.cfg, actions, false);
    } else {
        ImGui::TextDisabled("No detector loaded");
    }
}

void renderViewPanel(bool *open, const ViewerUiContext &ctx, const UiActions &actions) {
    if (!ImGui::Begin("View", open)) {
        ImGui::End();
        return;
    }
    if (!ctx.has_scene) {
        ImGui::TextDisabled("No scene loaded");
        ImGui::End();
        return;
    }
    cameraControls(ctx, true);
    cameraDetails(ctx, actions);
    if (ctx.has_detector) {
        ImGui::Separator();
        heading("Wedge cut");
        wedgeControls(ctx.cfg, actions, true);
    }
    ImGui::Separator();
    heading("Rendering");
    toggle("PBR lighting", ctx.cfg.enable_pbr);
    const char *items[] = {"Automatic", "Always", "Never"};
    int current = static_cast<int>(ctx.cfg.cull);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Backface culling");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-1.f);
    if (ImGui::Combo("##culling", &current, items, IM_ARRAYSIZE(items))) {
        ctx.cfg.cull = static_cast<CullOverride>(current);
    }
    ImGui::SetItemTooltip("Automatic uses the material's double-sided setting.");
    ImGui::Separator();
    sceneReadouts(ctx);
    ImGui::Spacing();

    if (ImGui::CollapsingHeader("Render Quality")) {
        ImGui::PushItemWidth(fieldWidth("scale memory budget"));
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
                ImGui::PushItemWidth(fieldWidth("prefilter start distance x"));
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
                ImGui::PopItemWidth();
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
        ImGui::PopItemWidth();
    }

    if (ImGui::CollapsingHeader("Screenshot")) {
        // High-res PNG export: render the frame at output × supersample with all
        // quality settings maxed, then box-downscale to the output size. The
        // output dimensions also set the exported frame's aspect ratio.
        PngExportSettings &ex = ctx.export_settings;
        ImGui::PushItemWidth(fieldWidth("supersample"));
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
        ImGui::PopItemWidth();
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
        const char *kSkyModelLabels[] = {"gradient (legacy)", "Nishita (atmospheric)", "Studio"};
        int sky_idx = static_cast<int>(q.sky_model);
        ImGui::SetNextItemWidth(fieldWidth("sky model"));
        if (ImGui::Combo("sky model", &sky_idx, kSkyModelLabels, IM_ARRAYSIZE(kSkyModelLabels))) {
            q.sky_model = static_cast<SkyModel>(sky_idx);
        }

        if (q.sky_model == SkyModel::Studio) {
            // Rotate the baked environment at shading time so the controls respond
            // immediately without triggering the debounced sky bake.
            ImGui::BeginDisabled(!ctx.cfg.enable_pbr);
            ImGui::PushItemWidth(fieldWidth("intensity"));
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
            ImGui::PushItemWidth(fieldWidth("ground albedo"));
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
            ImGui::PopItemWidth();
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
                ImGui::PushItemWidth(fieldWidth("intensity"));
                ImGui::SliderFloat("intensity##wedge", &q.wedge_light_intensity, 0.f, 10.f, "%.2f",
                                   ImGuiSliderFlags_AlwaysClamp);
                ImGui::SliderFloat("tilt##wedge", &q.wedge_light_tilt_deg, -60.f, 60.f, "%.1f deg",
                                   ImGuiSliderFlags_AlwaysClamp);
                ImGui::SetItemTooltip("Tilt the light toward either end of the detector.");
                ImGui::PopItemWidth();
            }
            ImGui::EndDisabled();
            if (!ctx.cfg.enable_pbr || !cut) {
                ImGui::PushTextWrapPos();
                ImGui::TextDisabled("Wedge light needs PBR and an angle or boolean cut.");
                ImGui::PopTextWrapPos();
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
