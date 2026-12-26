#include "geometry_panel.hpp"

#include "icon_font.hpp"

#include <viewer/detector_tree.hpp>
#include <viewer/event_inspector.hpp>
#include <viewer/event_outlines.hpp>
#include <viewer/event_source.hpp>

#include <imgui.h>

#include <algorithm>
#include <format>
#include <utility>

namespace nodehammer::viewer::ui {
namespace {
constexpr ImVec4 gold{1.f, 0.76f, 0.34f, 1.f};
constexpr ImVec4 cyan{0.37f, 0.86f, 0.94f, 1.f};
constexpr auto none = DetectorTree::none;

void treeRow(DetectorTree &tree, DetectorTree::Line line, bool searching,
             const UiActions &actions) {
    const auto i = line.index;
    const auto &row = tree.rows().at(i);
    const bool selected = i == tree.selection();
    const float h = ImGui::GetFrameHeight();
    ImGui::PushID(static_cast<int>(i));
    const auto left = ImGui::GetCursorPosX();
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4{});
    // Keep the text baseline identical for buttons and locked rows. The
    // clipper needs exactly one frame height plus spacing for every row.
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2{0.f, 0.f});
    if (row.owner != none) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        ImGui::Button(ICON_FA_LOCK, {h + 3.f, h});
        ImGui::PopStyleColor();
        ImGui::SetItemTooltip("Visibility belongs to the merged parent");
    } else {
        const auto icon = row.visible == 0          ? ICON_FA_EYE_SLASH
                          : row.visible < row.total ? ICON_FA_EYE_LOW_VISION
                                                    : ICON_FA_EYE;
        ImGui::PushStyleColor(
            ImGuiCol_Text,
            ImGui::GetStyleColorVec4(row.visible ? ImGuiCol_Text : ImGuiCol_TextDisabled));
        if (ImGui::Button(icon, {h + 3.f, h})) {
            actions.geometry_action(GeometryAction::Toggle, i);
        }
        ImGui::PopStyleColor();
        ImGui::SetItemTooltip("%s this branch", row.visible ? "Hide" : "Show");
    }
    const auto x =
        left + h + 5.f + 12.f * static_cast<float>(std::min<std::size_t>(line.depth, 12));
    if (i + 1 < row.end && !searching) {
        ImGui::SameLine(x);
        if (ImGui::Button(row.expanded ? ICON_FA_CARET_DOWN : ICON_FA_CARET_RIGHT, {h, h})) {
            tree.expand(i);
        }
    }
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    ImGui::SameLine(x + h + 1.f);
    const auto pos = ImGui::GetCursorScreenPos();
    if (ImGui::Selectable("##node", selected, ImGuiSelectableFlags_None, {0.f, h})) {
        actions.geometry_action(searching ? GeometryAction::Reveal : GeometryAction::Select, i);
    }
    const bool hidden = row.owner != none ? row.hidden : !row.visible;
    const auto color = selected ? gold
                       : hidden ? ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled)
                                : ImGui::GetStyleColorVec4(ImGuiCol_Text);
    const auto name = row.name.empty() ? std::string_view{"(unnamed)"} : row.name;
    auto *draw = ImGui::GetWindowDrawList();
    const float y = pos.y + ImGui::GetStyle().FramePadding.y;
    const char *badge = row.sensitive ? ICON_FA_MICROCHIP : row.merged ? ICON_FA_LAYER_GROUP : "";
    if (*badge) {
        draw->AddText({pos.x, y}, ImGui::GetColorU32(hidden ? color : cyan), badge);
    }
    draw->AddText({pos.x + (*badge ? h : 0.f), y}, ImGui::GetColorU32(color), name.data(),
                  name.data() + name.size());
    if (ImGui::IsItemHovered()) {
        ImGui::BeginTooltip();
        ImGui::TextUnformatted(name.data(), name.data() + name.size());
        if (row.sensitive) {
            ImGui::TextColored(cyan, "Sensitive element");
        }
        if (row.merged) {
            ImGui::TextDisabled("Merged geometry");
        }
        if (row.parent != none) {
            const auto parent = tree.rows().at(row.parent).name;
            ImGui::TextDisabled("Parent  %.*s", static_cast<int>(parent.size()), parent.data());
        }
        ImGui::EndTooltip();
    }
    ImGui::PopID();
}

