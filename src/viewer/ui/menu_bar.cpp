#include "menu_bar.hpp"

#include "controls.hpp"
#include "icon_font.hpp"

#include <viewer/event_source.hpp>
#include <viewer/platform.hpp>

#include <imgui.h>

#include <algorithm>
#include <array>
#include <span>
#include <utility>

namespace nodehammer::viewer::ui {
namespace {

using Command = MenuCommand;

void openItems(std::vector<MenuItem> &items, const ViewerUiContext &ctx, const UiActions &actions) {
    items.clear();
    items.reserve(7);
    if (ctx.viewer_locked) {
        items.push_back({Command::None, "Download the archive to edit a copy.", false});
    }
    const bool editable = !ctx.viewer_locked && !ctx.archive_fetch_pending;
    items.push_back({Command::OpenFiles, "Open files...", editable && actions.open_file_picker});
    if constexpr (!platform::kIsWeb) {
        items.push_back(
            {Command::OpenFolder, "Open folder...", editable && actions.open_folder_picker});
    }
    items.push_back({Command::OpenArchive, "Open archive...", editable && actions.open_archive});
    if (!ctx.cfg.live_events && !ctx.event_step && actions.pick_events) {
        items.push_back({});
        items.push_back({Command::OpenEvents, "Open events…"});
        items.push_back(
            {Command::DemoEvents, "ODD demo event", static_cast<bool>(actions.demo_events)});
    }
}

void saveItems(std::vector<MenuItem> &items, const ViewerUiContext &ctx, const UiActions &actions) {
    items.clear();
    items.reserve(7);
    items.push_back({Command::CreateArchive, "Create archive from scene",
                     ctx.can_create_archive && actions.create_archive_from_scene});
    // A new archive can be saved before its first edit. Bound archives save in place.
    const char *save_as = platform::kIsWeb ? "Download archive..." : "Save archive as...";
    items.push_back({Command::SaveArchive, ctx.archive_unbound ? save_as : "Save archive",
                     ctx.is_archive_mode && (ctx.archive_unbound || ctx.archive_dirty) &&
                         actions.save_archive});
    items.push_back(
        {Command::Publish, "Publish package...", static_cast<bool>(actions.begin_publish)});
    if constexpr (platform::kIsWeb) {
        if (actions.replace_saved_copy) {
            items.push_back({Command::ReplaceSavedCopy, "Replace saved copy..."});
        }
    }
    if (ctx.can_close_project) {
        items.push_back(
            {Command::CloseProject, "Close project", static_cast<bool>(actions.close_project)});
    }
    items.push_back({});
    items.push_back(
        {Command::ExportPng, "Export PNG...",
         ctx.has_scene && ctx.scene_uploaded && !ctx.export_in_progress && actions.export_png});
}

void viewItems(std::vector<MenuItem> &items, const UiState &state, const ViewerUiContext &ctx,
               const UiActions &actions) {
    items.clear();
    if (state.mode != DesktopMode::Advanced) {
        return;
    }
    items.reserve(10);
    if (ctx.has_scene) {
        items.push_back(
            {Command::FrameScene, "Frame scene", static_cast<bool>(actions.frame_scene)});
        items.push_back({});
    }
    items.push_back({Command::Project, "Project", true, state.show_project});
    items.push_back({Command::Events, "Events", true, state.show_events});
    items.push_back({Command::Geometry, "Geometry", true, state.show_geometry});
    items.push_back({Command::Status, "Status", true, state.show_status});
    items.push_back({Command::ViewControls, "View Controls", true, state.show_view});
    items.push_back({Command::Debug, "Debug", true, state.show_debug});
    items.push_back({});
    items.push_back({Command::ResetLayout, "Reset layout"});
}

constexpr std::array modeItems{MenuItem{Command::Present, "Present"},
                               MenuItem{Command::Explore, "Explore"},
                               MenuItem{Command::Workspace, "Workspace"}};

std::span<const MenuItem> availableModes(const UiState &state, const ViewerUiContext &ctx) {
    return std::span(modeItems).subspan(ctx.has_scene || state.mode == DesktopMode::Kiosk ? 0 : 1);
}

bool privateEvent(const ViewerUiContext &ctx) {
    return ctx.events && ctx.events->current.source.valid() && !ctx.events->source.published &&
           !ctx.events->source.live && ctx.events->source.project_key.empty();
}

void renderItems(std::span<const MenuItem> items, UiState &state, const ViewerUiContext &ctx,
                 const UiActions &actions) {
    for (const auto &item : items) {
        if (!item.label) {
            ImGui::Separator();
        } else if (item.command == Command::None) {
            ImGui::TextDisabled("%s", item.label);
        } else {
            const char *shortcut =
                item.command == Command::SaveArchive && !ctx.archive_unbound ? "Cmd+S" : nullptr;
            if (ImGui::MenuItem(item.label, shortcut, item.checked, item.enabled)) {
                runMenuCommand(item.command, state, actions);
            }
        }
    }
}

} // namespace

bool ViewerMenu::enabled(MenuCommand command) const {
    if (command == Command::None) {
        return false;
    }
    for (const auto *group : {&open, &save, &view, &modes}) {
        const auto item = std::ranges::find(*group, command, &MenuItem::command);
        if (item != group->end()) {
            return item->enabled;
        }
    }
    return false;
}

void ViewerMenu::refresh(const UiState &state, const ViewerUiContext &ctx,
                         const UiActions &actions) {
    openItems(open, ctx, actions);
    saveItems(save, ctx, actions);
    viewItems(view, state, ctx, actions);
    private_event = privateEvent(ctx);
    const auto choices = availableModes(state, ctx);
    modes.assign(choices.begin(), choices.end());
    const auto selected = modeItems.at(static_cast<std::size_t>(state.mode)).command;
    for (auto &mode : modes) {
        mode.checked = mode.command == selected;
    }
}

void NativeMenu::render(UiState &state, const ViewerUiContext &ctx, const UiActions &actions) {
    // Reuse the item storage and validate against this frame. A project change
    // or save prompt may have invalidated a selection since AppKit delivered it.
    items.refresh(state, ctx, actions);
    const auto command = std::exchange(pending, MenuCommand::None);
    if (!ctx.menu_blocked && items.enabled(command)) {
        runMenuCommand(command, state, actions);
        items.refresh(state, ctx, actions);
    }
    update(items, ctx.menu_blocked);
}

void runMenuCommand(MenuCommand command, UiState &state, const UiActions &actions) {
    const auto invoke = [](const auto &action) {
        if (action) {
            action();
        }
    };
    switch (command) {
    case Command::None:
        return;
    case Command::OpenFiles:
        return invoke(actions.open_file_picker);
    case Command::OpenFolder:
        return invoke(actions.open_folder_picker);
    case Command::OpenArchive:
        return invoke(actions.open_archive);
    case Command::OpenEvents:
        if (actions.pick_events) {
            actions.pick_events("auto", std::nullopt);
        }
        return;
    case Command::DemoEvents:
        return invoke(actions.demo_events);
    case Command::CreateArchive:
        return invoke(actions.create_archive_from_scene);
    case Command::SaveArchive:
        return invoke(actions.save_archive);
    case Command::Publish:
        return invoke(actions.begin_publish);
    case Command::ReplaceSavedCopy:
        return invoke(actions.replace_saved_copy);
    case Command::CloseProject:
        return invoke(actions.close_project);
    case Command::ExportPng:
        return invoke(actions.export_png);
    case Command::FrameScene:
        return invoke(actions.frame_scene);
    case Command::Project:
        state.show_project = !state.show_project;
        return;
    case Command::Events:
        state.focus_events = state.show_events = !state.show_events;
        return;
    case Command::Geometry:
        state.focus_geometry = state.show_geometry = !state.show_geometry;
        return;
    case Command::Status:
        state.show_status = !state.show_status;
        return;
    case Command::ViewControls:
        state.show_view = !state.show_view;
        return;
    case Command::Debug:
        state.show_debug = !state.show_debug;
        return;
    case Command::ResetLayout:
        state.show_project = true;
        state.show_geometry = true;
        state.show_events = true;
        state.show_status = false;
        state.show_view = true;
        state.show_debug = false;
        state.dockspace_built = false;
        state.reset_selection_layout = true;
        return;
    case Command::Present:
        return state.setMode(DesktopMode::Kiosk);
    case Command::Explore:
        return state.setMode(DesktopMode::Basic);
    case Command::Workspace:
        return state.setMode(DesktopMode::Advanced);
    }
}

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
    if (split) {
        ImGui::TextDisabled(ICON_FA_CUBE "  %s", ctx.viewer_locked ? "Published" : "nodehammer");
    }
    // ImGui only needs the item lists for menus that are actually open.
    std::vector<MenuItem> items;
    if (ImGui::BeginMenu(split ? "Open" : "File")) {
        openItems(items, ctx, actions);
        renderItems(items, state, ctx, actions);
        if (!split) {
            ImGui::Separator();
            saveItems(items, ctx, actions);
            renderItems(items, state, ctx, actions);
        }
        ImGui::EndMenu();
    }
    if (split && ImGui::BeginMenu("Save and share")) {
        saveItems(items, ctx, actions);
        renderItems(items, state, ctx, actions);
        ImGui::EndMenu();
    }
    if (advanced && ImGui::BeginMenu("View")) {
        viewItems(items, state, ctx, actions);
        renderItems(items, state, ctx, actions);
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

    const float width = ImGui::GetWindowWidth();
    if (width >= 790.f && privateEvent(ctx)) {
        ImGui::TextColored({.9f, .72f, .5f, 1.f}, "Private event");
    }
    const auto modes = availableModes(state, ctx);
    std::array<const char *, modeItems.size()> labels{};
    int mode = 0;
    float switch_width = 16.f;
    for (std::size_t i = 0; i < modes.size(); ++i) {
        labels[i] = modes[i].label;
        if (modes[i].command == modeItems.at(static_cast<std::size_t>(state.mode)).command) {
            mode = static_cast<int>(i);
        }
        switch_width += ImGui::CalcTextSize(labels[i]).x + 18.f;
    }
    const float x = std::max(ImGui::GetCursorPosX(), width - (wide ? switch_width : 130.f));
    ImGui::SetCursorPos({x, 4.f});
    if (segmented("Interface", mode, std::span(labels).first(modes.size()))) {
        runMenuCommand(modes[static_cast<std::size_t>(mode)].command, state, actions);
    }
    ImGui::EndMainMenuBar();
}

} // namespace nodehammer::viewer::ui
