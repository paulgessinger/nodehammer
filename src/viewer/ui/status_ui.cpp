#include "status_ui.hpp"

#include <viewer/build_session.hpp>
#include <viewer/platform.hpp>
#include <viewer/project_fs.hpp>
#include <viewer/scene_renderer.hpp>

#include <imgui.h>

namespace nodehammer::viewer::ui {

void renderProjectStatus(const ViewerUiContext &ctx) {
    constexpr ImVec4 error{1.f, 0.45f, 0.45f, 1.f};
    ImGui::PushTextWrapPos();
    if (!ctx.build_error.empty()) {
        ImGui::TextColored(error, "%s", ctx.build_error.c_str());
    } else if (const auto message = ctx.scene_renderer.uploadError(); !message.empty()) {
        ImGui::TextColored(error, "%.*s", static_cast<int>(message.size()), message.data());
    } else if (ctx.project && ctx.project->status() == ProjectFsStatus::Error) {
        ImGui::TextColored(error, "Asset load failed");
    } else if (ctx.build_session.phase() == BuildPhase::Error) {
        ImGui::TextColored(error, "Build session error");
    } else if (ctx.archive_fetch_pending) {
        ImGui::TextDisabled("Loading project…");
    } else if (ctx.build_in_progress) {
        ImGui::TextDisabled("Building scene…");
    } else if (ctx.has_scene && !ctx.scene_uploaded && ctx.has_detector) {
        ImGui::TextDisabled("Uploading scene to GPU…");
    }
    if (ctx.build_session.phase() == BuildPhase::WaitingForUser) {
        for (const auto &key : ctx.build_session.missing()) {
            ImGui::Text("Still need %s", key.c_str());
        }
    }
    if (ctx.project) {
        // An event can be interactive while its detector still needs a file.
        if (!ctx.has_detector && !ctx.viewer_locked && !ctx.archive_fetch_pending &&
            !ctx.project->list("").empty()) {
            if (ctx.root_config_key.empty()) {
                ImGui::TextUnformatted("Choose a .toml configuration in Project.");
            }
            if (ctx.root_geometry_key.empty()) {
                ImGui::TextUnformatted("Choose a geometry file (.nhb or .nhb.zst) in Project.");
            }
        }
        for (const auto &warning : ctx.project->warnings()) {
            ImGui::TextColored({0.9f, 0.85f, 0.4f, 1.f}, "%s", warning.c_str());
        }
    }
    ImGui::PopTextWrapPos();
}

void renderStatusWindow(bool *open, const ViewerUiContext &ctx, const UiActions &actions) {
    if (ImGui::Begin("Status", open)) {
        renderProjectStatus(ctx);
        if (ctx.scene_uploaded) {
            ImGui::TextUnformatted("Ready");
        } else if (!ctx.viewer_locked && !ctx.archive_fetch_pending && !ctx.has_detector) {
            if (!ctx.project || ctx.project->list("").empty()) {
                ImGui::TextWrapped(
                    "Drop a config and geometry onto the window or open files below.");
            }
            if (ImGui::Button("Open files…") && actions.open_file_picker) {
                actions.open_file_picker();
            }
            if constexpr (!platform::kIsWeb) {
                ImGui::SameLine();
                if (ImGui::Button("Open folder…") && actions.open_folder_picker) {
                    actions.open_folder_picker();
                }
            }
        }
    }
    ImGui::End();
}

} // namespace nodehammer::viewer::ui