void hierarchy(DetectorTree &tree, UiState &state, const UiActions &actions) {
    const bool reveal = std::exchange(tree.revealSelection, false);
    if (reveal) {
        state.geometry_search[0] = 0;
    }
    ImGui::SetNextItemWidth(-ImGui::GetFrameHeight() - ImGui::GetStyle().ItemSpacing.x);
    const bool edited = ImGui::InputTextWithHint("##find", "Find by name...", state.geometry_search,
                                                 sizeof(state.geometry_search));
    const bool searching = state.geometry_search[0] != 0;
    ImGui::SameLine();
    if (ImGui::Button(searching ? ICON_FA_XMARK : ICON_FA_COMPRESS,
                      {ImGui::GetFrameHeight(), ImGui::GetFrameHeight()})) {
        state.geometry_search[0] = 0;
        if (!searching) {
            tree.collapseAll();
        } else if (tree.selection() != none) {
            actions.geometry_action(GeometryAction::Reveal, tree.selection());
        }
    }
    ImGui::SetItemTooltip("%s", searching ? "Clear search" : "Collapse branches");

    const auto &lines = tree.lines(state.geometry_search);
    const float step = ImGui::GetFrameHeightWithSpacing();
    const float available = ImGui::GetContentRegionAvail().y;
    const float height = tree.selection() == none ? 0.f : std::max(3.f * step, available * 0.48f);
    if (reveal || edited) {
        auto it = std::ranges::find(lines, tree.selection(), &DetectorTree::Line::index);
        const float y = reveal && it != lines.end()
                            ? static_cast<float>(it - lines.begin()) * step - height * 0.45f
                            : 0.f;
        ImGui::SetNextWindowScroll({0.f, std::max(0.f, y)});
    }
    ImGui::SetNextWindowContentSize({0.f, static_cast<float>(lines.size()) * step});
    if (ImGui::BeginChild("##tree", {0.f, height})) {
        if (lines.empty()) {
            ImGui::TextDisabled("No matching placements");
        }
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(lines.size()), step);
        while (clipper.Step()) {
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                treeRow(tree, lines.at(static_cast<std::size_t>(i)), state.geometry_search[0] != 0,
                        actions);
            }
        }
    }
    ImGui::EndChild();
}

