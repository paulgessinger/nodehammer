#include "viewer_ui.hpp"

#include "controls.hpp"
#include "debug_panel.hpp"
#include "event_panel.hpp"
#include "geometry_panel.hpp"
#include "icon_font.hpp"
#include "menu_bar.hpp"
#include "project_panel.hpp"
#include "selection_panel.hpp"
#include "status_ui.hpp"
#include "view_panel.hpp"

#include <viewer/camera.hpp>
#include <viewer/event_source.hpp>
#include <viewer/platform.hpp>
#include <viewer/project_fs.hpp>

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cfloat>
#include <utility>

namespace nodehammer::viewer::ui {
namespace {

constexpr const char *kHostName = "Nodehammer Dockspace Host";
constexpr const char *kDockspaceName = "NodehammerDockspace";
constexpr const char *kProjectWindowName = "Project";
constexpr const char *kStatusWindowName = "Status";
constexpr const char *kDebugWindowName = "Debug";
constexpr const char *kViewWindowName = "View";
constexpr float kDefaultSidebarWidth = 300.f;

void buildDefaultDockLayout(ImGuiID dockspace_id, const ImVec2 &size) {
    ImGui::DockBuilderRemoveNode(dockspace_id);
    ImGui::DockBuilderAddNode(dockspace_id, ImGuiDockNodeFlags_DockSpace);
    ImGui::DockBuilderSetNodeSize(dockspace_id, size);

    ImGuiID main_id = dockspace_id;
    const float sidebar_fraction = std::min(0.35f, 324.f / std::max(1.f, size.x));
    const ImGuiID project_id =
        ImGui::DockBuilderSplitNode(main_id, ImGuiDir_Left, sidebar_fraction, nullptr, &main_id);
    const ImGuiID right_stack_id = ImGui::DockBuilderSplitNode(
        main_id, ImGuiDir_Right, sidebar_fraction / (1.f - sidebar_fraction), nullptr, &main_id);

    ImGuiID middle_right_id = right_stack_id;
    const ImGuiID debug_id =
        ImGui::DockBuilderSplitNode(middle_right_id, ImGuiDir_Up, 0.25f, nullptr, &middle_right_id);
    const ImGuiID status_id = ImGui::DockBuilderSplitNode(middle_right_id, ImGuiDir_Down, 0.30f,
                                                          nullptr, &middle_right_id);

    ImGui::DockBuilderDockWindow(kProjectWindowName, project_id);
    ImGui::DockBuilderDockWindow("Events", project_id);
    ImGui::DockBuilderDockWindow("Geometry", project_id);
    ImGui::DockBuilderDockWindow(kDebugWindowName, debug_id);
    ImGui::DockBuilderDockWindow(kViewWindowName, middle_right_id);
    ImGui::DockBuilderDockWindow(kStatusWindowName, status_id);
    ImGui::DockBuilderFinish(dockspace_id);
}

ImGuiID dockspaceId() {
    // Match GetID(kDockspaceName) in the host, even when no host is drawn.
    return ImHashStr(kDockspaceName, 0, ImHashStr(kHostName));
}

void renderDockspace(UiState &state) {
    const ImGuiViewport *viewport = ImGui::GetMainViewport();
    const ImVec2 pos = viewport->WorkPos;
    const ImVec2 size = viewport->WorkSize;

    ImGui::SetNextWindowPos(pos);
    ImGui::SetNextWindowSize(size);
    ImGui::SetNextWindowViewport(viewport->ID);

    constexpr ImGuiWindowFlags kHostFlags =
        ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus |
        ImGuiWindowFlags_NoBackground;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.f, 0.f));
    ImGui::Begin(kHostName, nullptr, kHostFlags);
    ImGui::PopStyleVar(3);

    const ImGuiID dockspace_id = dockspaceId();
    if (!state.dockspace_built) {
        buildDefaultDockLayout(dockspace_id, size);
        state.dockspace_built = true;
    }

    ImGui::DockSpace(dockspace_id, ImVec2(0.f, 0.f), ImGuiDockNodeFlags_PassthruCentralNode);
    ImGui::End();
}

