#include "viewer_ui.hpp"

#include "compact_controls.hpp"
#include "icon_font.hpp"

#include <viewer/build_session.hpp>
#include <viewer/event_source.hpp>
#include <viewer/project_fs.hpp>
#include <viewer/scene_renderer.hpp>

#include <imgui.h>

#include <algorithm>

namespace nodehammer::viewer::ui {
namespace {
constexpr ImGuiWindowFlags kOverlay = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoDocking |
                                      ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                      ImGuiWindowFlags_NoFocusOnAppearing;

void toolbar(UiState &state, const ViewerUiContext &ctx, const UiActions &actions) {
    const auto &viewport = *ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(
        {viewport.Pos.x + viewport.Size.x * 0.5f, viewport.Pos.y + viewport.Size.y - 16.f},
        ImGuiCond_Always, {0.5f, 1.f});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {6.f, 6.f});
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {4.f, 0.f});
    ImGui::Begin("##compact_toolbar", nullptr, kOverlay | ImGuiWindowFlags_AlwaysAutoResize);
    ImGui::PushStyleColor(ImGuiCol_Button, {0.12f, 0.35f, 0.49f, 1.f});
    if (ImGui::Button(ICON_FA_SLIDERS "  Controls", {128.f, 46.f})) {
        state.sheet_open = true;
    }
    ImGui::PopStyleColor();
    if (ctx.has_scene) {
        ImGui::SameLine();
        if (ImGui::Button(ICON_FA_ROTATE_LEFT "  Reset", {94.f, 46.f})) {
            ctx.cfg.auto_orbit = false;
            ctx.camera = Camera{};
            actions.frame_scene();
        }
        ImGui::SameLine();
        ImGui::PushFont(nullptr, 23.f);
        if (ImGui::Button(ICON_FA_EXPAND, {46.f, 46.f})) {
            state.controls_hidden = true;
        }
        ImGui::PopFont();
        if (ImGui::GetIO().MouseSource != ImGuiMouseSource_TouchScreen) {
            ImGui::SetItemTooltip("Hide controls. Tap the scene to restore.");
        }
    }
    ImGui::End();
    ImGui::PopStyleVar(2);
}

void sheet(UiState &state, const ViewerUiContext &ctx, const UiActions &actions) {
    const auto &viewport = *ImGui::GetMainViewport();
    const float width = std::min(viewport.Size.x - 16.f, 500.f);
    const float height =
        std::min({viewport.Size.y - 24.f, 560.f, std::max(340.f, viewport.Size.y * 0.72f)});
    ImGui::SetNextWindowPos(
        {viewport.Pos.x + viewport.Size.x * 0.5f, viewport.Pos.y + viewport.Size.y - 8.f},
        ImGuiCond_Always, {0.5f, 1.f});
    ImGui::SetNextWindowSize({width, height});
    ImGui::Begin("##compact_sheet", nullptr, kOverlay);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("View controls");
    ImGui::SameLine(width - ImGui::GetStyle().WindowPadding.x - 76.f);
    if (ImGui::Button("Done", {76.f, 44.f})) {
        state.sheet_open = false;
    }

    // Keep Done reachable in landscape even when all the controls are open.
    if (ImGui::BeginChild("##options")) {
        renderCompactControls(ctx, actions);
        ImGui::SeparatorText("Layout");
        if (ImGui::Button("Use desktop layout", {-1.f, 44.f})) {
            ctx.cfg.compact_ui = false;
            state.sheet_open = false;
        }
        ImGui::PushTextWrapPos();
        ImGui::TextDisabled("Return via Web > Compact controls.");
        ImGui::PopTextWrapPos();
    }
    ImGui::EndChild();
    ImGui::End();
}

void emptyState(const ViewerUiContext &ctx, const UiActions &actions) {
    const auto &viewport = *ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport.GetCenter(), ImGuiCond_Always, {0.5f, 0.5f});
    ImGui::Begin("##compact_status", nullptr, kOverlay | ImGuiWindowFlags_AlwaysAutoResize);
    if (!ctx.build_error.empty()) {
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + std::min(360.f, viewport.Size.x - 56.f));
        ImGui::TextUnformatted(ctx.build_error.c_str());
        ImGui::PopTextWrapPos();
    } else if (!ctx.scene_renderer.uploadError().empty() ||
               ctx.build_session.phase() == BuildPhase::Error ||
               (ctx.project && ctx.project->status() == ProjectFsStatus::Error)) {
        ImGui::TextUnformatted("Could not load scene");
    } else if (ctx.build_session.phase() == BuildPhase::WaitingForUser ||
               (ctx.archive_dirty && ctx.build_session.phase() == BuildPhase::Idle)) {
        ImGui::TextUnformatted("Check files in desktop layout");
    } else if (ctx.events && ctx.events->current.source.valid() &&
               ctx.cfg.web_archive_url.empty() && !ctx.has_scene && !ctx.build_in_progress) {
        ImGui::TextUnformatted("No visible event objects");
    } else if (ctx.has_scene) {
        ImGui::TextUnformatted("Uploading scene...");
    } else if (ctx.build_in_progress) {
        ImGui::TextUnformatted("Building scene...");
    } else if (ctx.archive_fetch_pending || ctx.cfg.published_events) {
        ImGui::TextUnformatted("Loading project...");
    } else if (ctx.cfg.live_events) {
        ImGui::TextUnformatted("Waiting for events...");
    } else if (ImGui::Button("Open archive...", {180.f, 46.f})) {
        actions.open_archive();
    }
    ImGui::End();
}
} // namespace

void renderCompactUi(UiState &state, const ViewerUiContext &ctx, const UiActions &actions) {
    if (state.controls_hidden) {
        return;
    }
    ImGui::PushFont(state.compact_font, 17.f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {14.f, 12.f});
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {10.f, 12.f});
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {10.f, 10.f});
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 10.f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 16.f);
    ImGui::PushStyleVar(ImGuiStyleVar_GrabMinSize, 20.f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, {0.055f, 0.085f, 0.12f, 0.97f});
    ImGui::PushStyleColor(ImGuiCol_Border, {0.65f, 0.80f, 0.94f, 0.23f});
    ImGui::PushStyleColor(ImGuiCol_Button, {0.145f, 0.19f, 0.24f, 1.f});
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, {0.19f, 0.4f, 0.52f, 1.f});
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, {0.05f, 0.43f, 0.60f, 1.f});
    ImGui::PushStyleColor(ImGuiCol_TextDisabled, {0.64f, 0.71f, 0.78f, 1.f});
    if (state.sheet_open) {
        sheet(state, ctx, actions);
    } else {
        if (!ctx.scene_uploaded) {
            emptyState(ctx, actions);
        }
        toolbar(state, ctx, actions);
    }
    ImGui::PopStyleColor(6);
    ImGui::PopStyleVar(6);
    ImGui::PopFont();
}

} // namespace nodehammer::viewer::ui
