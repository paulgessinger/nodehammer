#include "menu_bar.hpp"

#include "controls.hpp"
#include "icon_font.hpp"

#include <viewer/event_source.hpp>
#include <viewer/platform.hpp>

#include <imgui.h>

#include <algorithm>

namespace nodehammer::viewer::ui {

void renderMenuBar(UiState &state, const ViewerUiContext &ctx, const UiActions &actions) {
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {8.f, 10.f});
    const bool visible = ImGui::BeginMainMenuBar();
    ImGui::PopStyleVar();
    if (!visible) {
        return;
    }

    const bool advanced = state.mode == DesktopMode::Advanced;
    const bool wide = ImGui::GetWindowWidth() >= 640.f;
    const bool split = !advanced && wide;
    if (!advanced && wide) {
        ImGui::TextDisabled(ICON_FA_CUBE "  %s", ctx.viewer_locked ? "Published" : "nodehammer");
    }
    const bool file_menu = ImGui::BeginMenu(split ? "Open" : "File");
    if (file_menu) {
        if (ctx.viewer_locked) {
            ImGui::TextDisabled("Download the archive to edit a copy.");
        }
        ImGui::BeginDisabled(ctx.viewer_locked || ctx.archive_fetch_pending);
        if (ImGui::MenuItem("Open files...") && actions.open_file_picker) {
            actions.open_file_picker();
        }
        if constexpr (!platform::kIsWeb) {
            if (ImGui::MenuItem("Open folder...") && actions.open_folder_picker) {
                actions.open_folder_picker();
            }
        }
        // Open archive is cross-platform: native picks a `.nhproj` path; web opens
        // a `.nhproj`'s bytes into a working set (App::openArchiveFromBytes).
        if (ImGui::MenuItem("Open archive...") && actions.open_archive) {
            actions.open_archive();
        }
        ImGui::EndDisabled();
        if (!ctx.cfg.live_events && !ctx.event_step && actions.pick_events) {
            ImGui::Separator();
            if (ImGui::MenuItem("Open events…")) {
                actions.pick_events("auto", std::nullopt);
            }
            if (ImGui::MenuItem("ODD demo event") && actions.demo_events) {
                actions.demo_events();
            }
        }
        if (split) {
            ImGui::EndMenu();
        } else {
            ImGui::Separator();
        }
    }
    if (split ? ImGui::BeginMenu("Save and share") : file_menu) {
        // Archive create/save is cross-platform. Only persistence differs: a
        // bound archive writes in place; an unbound one is saved-as (native) or
        // downloaded (web).
        if (ImGui::MenuItem("Create archive from scene", nullptr, false, ctx.can_create_archive) &&
            actions.create_archive_from_scene) {
            actions.create_archive_from_scene();
        }
        {
            const char *save_label = "Save archive";
            const char *save_shortcut = "Cmd+S";
            bool save_enabled = ctx.is_archive_mode && ctx.archive_dirty;
            if (ctx.archive_unbound) {
                save_label = platform::kIsWeb ? "Download archive..." : "Save archive as...";
                save_shortcut = nullptr;
                save_enabled = ctx.is_archive_mode; // always persistable once created
            }
            if (ImGui::MenuItem(save_label, save_shortcut, false, save_enabled) &&
                actions.save_archive) {
                actions.save_archive();
            }
        }
        if (ImGui::MenuItem("Publish package...", nullptr, false,
                            static_cast<bool>(actions.begin_publish)) &&
            actions.begin_publish) {
            actions.begin_publish();
        }
        if constexpr (platform::kIsWeb) {
            if (actions.replace_saved_copy && ImGui::MenuItem("Replace saved copy...")) {
                actions.replace_saved_copy();
            }
        }
        if (ctx.can_close_project && ImGui::MenuItem("Close project") && actions.close_project) {
            actions.close_project();
        }
        ImGui::Separator();
        const bool can_export = ctx.has_scene && ctx.scene_uploaded && !ctx.export_in_progress;
        if (ImGui::MenuItem("Export PNG...", nullptr, false, can_export) && actions.export_png) {
            actions.export_png();
        }
        ImGui::EndMenu();
    }

    if (advanced && ImGui::BeginMenu("View")) {
        if (ctx.has_scene && ImGui::MenuItem("Frame scene") && actions.frame_scene) {
            actions.frame_scene();
        }
        ImGui::Separator();
        ImGui::MenuItem("Project", nullptr, &state.show_project);
        if (ImGui::MenuItem("Events", nullptr, &state.show_events)) {
            state.focus_events = state.show_events;
        }
        if (ImGui::MenuItem("Geometry", nullptr, &state.show_geometry)) {
            state.focus_geometry = state.show_geometry;
        }
        ImGui::MenuItem("Status", nullptr, &state.show_status);
        ImGui::MenuItem("View Controls", nullptr, &state.show_view);
        ImGui::MenuItem("Debug", nullptr, &state.show_debug);
        ImGui::Separator();
        if (ImGui::MenuItem("Reset layout")) {
            state.show_project = true;
            state.show_geometry = true;
            state.show_events = true;
            state.show_status = false;
            state.show_view = true;
            state.show_debug = false;
            state.dockspace_built = false;
            state.reset_selection_layout = true;
        }
        ImGui::EndMenu();
    }

    if constexpr (platform::kIsWeb) {
        if (ImGui::BeginMenu("Web")) {
            if (ImGui::MenuItem("Compact controls")) {
                ctx.cfg.compact_ui = true;
            }
            ImGui::MenuItem("Sync to URL", nullptr, &state.show_sync);
            if (ImGui::MenuItem("Commit settings to URL") && actions.sync_browser_url) {
                actions.sync_browser_url();
            }
            ImGui::EndMenu();
        }
    }

    constexpr const char *modes[] = {"Present", "Explore", "Workspace"};
    int mode = static_cast<int>(state.mode);
    const float width = ImGui::GetWindowWidth();
    if (width >= 790.f && ctx.events && ctx.events->current.source.valid() &&
        !ctx.events->source.published && !ctx.events->source.live &&
        ctx.events->source.project_key.empty()) {
        ImGui::TextColored({.9f, .72f, .5f, 1.f}, "Private event");
    }
    const int first = ctx.has_scene ? 0 : 1;
    const auto choices = std::span(modes).subspan(static_cast<std::size_t>(first));
    mode -= first;
    float switch_width = 16.f;
    for (const auto *label : choices) {
        switch_width += ImGui::CalcTextSize(label).x + 18.f;
    }
    const float x = std::max(ImGui::GetCursorPosX(), width - (wide ? switch_width : 130.f));
    ImGui::SetCursorPos({x, 4.f});
    if (segmented("Interface", mode, choices)) {
        state.setMode(static_cast<DesktopMode>(mode + first));
    }
    ImGui::EndMainMenuBar();
}

} // namespace nodehammer::viewer::ui