void renderDragOverlay(const ViewerUiContext &ctx) {
    if (!ctx.platform_window_state.drag_hover.active) {
        return;
    }

    const ImGuiViewport *viewport = ImGui::GetMainViewport();
    const float padding = 10.f;
    const ImVec2 min{viewport->WorkPos.x + padding, viewport->WorkPos.y + padding};
    const ImVec2 max{viewport->WorkPos.x + viewport->WorkSize.x - padding,
                     viewport->WorkPos.y + viewport->WorkSize.y - padding};
    auto *draw_list = ImGui::GetForegroundDrawList();
    const float rounding = 20.0f;
    draw_list->AddRectFilled(min, max, IM_COL32(80, 120, 180, 200), rounding);
    draw_list->AddRect(min, max, IM_COL32(130, 180, 255, 255), rounding, 0, 3.f);

    const char *message = ctx.platform_window_state.drag_hover.file_like
                              ? "Drop files to load them"
                              : "Drop supported scene files";
    ImFont *font = ImGui::GetFont();
    const float font_size = ImGui::GetFontSize() * 1.8f;
    const ImVec2 text_size = font->CalcTextSizeA(font_size, FLT_MAX, 0.f, message);
    const ImVec2 center{(min.x + max.x - text_size.x) * 0.5f, (min.y + max.y - text_size.y) * 0.5f};
    draw_list->AddText(font, font_size, {center.x + 1.f, center.y + 1.f}, IM_COL32(0, 0, 0, 180),
                       message);
    draw_list->AddText(font, font_size, center, IM_COL32(230, 240, 255, 255), message);
}

// Sync-to-URL window (web only): choose what steer to write into the address bar
// so a shared link reproduces the current screen, and whether to keep it live.
// [[maybe_unused]] — the call site is behind `if constexpr (kIsWeb)`, so on native
// this is compiled out and would otherwise warn as an unneeded internal decl.
[[maybe_unused]] void renderSyncPanel(UiState &state, const UiActions &actions) {
    if (!ImGui::Begin("Sync to URL", &state.show_sync)) {
        ImGui::End();
        return;
    }
    ImGui::TextWrapped("Write the current view into the address bar so a shared link opens on the "
                       "exact same screen. Content must be published (a viewer-mode archive) for a "
                       "recipient to see it.");
    ImGui::Separator();
    ImGui::Checkbox("Keep the URL live (continuous)", &state.url_sync_continuous);
    ImGui::TextDisabled("What to include:");
    ImGui::Checkbox("Camera", &state.url_sync_camera);
    ImGui::Checkbox("View toggles & cut", &state.url_sync_view);
    ImGui::Separator();
    if (ImGui::Button("Copy link now") && actions.sync_browser_url) {
        actions.sync_browser_url();
    }
    ImGui::SameLine();
    ImGui::TextDisabled("writes the URL");
    ImGui::End();
}

constexpr ImGuiWindowFlags overlay = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoDocking |
                                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                     ImGuiWindowFlags_NoFocusOnAppearing;

