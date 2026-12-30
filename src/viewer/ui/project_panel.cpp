#include "project_panel.hpp"
#include <nodehammer/event_io.hpp>

#include <viewer/project_fs.hpp>
#include <viewer/project_manifest.hpp>

#include <imgui.h>
#include <imgui_internal.h>

#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace nodehammer::viewer::ui {
namespace {

/// ImGui drag-drop payload type for a Project-tree file (payload = full key).
constexpr const char *kFileDragType = "NH_PROJECT_FILE";

std::string normalizedSelectionKey(std::string_view key) {
    auto out = std::filesystem::path{key}.lexically_normal().generic_string();
    if (!out.empty() && out.front() == '/') {
        out.erase(out.begin());
    }
    return out;
}

std::string lowerExtension(const std::filesystem::path &path) {
    auto ext = path.extension().string();
    for (auto &c : ext) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return ext;
}

bool isConfigKey(std::string_view key) {
    const auto ext = lowerExtension(std::filesystem::path{key});
    return ext == ".toml" || ext == ".lua";
}

bool isFlatBufferGeometry(std::string_view key) {
    auto path = std::filesystem::path{key};
    const auto ext = lowerExtension(path);
    if (ext == ".nhb") {
        return true;
    }
    if (ext != ".zst") {
        return false;
    }
    return lowerExtension(path.stem()) == ".nhb";
}

const char *statusLabel(ProjectFsStatus status) {
    switch (status) {
    case ProjectFsStatus::Idle:
        return "idle";
    case ProjectFsStatus::Fetching:
        return "fetching";
    case ProjectFsStatus::Ready:
        return "ready";
    case ProjectFsStatus::Error:
        return "error";
    }
    return "?";
}

void projectEventSettings(const ProjectManifest &manifest, std::optional<float> published_scale,
                          const UiActions &actions) {
    if (ImGui::Button("Event settings…")) {
        ImGui::OpenPopup("Project event settings");
    }
    if (!ImGui::BeginPopup("Project event settings")) {
        return;
    }
    ImGui::SeparatorText("Project detector units");
    const auto scale = manifest.world_scale;
    if (ImGui::RadioButton("Auto", !scale)) {
        actions.set_project_scale(std::nullopt);
    }
    ImGui::SetItemTooltip("Use an exact detector catalog match, falling back to mm.");
    ImGui::SameLine();
    if (ImGui::RadioButton("mm", scale == 1.f)) {
        actions.set_project_scale(1.f);
    }
    ImGui::SameLine();
    if (ImGui::RadioButton("cm", scale == 0.1f)) {
        actions.set_project_scale(0.1f);
    }
    if (scale && *scale != 1.f && *scale != 0.1f) {
        ImGui::TextDisabled("%.6g detector units per mm", static_cast<double>(*scale));
    }
    if (published_scale && published_scale != scale) {
        ImGui::Text("Site override: %.6g detector units per mm",
                    static_cast<double>(*published_scale));
        if (ImGui::Button("Save site units in project")) {
            actions.set_project_scale(published_scale);
        }
    }
    ImGui::SeparatorText("Open with project");
    if (!manifest.event_error.empty()) {
        ImGui::TextWrapped("%s", manifest.event_error.c_str());
    }
    if (manifest.event_source.empty()) {
        ImGui::TextDisabled("No default event");
    } else {
        ImGui::TextWrapped("%s", manifest.event_source.c_str());
        ImGui::TextDisabled("Event index %zu", manifest.initial_index);
        if (ImGui::Button("Clear default")) {
            actions.set_default_events({});
        }
        ImGui::SetItemTooltip("Keep the file in the project.");
    }
    ImGui::EndPopup();
}

} // namespace