void inspect(DetectorTree &tree, const ViewerUiContext &ctx, const UiActions &actions) {
    const auto i = tree.selection();
    if (i == none) {
        return;
    }
    const auto &row = tree.rows().at(i);
    ImGui::Separator();
    if (ImGui::SmallButton(ICON_FA_XMARK "##clear")) {
        actions.geometry_action(GeometryAction::Clear, i);
        return;
    }
    ImGui::SetItemTooltip("Clear geometry selection");
    ImGui::SameLine();
    if (ImGui::SmallButton(ICON_FA_COPY)) {
        ImGui::SetClipboardText(tree.details().path.c_str());
    }
    ImGui::SetItemTooltip("Copy placement path");
    ImGui::SameLine();
    const auto name = row.name.empty() ? std::string_view{"(unnamed)"} : row.name;
    ImGui::TextColored(gold, "%.*s", static_cast<int>(name.size()), name.data());
    ImGui::BeginDisabled(!row.total && row.owner == none);
    if (ImGui::Button("Frame")) {
        actions.geometry_action(GeometryAction::Frame, i);
    }
    if (row.owner != none && !tree.hasOutline()) {
        ImGui::SetItemTooltip("Frame the highlighted merged parent");
    }
    ImGui::EndDisabled();
    if (row.total) {
        ImGui::SameLine();
        if (ImGui::Button("Isolate")) {
            actions.geometry_action(GeometryAction::Isolate, i);
        }
        ImGui::SameLine();
        if (ImGui::Button(row.visible ? "Hide" : "Show")) {
            actions.geometry_action(GeometryAction::Toggle, i);
        }
    }
    if (row.parent != none) {
        ImGui::SameLine();
        if (ImGui::Button(ICON_FA_ARROW_TURN_UP " Parent")) {
            actions.geometry_action(GeometryAction::Reveal, row.parent);
            return;
        }
    }
    if (std::exchange(tree.resetInspector, false)) {
        ImGui::SetNextWindowScroll({0.f, 0.f});
    }
    if (ImGui::BeginChild("##inspector", {0.f, 0.f})) {
        if (row.owner != none) {
            ImGui::TextDisabled("%s", tree.hasOutline() ? "Merged into" : "Showing parent");
            ImGui::SameLine();
            const auto &owner = tree.rows().at(row.owner);
            auto label =
                std::format("{}###merged-parent", owner.name.empty() ? "(unnamed)" : owner.name);
            if (ImGui::SmallButton(label.c_str())) {
                actions.geometry_action(GeometryAction::Reveal, row.owner);
                ImGui::EndChild();
                return;
            }
            ImGui::SetItemTooltip("Select the branch that controls visibility");
        }
        ImGui::TextWrapped("%s", tree.details().path.c_str());
        if (ctx.outlines && *ctx.outlines && ctx.events && tree.source()) {
            const auto linked = (*ctx.outlines)->contributors(row.ordinal);
            if (!linked.empty()) {
                ImGui::SeparatorText("Event links");
                const auto &event = ctx.events->current;
                ImGuiListClipper clipper;
                clipper.Begin(static_cast<int>(linked.size()));
                while (clipper.Step()) {
                    for (int j = clipper.DisplayStart; j < clipper.DisplayEnd; ++j) {
                        const auto &ref = linked[static_cast<std::size_t>(j)];
                        const auto label = std::format("{} [{}]###link{}",
                                                       event.layers.at(ref.layer).name, ref.row, j);
                        ImGui::BeginDisabled(!eventRowVisible(event, ref));
                        if (ImGui::Selectable(label.c_str())) {
                            const auto state = (*ctx.outlines)->stateAt(event, ref, row.ordinal);
                            actions.select_event_row(ref.layer, ref.row, state.value_or(0));
                        }
                        ImGui::EndDisabled();
                    }
                }
            }
        }
        // Leave room for full-width IDs and wrap user-supplied readout names.
        ImGui::PushStyleVar(ImGuiStyleVar_CellPadding,
                            ImVec2{2.f, ImGui::GetStyle().CellPadding.y});
        if (ImGui::BeginTable("##properties", 2,
                              ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
            ImGui::TableSetupColumn("Property", ImGuiTableColumnFlags_WidthFixed,
                                    ImGui::CalcTextSize("Logical volume").x);
            ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);
            for (const auto &[property, value] : tree.details().fields) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::PushTextWrapPos(0.f);
                ImGui::TextDisabled("%s", property.c_str());
                ImGui::PopTextWrapPos();
                ImGui::TableNextColumn();
                ImGui::TextWrapped("%s", value.c_str());
                if (ImGui::IsItemClicked()) {
                    ImGui::SetClipboardText(value.c_str());
                }
                ImGui::SetItemTooltip("Copy value");
            }
            ImGui::EndTable();
        }
        ImGui::PopStyleVar();
    }
    ImGui::EndChild();
}

} // namespace

void renderGeometryPanel(UiState &state, const ViewerUiContext &ctx, const UiActions &actions) {
    // A detector may finish loading after the first live event. Keep the
    // debugger controls in front until the user explicitly chooses Geometry.
    const auto flags =
        state.show_events ? ImGuiWindowFlags_NoFocusOnAppearing : ImGuiWindowFlags_None;
    if (!ImGui::Begin("Geometry", &state.show_geometry, flags)) {
        ImGui::End();
        return;
    }
    auto *tree = ctx.scene_uploaded && actions.geometry_tree ? actions.geometry_tree() : nullptr;
    if (!tree) {
        ImGui::TextDisabled(ctx.scene_uploaded ? "No geometry available" : "Loading geometry...");
        ImGui::End();
        return;
    }
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Pick");
    ImGui::SameLine();
    int mode = static_cast<int>(*ctx.pick_mode);
    ImGui::SetNextItemWidth(-88.f);
    const auto *options = tree->hasSensitive() ? "Auto\0Detector\0Sensitive\0" : "Auto\0Detector\0";
    if (ImGui::Combo("##picking", &mode, options)) {
        *ctx.pick_mode = static_cast<PickMode>(mode);
    }
    ImGui::SetItemTooltip(
        "Auto picks events even through material. Detector picks the visible surface.\n%s",
        tree->hasSensitive() ? "Sensitive looks through passive material."
                             : "No sensitive placements identified in this geometry.");
    ImGui::SameLine();
    if (ImGui::Button("Show all", {-1.f, 0.f})) {
        actions.geometry_action(GeometryAction::ShowAll, 0);
    }
    if (ctx.events && !ctx.events->show_detector) {
        ImGui::TextDisabled("Detector hidden in Events");
    }
    hierarchy(*tree, state, actions);
    inspect(*tree, ctx, actions);
    ImGui::End();
}

} // namespace nodehammer::viewer::ui