void viewPopup(const char *id, const char *label, UiState &state, const ViewerUiContext &ctx,
               const UiActions &actions, bool cut) {
    if (ImGui::Button(label)) {
        ImGui::OpenPopup(id);
    }
    const auto &vp = *ImGui::GetMainViewport();
    const float width = std::min(298.f, vp.WorkSize.x - 16.f);
    const auto pos = ImGui::GetWindowPos();
    const float x = std::clamp(ImGui::GetItemRectMin().x, vp.WorkPos.x + width * .5f,
                               vp.WorkPos.x + vp.WorkSize.x - width * .5f);
    ImGui::SetNextWindowPos({x, pos.y - 8.f}, ImGuiCond_Always, {.5f, 1.f});
    ImGui::SetNextWindowSizeConstraints({width, 0}, {width, std::max(80.f, vp.WorkSize.y - 110.f)});
    if (ImGui::BeginPopup(id)) {
        if (cut) {
            renderBasicCut(ctx, actions);
        } else {
            renderBasicView(ctx, actions);
        }
        ImGui::Separator();
        if (ImGui::TextLink(cut ? "Exact angles in Workspace" : "Rendering in Workspace")) {
            state.show_view = state.focus_view = true;
            state.setMode(DesktopMode::Advanced);
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

void renderToolbar(UiState &state, const ViewerUiContext &ctx, const UiActions &actions,
                   float sidebar) {
    const bool present = state.mode == DesktopMode::Kiosk;
    const auto &vp = *ImGui::GetMainViewport();
    const float available = vp.WorkSize.x - sidebar;
    ImGui::SetNextWindowPos(
        {vp.GetWorkCenter().x + sidebar * .5f, vp.WorkPos.y + vp.WorkSize.y - 16.f},
        ImGuiCond_Always, {.5f, 1.f});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {6, 6});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 10.f);
    ImGui::Begin("##viewport-tools", nullptr, overlay | ImGuiWindowFlags_AlwaysAutoResize);
    ImGui::PopStyleVar(2);

    const bool transport = ctx.events && ctx.events->current.source.valid() &&
                           !ctx.events->source.live && !ctx.event_step;
    if (transport && available > (present ? 420.f : 520.f)) {
        renderEventTransport(ctx, actions);
        ImGui::SameLine(0.f, 12.f);
    }

    if (present) {
        if (ctx.has_scene && available > 214.f) {
            if (ImGui::Button(ICON_FA_ROTATE_LEFT "  Reset")) {
                ctx.cfg.auto_orbit = false;
                ctx.camera = Camera{};
                actions.frame_scene();
            }
            ImGui::SameLine();
        }
        if (primaryButton("Explore  " ICON_FA_ANGLE_RIGHT)) {
            state.setMode(DesktopMode::Basic);
        }
        if (ImGui::IsWindowHovered() || (ImGui::IsWindowFocused() && ImGui::GetIO().NavVisible)) {
            state.last_activity = ImGui::GetTime();
        }
    } else {
        const bool narrow = available < 300.f;
        if (ImGui::Button(narrow ? ICON_FA_CROSSHAIRS : ICON_FA_CROSSHAIRS "  Frame")) {
            actions.frame_scene();
        }
        ImGui::SetItemTooltip("Frame scene");
        if (ctx.has_detector) {
            ImGui::SameLine();
            viewPopup("cut", narrow ? ICON_FA_CHART_PIE : ICON_FA_CHART_PIE "  Cut", state, ctx,
                      actions, true);
        }
        ImGui::SameLine();
        viewPopup("view", narrow ? ICON_FA_SLIDERS : ICON_FA_SLIDERS "  View", state, ctx, actions,
                  false);
        ImGui::SameLine();
        ImGui::BeginDisabled(!ctx.scene_uploaded || ctx.export_in_progress);
        if (ImGui::Button(ICON_FA_CAMERA)) {
            actions.export_png();
        }
        ImGui::SetItemTooltip("Export PNG");
        ImGui::EndDisabled();
    }
    ImGui::End();
}

void renderPresentation(UiState &state, const ViewerUiContext &ctx, const UiActions &actions) {
    const auto &io = ImGui::GetIO();
    const auto &vp = *ImGui::GetMainViewport();
    const double now = ImGui::GetTime();
    const bool active = io.MouseDelta.x != 0 || io.MouseDelta.y != 0 || ImGui::IsMouseClicked(0) ||
                        ImGui::IsKeyPressed(ImGuiKey_Tab);
    const float alpha = state.presentationAlpha(now, ctx.scene_uploaded, active);
    if (state.chamber) {
        return;
    }
    if (!ctx.scene_uploaded) {
        ImGui::SetNextWindowPos(vp.GetWorkCenter(), ImGuiCond_Always, {.5f, .5f});
        ImGui::SetNextWindowSizeConstraints(
            {260, 0}, {std::min(vp.WorkSize.x - 16.f, 420.f), vp.WorkSize.y * .7f});
        ImGui::Begin("##present-status", nullptr, overlay | ImGuiWindowFlags_AlwaysAutoResize);
        if (ctx.cfg.published_events && ctx.cfg.web_archive_url.empty() && !ctx.has_scene) {
            ImGui::TextDisabled(ctx.event_read_pending ? "Loading events…" : "No event to display");
        } else {
            renderProjectStatus(ctx);
        }
        ImGui::End();
    }
    if (alpha > 0) {
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
        renderToolbar(state, ctx, actions, 0);
        ImGui::PopStyleVar();
    }
}

void renderWelcome(const UiActions &actions) {
    const auto &vp = *ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp.GetWorkCenter(), ImGuiCond_Always, {.5f, .5f});
    const float width = std::min(416.f, vp.WorkSize.x - 16.f);
    ImGui::SetNextWindowSizeConstraints({width, 0}, {width, vp.WorkSize.y - 16.f});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {20, 20});
    ImGui::Begin("##welcome", nullptr, overlay | ImGuiWindowFlags_AlwaysAutoResize);
    ImGui::PopStyleVar();
    heading("Open a detector");
    ImGui::TextWrapped("Drop a .nhproj archive here, or open a .toml configuration with its .nhb "
                       "or .nhb.zst geometry.");
    ImGui::Spacing();
    if (primaryButton("Open archive…")) {
        actions.open_archive();
    }
    ImGui::SameLine();
    if (ImGui::Button("Files…")) {
        actions.open_file_picker();
    }
    if constexpr (!platform::kIsWeb) {
        ImGui::SameLine();
        if (ImGui::Button("Folder…")) {
            actions.open_folder_picker();
        }
    }
    ImGui::Spacing();
    ImGui::Separator();
    heading("Events only");
    if (ImGui::Button("Open events…")) {
        actions.pick_events("auto", std::nullopt);
    }
    ImGui::SameLine();
    if (ImGui::Button("ODD demo")) {
        actions.demo_events();
    }
    ImGui::End();
}