void renderProjectPanel(bool *open, const ViewerUiContext &ctx, const UiActions &actions) {
    if (!ImGui::Begin("Project", open)) {
        ImGui::End();
        return;
    }

    if (ctx.project == nullptr) {
        ImGui::TextDisabled("(no project)");
        ImGui::End();
        return;
    }

    const auto backend_name = ctx.project->name();
    ImGui::Text("backend: %.*s   status: %s", static_cast<int>(backend_name.size()),
                backend_name.data(), statusLabel(ctx.project->status()));

    if (actions.set_project_scale && actions.set_default_events && ctx.archive_manifest) {
        projectEventSettings(*ctx.archive_manifest, ctx.published_world_scale, actions);
    }
    const auto root_nodes = ctx.project->list("");
    if (root_nodes.empty()) {
        ImGui::TextDisabled("(no files yet)");
        ImGui::End();
        return;
    }

    const auto selected_config_key = normalizedSelectionKey(ctx.root_config_key);
    const auto selected_geometry_key = normalizedSelectionKey(ctx.root_geometry_key);

    std::unordered_map<std::string_view, const ProjectProgress *> progress_by_key;
    for (const auto &progress : ctx.project->progress()) {
        progress_by_key.emplace(progress.url, &progress);
    }

    // Editing the manifest or moving its default recording can invalidate
    // every directory span in the tree. Commit after the walk.
    std::optional<std::string> new_default;
    std::optional<std::pair<std::string, std::string>> move;
    auto renderNodes = [&](this const auto &self, std::span<const DirNode> nodes) -> void {
        for (const auto &node : nodes) {
            ImGui::PushID(node.key.c_str());
            if (node.is_directory) {
                // Drive the open/closed state from the persisted set so it
                // survives restarts (ImGui's .ini never stores tree state).
                // ImGuiCond_Always makes the set the single source of truth;
                // user toggles are written back below.
                const bool want_open =
                    ctx.project_tree_open != nullptr && ctx.project_tree_open->contains(node.key);
                ImGui::SetNextItemOpen(want_open, ImGuiCond_Always);
                const bool open_node =
                    ImGui::TreeNodeEx("##dir", ImGuiTreeNodeFlags_None, "%s", node.name.c_str());
                if (ImGui::IsItemToggledOpen() && ctx.project_tree_open != nullptr) {
                    if (open_node) {
                        ctx.project_tree_open->insert(node.key);
                    } else {
                        ctx.project_tree_open->erase(node.key);
                    }
                    ImGui::MarkIniSettingsDirty();
                }
                // Drop a dragged file here to move it into this folder. Must be
                // registered against the directory's tree node before any child
                // items are submitted below.
                if (actions.move_key && ImGui::BeginDragDropTarget()) {
                    if (const ImGuiPayload *pl = ImGui::AcceptDragDropPayload(kFileDragType)) {
                        move.emplace(static_cast<const char *>(pl->Data), node.key);
                    }
                    ImGui::EndDragDropTarget();
                }
                if (open_node) {
                    self(ctx.project->list(node.key));
                    ImGui::TreePop();
                }
                ImGui::PopID();
                continue;
            }

            if (auto it = progress_by_key.find(node.key); it != progress_by_key.end()) {
                const auto &progress = *it->second;
                if (progress.failed) {
                    ImGui::TextColored({1.f, 0.4f, 0.4f, 1.f}, "[fail]");
                    ImGui::SameLine();
                } else if (!progress.done && progress.bytes_total > 0) {
                    const float frac =
                        static_cast<float>(static_cast<double>(progress.bytes_done) /
                                           static_cast<double>(progress.bytes_total));
                    ImGui::ProgressBar(frac, ImVec2(60.f, 0.f));
                    ImGui::SameLine();
                } else if (!progress.done) {
                    ImGui::ProgressBar(-1.f * static_cast<float>(ImGui::GetTime()),
                                       ImVec2(60.f, 0.f), "");
                    ImGui::SameLine();
                }
            }

            const auto tree_key = normalizedSelectionKey(node.key);
            const bool is_config = !selected_config_key.empty() && tree_key == selected_config_key;
            const bool is_geometry =
                !selected_geometry_key.empty() && tree_key == selected_geometry_key;

            ImGuiTreeNodeFlags flags =
                ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
            if (is_config || is_geometry) {
                flags |= ImGuiTreeNodeFlags_Selected;
            }

            const bool is_default =
                ctx.archive_manifest && ctx.archive_manifest->event_source == node.key;
            const char *tag = is_default    ? " [default events]"
                              : is_config   ? " [config]"
                              : is_geometry ? " [geometry]"
                                            : "";
            ImGui::TreeNodeEx("##leaf", flags, "%s%s", node.name.c_str(), tag);

            // Drag a file onto a directory node to move it into that folder. The
            // payload is the file's full key (null-terminated).
            if (actions.move_key && ImGui::BeginDragDropSource(ImGuiDragDropFlags_None)) {
                ImGui::SetDragDropPayload(kFileDragType, node.key.c_str(), node.key.size() + 1);
                ImGui::Text("Move %s", node.name.c_str());
                ImGui::EndDragDropSource();
            }

            if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                if (isConfigKey(node.key)) {
                    if (actions.select_config_key) {
                        actions.select_config_key(node.key);
                    }
                } else if (isFlatBufferGeometry(node.key)) {
                    if (actions.select_geometry_key) {
                        actions.select_geometry_key(node.key);
                    }
                }
            }

            // Right-click a file for its actions. Removal routes through the
            // App, which asks the backend (planRemove) and shows a confirmation
            // modal before committing — read-only backends will surface a reject.
            if (actions.remove_key && ImGui::BeginPopupContextItem("##file_ctx")) {
                if (actions.open_events && lowerExtension(node.name) == ".nhe" &&
                    ImGui::MenuItem("Open events")) {
                    actions.open_events(node.key, "nhe", std::nullopt);
                }
                if (actions.set_default_events &&
                    (is_default || lowerExtension(node.name) == ".nhe")) {
                    if (ImGui::MenuItem(is_default ? "Remove as default"
                                                   : "Set as default event source")) {
                        new_default = is_default ? std::string{} : node.key;
                    }
                    ImGui::SetItemTooltip(is_default
                                              ? "Keep the file in the project."
                                              : "Open the first event when this project loads.");
                }
                if (actions.open_events) {
                    const auto extension = lowerExtension(node.name);
                    bool matched = false;
                    if (extension == ".json" && ImGui::MenuItem("Open events")) {
                        actions.open_events(node.key, "auto", std::nullopt);
                    }
                    for (const auto &format : eventReadFormats()) {
                        if (extension != format.extension) {
                            continue;
                        }
                        matched = true;
                        const auto label = "Open " + std::string(format.label) + " events";
                        if (ImGui::MenuItem(
                                (label + (format.configurableEnergy ? " (GeV)" : "")).c_str())) {
                            actions.open_events(node.key, format.name,
                                                format.configurableEnergy ? std::optional{1.}
                                                                          : std::nullopt);
                        }
                        if (format.configurableEnergy &&
                            ImGui::MenuItem((label + " (MeV)").c_str())) {
                            actions.open_events(node.key, format.name, 0.001);
                        }
                    }
                    if (matched) {
                        ImGui::Separator();
                    }
                }
                if (ImGui::MenuItem("Remove…")) {
                    actions.remove_key(node.key);
                }
                ImGui::EndPopup();
            }

            ImGui::PopID();
        }
    };
    renderNodes(root_nodes);
    if (new_default) {
        actions.set_default_events(*new_default);
    } else if (move) {
        actions.move_key(std::move(move->first), std::move(move->second));
    }

    if (ImGui::Button("Rescan") && actions.rescan_project) {
        actions.rescan_project();
    }

    ImGui::End();
}

} // namespace nodehammer::viewer::ui
