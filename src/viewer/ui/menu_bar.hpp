#pragma once

#include "ui_context.hpp"

#include <functional>
#include <vector>

namespace nodehammer::viewer::ui {

// Native menus can outlive the frame that supplied UiActions. Keep only command
// identifiers and display state, then dispatch against the current frame.
enum class MenuCommand {
    None,
    OpenFiles,
    OpenFolder,
    OpenArchive,
    OpenEvents,
    DemoEvents,
    CreateArchive,
    SaveArchive,
    Publish,
    CloseProject,
    ExportPng,
    FrameScene,
    Project,
    Events,
    Geometry,
    Status,
    ViewControls,
    Debug,
    ResetLayout,
    Present,
    Explore,
    Workspace,
    ReplaceSavedCopy,
};

struct MenuItem {
    MenuCommand command{MenuCommand::None};
    const char *label{}; // Static string, or null for a separator.
    bool enabled{true};
    bool checked{false};
    bool operator==(const MenuItem &) const = default;
};

struct ViewerMenu {
    std::vector<MenuItem> open, save, view, modes;
    bool private_event{};
    bool operator==(const ViewerMenu &) const = default;
    void refresh(const UiState &state, const ViewerUiContext &ctx, const UiActions &actions);
    [[nodiscard]] bool enabled(MenuCommand command) const;
};

struct NativeMenu {
    MenuCommand pending{MenuCommand::None};
    std::function<void(const ViewerMenu &, bool blocked)> update;

    void render(UiState &state, const ViewerUiContext &ctx, const UiActions &actions);

  private:
    ViewerMenu items;
};

void runMenuCommand(MenuCommand command, UiState &state, const UiActions &actions);
void renderMenuBar(UiState &state, const ViewerUiContext &ctx, const UiActions &actions);

} // namespace nodehammer::viewer::ui