void renderExplore(UiState &state, const ViewerUiContext &ctx, const UiActions &actions) {
    state.updateExploreTab(ctx.has_detector);
    const bool welcome = !ctx.has_scene && !ctx.can_close_project && !ctx.viewer_locked &&
                         !ctx.archive_fetch_pending && !ctx.build_in_progress &&
                         ctx.build_error.empty() && !ctx.cfg.live_events && !ctx.event_step &&
                         !actions.resolve_format && !actions.cancel_event_load &&
                         state.tab != ExploreTab::Events &&
                         (!ctx.project || ctx.project->list("").empty());
    renderLoadingScreen(state, ctx, welcome);
    if (welcome) {
        renderWelcome(actions);
        return;
    }
    const auto &vp = *ImGui::GetMainViewport();
    const float width = std::min(kDefaultSidebarWidth, vp.WorkSize.x);
    const bool narrow = vp.WorkSize.x < width + 170.f;
    ImGui::SetNextWindowPos(vp.WorkPos);
    ImGui::SetNextWindowSize({width, vp.WorkSize.y - (narrow && ctx.has_scene ? 62.f : 0.f)});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.f);
    ImGui::Begin("##explore", nullptr, overlay);
    ImGui::PopStyleVar();
    constexpr const char *tabs[] = {"Project", "Events", "Detector"};
    int tab = static_cast<int>(state.tab);
    if (segmented("section", tab, std::span(tabs).first(ctx.has_detector ? 3 : 2))) {
        state.tab = static_cast<ExploreTab>(tab);
    }
    ImGui::Separator();
    ImGui::PushID(tab);
    const bool detector = state.tab == ExploreTab::Detector;
    const float footer = detector ? 0.f : ImGui::GetFrameHeightWithSpacing();
    if (ImGui::BeginChild("##section", {0, -footer})) {
        switch (state.tab) {
        case ExploreTab::Project:
            renderProjectStatus(ctx);
            renderBasicProject(ctx, actions);
            break;
        case ExploreTab::Events:
            renderBasicEvents(ctx, actions);
            break;
        case ExploreTab::Detector:
            renderHierarchy(state, ctx, actions);
            break;
        }
    }
    ImGui::EndChild();
    ImGui::PopID();
    const bool events = state.tab == ExploreTab::Events;
    if (!detector &&
        ImGui::TextLink(events ? "Event settings in Workspace" : "Project in Workspace")) {
        if (events) {
            state.show_events = true;
        } else {
            state.show_project = state.focus_project = true;
        }
        state.setMode(DesktopMode::Advanced);
    }
    ImGui::End();
    if (ctx.has_scene) {
        renderToolbar(state, ctx, actions, narrow ? 0.f : width);
    }
}

