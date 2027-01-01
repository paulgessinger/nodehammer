#include "compact_controls.hpp"

#include "event_panel.hpp"

#include <viewer/detector_tree.hpp>
#include <viewer/event_source.hpp>

#include <glm/trigonometric.hpp>
#include <imgui.h>

namespace nodehammer::viewer::ui {
namespace {

// Keep three equal touch targets per row even on narrow portrait screens.
float thirdWidth() {
    return (ImGui::GetContentRegionAvail().x - 2.f * ImGui::GetStyle().ItemSpacing.x) / 3.f;
}

bool button(const char *label, float width, bool selected = false) {
    ImGui::PushStyleVarX(ImGuiStyleVar_FramePadding, 3.f);
    if (selected) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
    }
    const bool pressed = ImGui::Button(label, {width, 44.f});
    if (selected) {
        ImGui::PopStyleColor();
    }
    ImGui::PopStyleVar();
    return pressed;
}

void cameraControls(const ViewerUiContext &ctx) {
    ImGui::SeparatorText("Camera");
    const float width = thirdWidth();
    const auto preset = [&](const char *label, float yaw, float pitch) {
        if (button(label, width)) {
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
    ImGui::Checkbox("Auto orbit", &ctx.cfg.auto_orbit);
}

void wedgeControls(Config &cfg, const UiActions &actions) {
    ImGui::SeparatorText("Wedge cut");
    const float width = thirdWidth();
    const bool was_capped = cfg.boolean_cut;
    if (button("Off", width, !cfg.boolean_cut && !cfg.angle_cut)) {
        cfg.boolean_cut = cfg.angle_cut = false;
    }
    ImGui::SameLine();
    if (button("Capped", width, cfg.boolean_cut)) {
        cfg.angle_cut = false;
        cfg.boolean_cut = true;
    }
    ImGui::SameLine();
    if (button("Open", width, !cfg.boolean_cut && cfg.angle_cut)) {
        cfg.boolean_cut = false;
        cfg.angle_cut = cfg.shader_angle_cut = true;
    }

    // Let the shader preview both angles while dragging. Only bake on release.
    bool committed = false;
    if (cfg.angle_cut || cfg.boolean_cut) {
        ImGui::SetNextItemWidth(-1.f);
        ImGui::SliderFloat("##start", &cfg.angle_cut_start_deg, 0.f, 360.f, "Start  %.0f deg",
                           ImGuiSliderFlags_NoInput);
        committed |= ImGui::IsItemDeactivatedAfterEdit();
        ImGui::SetNextItemWidth(-1.f);
        ImGui::SliderFloat("##end", &cfg.angle_cut_end_deg, 0.f, 360.f, "End  %.0f deg",
                           ImGuiSliderFlags_NoInput);
        committed |= ImGui::IsItemDeactivatedAfterEdit();
    }
    if (was_capped != cfg.boolean_cut || (cfg.boolean_cut && committed)) {
        actions.request_scene_rebuild();
    }
}

void backgroundControls(const ViewerUiContext &ctx, const UiActions &actions) {
    ImGui::SeparatorText("Background");
    const float width = thirdWidth();
    const auto current = ctx.quality.visibleBackground();
    const bool event_dark =
        ctx.events && ctx.events->current.source.valid() && ctx.events->dark_background;
    const char *sky = ctx.quality.sky_model == SkyModel::Studio ? "Studio" : "Sky";
    constexpr BackgroundSpec dark{BackgroundMode::Solid, kDefaultSolidBackgroundColor};
    constexpr BackgroundSpec white{BackgroundMode::Solid, {1.f, 1.f, 1.f}};
    ImGui::BeginDisabled(ctx.quality.debug_view != DebugView::Off);
    if (button(sky, width, !event_dark && current.mode == BackgroundMode::Sky)) {
        actions.set_background({BackgroundMode::Sky, current.color});
    }
    ImGui::SameLine();
    if (button("Dark", width, event_dark || current == dark)) {
        actions.set_background(dark);
    }
    ImGui::SameLine();
    if (button("White", width, !event_dark && current == white)) {
        actions.set_background(white);
    }
    ImGui::EndDisabled();
}

void geometryControls(const ViewerUiContext &ctx, const UiActions &actions) {
    if (ctx.events && !ctx.events->show_detector) {
        return;
    }
    ImGui::SeparatorText("Geometry");
    // Picking has already populated the tree if a selection exists. Don't build
    // a large hierarchy just because someone opened the camera controls.
    const auto *tree = ctx.geometry;
    if (!tree || tree->selection() == DetectorTree::none) {
        ImGui::TextDisabled("Tap a part to select it.");
        if (tree && button("Show all", -1.f)) {
            actions.geometry_action(GeometryAction::ShowAll, 0);
        }
        return;
    }
    const auto &selected = tree->rows().at(tree->selection());
    const bool merged = selected.owner != DetectorTree::none;
    const auto index = merged ? selected.owner : tree->selection();
    const auto &row = tree->rows().at(index);
    const auto name = row.name.empty() ? std::string_view{"(unnamed)"} : row.name;
    ImGui::TextWrapped("%s%.*s", merged ? "Merged group: " : "", static_cast<int>(name.size()),
                       name.data());
    const float width = thirdWidth();
    ImGui::BeginDisabled(!row.total);
    if (button(row.visible ? "Hide" : "Show", width)) {
        actions.geometry_action(GeometryAction::Toggle, index);
    }
    ImGui::SameLine();
    if (button("Isolate", width)) {
        actions.geometry_action(GeometryAction::Isolate, index);
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (button("Show all", width)) {
        actions.geometry_action(GeometryAction::ShowAll, 0);
    }
}

void eventControls(const ViewerUiContext &ctx, const UiActions &actions) {
    const bool loaded = ctx.events && ctx.events->current.source.valid();
    if (!loaded && !ctx.event_step && !ctx.cfg.live_events && ctx.event_connection_error.empty()) {
        return;
    }
    ImGui::SeparatorText("Events");
    ImGui::PushTextWrapPos();
    const bool live = renderLiveControls(ctx, actions);
    ImGui::PopTextWrapPos();
    if (!loaded) {
        return;
    }
    auto &view = *ctx.events;
    renderEventOrigin(ctx, actions);
    const auto count = view.source.size();
    const bool browse = !live && count > 1;
    const float width = thirdWidth();
    if (browse) {
        const auto target = view.loading_index.value_or(view.index);
        ImGui::Text("%s %zu / %zu", view.loading_index ? "Loading" : "Event", target + 1, count);
        ImGui::BeginDisabled(target == 0);
        if (button("Prev", width)) {
            actions.select_event(target - 1, view.current.world_scale);
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(target + 1 >= count);
        if (button("Next", width)) {
            actions.select_event(target + 1, view.current.world_scale);
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
    }
    if (button(browse ? "Frame" : "Frame event", browse ? width : -1.f)) {
        actions.frame_event();
    }
    if (ctx.has_detector && ImGui::Checkbox("Show detector", &view.show_detector)) {
        actions.event_style_changed();
    }
    renderCollisionControls(ctx, actions, live);
}

} // namespace

void renderCompactControls(const ViewerUiContext &ctx, const UiActions &actions) {
    eventControls(ctx, actions);
    if (ctx.has_scene) {
        cameraControls(ctx);
        if (ctx.has_detector) {
            wedgeControls(ctx.cfg, actions);
            geometryControls(ctx, actions);
        }
        backgroundControls(ctx, actions);
    }
    if (!ctx.build_error.empty()) {
        ImGui::TextWrapped("%s", ctx.build_error.c_str());
    }
    if (!ctx.viewer_locked && actions.open_archive && button("Open archive...", -1.f)) {
        actions.open_archive();
    }
    if (actions.begin_publish && button("Publish package...", -1.f)) {
        actions.begin_publish();
    }
}

} // namespace nodehammer::viewer::ui