void renderWorkspace(UiState &state, const ViewerUiContext &ctx, const UiActions &actions) {
    renderDockspace(state);

    if (state.show_project) {
        renderProjectPanel(&state.show_project, ctx, actions);
    }
    if (state.show_events) {
        renderEventPanel(&state.show_events, ctx, actions);
    }
    if (state.show_geometry && ctx.has_detector) {
        renderGeometryPanel(state, ctx, actions);
    }
    if (state.show_status) {
        renderStatusWindow(&state.show_status, ctx, actions);
    }
    if (state.show_view) {
        renderViewPanel(&state.show_view, ctx, actions);
    }
    if (state.show_debug) {
        renderDebugPanel(&state.show_debug, ctx, actions);
    }
    // Resolve focus after all dock tabs have been submitted. On the first
    // Workspace frame a later appearing tab can steal SetNextWindowFocus.
    if (state.show_project && std::exchange(state.focus_project, false)) {
        ImGui::SetWindowFocus(kProjectWindowName);
    }
    if (state.show_events && std::exchange(state.focus_events, false)) {
        ImGui::SetWindowFocus("Events");
    }
    if (ctx.has_detector && state.show_geometry && std::exchange(state.focus_geometry, false)) {
        ImGui::SetWindowFocus("Geometry");
    }
    if (state.show_view && std::exchange(state.focus_view, false)) {
        ImGui::SetWindowFocus(kViewWindowName);
    }
}

} // namespace

bool hasViewerDockspace() { return ImGui::DockBuilderGetNode(dockspaceId()) != nullptr; }

void renderViewerUi(UiState &state, const ViewerUiContext &ctx, const UiActions &actions) {
    if constexpr (platform::kIsWeb) {
        if (state.compact) {
            state.chamber.reset();
            if (state.dockspace_built) {
                ImGui::DockSpace(dockspaceId(), {}, ImGuiDockNodeFlags_KeepAliveOnly);
            }
            renderCompactUi(state, ctx, actions);
            return;
        }
    }

    if (ctx.has_scene && !ImGui::GetIO().WantTextInput &&
        !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup) &&
        ImGui::Shortcut(ImGuiKey_H, ImGuiInputFlags_RouteGlobal)) {
        state.setMode(state.mode == DesktopMode::Kiosk ? state.previous_mode : DesktopMode::Kiosk);
    }
    if (auto *native = ctx.platform_window_state.native_menu) {
        native->render(state, ctx, actions);
    } else if (state.mode != DesktopMode::Kiosk) {
        renderMenuBar(state, ctx, actions);
    }
    if (state.mode != DesktopMode::Advanced && state.dockspace_built) {
        // Keep the saved docking tree, without submitting windows over the scene.
        ImGui::DockSpace(dockspaceId(), {}, ImGuiDockNodeFlags_KeepAliveOnly);
    }
    if (state.mode == DesktopMode::Kiosk) {
        renderLoadingScreen(state, ctx, false);
        renderPresentation(state, ctx, actions);
        return;
    }
    const auto &vp = *ImGui::GetMainViewport();
    float scene_right = vp.WorkPos.x + vp.WorkSize.x;
    if (state.mode == DesktopMode::Advanced) {
        state.chamber.reset();
        renderWorkspace(state, ctx, actions);
        if (const auto *center = ImGui::DockBuilderGetCentralNode(dockspaceId())) {
            scene_right = center->Pos.x + center->Size.x;
        }
    } else {
        renderExplore(state, ctx, actions);
    }
    renderSelectionPanel(state, ctx, actions, scene_right);
    if constexpr (platform::kIsWeb) {
        if (state.show_sync) {
            renderSyncPanel(state, actions);
        }
    }

    if (!ctx.viewer_locked && !ctx.archive_fetch_pending) {
        renderDragOverlay(ctx);
    }
}

} // namespace nodehammer::viewer::ui
