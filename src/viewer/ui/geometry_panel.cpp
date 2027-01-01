#include "geometry_panel.hpp"

#include "controls.hpp"
#include "icon_font.hpp"

#include <viewer/detector_tree.hpp>
#include <viewer/event_source.hpp>

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <span>
#include <utility>

namespace nodehammer::viewer::ui {
namespace {
constexpr ImVec4 cyan{0.37f, 0.86f, 0.94f, 1.f};
constexpr auto none = DetectorTree::none;

void treeOptions(TreeStyle &style) {
    const float size = ImGui::GetFrameHeight();
    if (ImGui::Button(ICON_FA_SLIDERS "##tree-style", {size, size})) {
        ImGui::OpenPopup("Tree appearance");
    }
    ImGui::SetItemTooltip("Tree appearance");
    if (ImGui::BeginPopup("Tree appearance")) {
        heading("Tree appearance");
        ImGui::PushItemWidth(150.f);
        ImGui::SliderInt("Row height", &style.height, 18, 32, "%d px",
                         ImGuiSliderFlags_AlwaysClamp);
        ImGui::SliderInt("Indent", &style.indent, 8, 24, "%d px", ImGuiSliderFlags_AlwaysClamp);
        ImGui::PopItemWidth();
        toggle("Branch guides", style.guides);
        toggle("Eyes on right", style.eyes_right);
        if (ImGui::Button("Reset appearance")) {
            style = {};
        }
        ImGui::EndPopup();
    }
}

void drawChevron(ImDrawList &draw, float x, float y, bool expanded, ImU32 color) {
    if (expanded) {
        const ImVec2 points[] = {{x - 3.5f, y - 1.5f}, {x, y + 2.f}, {x + 3.5f, y - 1.5f}};
        draw.AddPolyline(points, 3, color, 1.4f);
    } else {
        const ImVec2 points[] = {{x - 1.5f, y - 3.5f}, {x + 2.f, y}, {x - 1.5f, y + 3.5f}};
        draw.AddPolyline(points, 3, color, 1.4f);
    }
}

void treeRow(DetectorTree &tree, DetectorTree::Line line, bool searching, const TreeStyle &style,
             const UiActions &actions) {
    const auto i = line.index;
    const auto &row = tree.rows().at(i);
    const bool branch = i + 1 < row.end && !searching;
    const bool locked = row.owner != none;
    const auto name = row.name.empty() ? std::string_view{"(unnamed)"} : row.name;
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float h = static_cast<float>(style.height);
    constexpr float eye_width = 24.f;
    constexpr float caret_width = 22.f;
    const float width = std::max(eye_width + caret_width + 1.f, ImGui::GetContentRegionAvail().x);
    const float left = pos.x + (style.eyes_right ? 0.f : eye_width);
    const float right = left + width - eye_width;
    // Keep a strip of text visible for deep placements even in a narrow dock.
    const float indent = static_cast<float>(style.indent);
    const float room = std::max(0.f, right - left - caret_width - 62.f);
    const auto depth = std::min(line.depth, static_cast<std::size_t>(room / indent));
    const float offset = static_cast<float>(depth) * indent;

    // Give each action its own hit box and keyboard focus, even for duplicate names.
    ImGui::PushID(static_cast<int>(i));
    const auto eye = [&] {
        if (ImGui::InvisibleButton("##visibility", {eye_width, h},
                                   locked ? 0 : ImGuiButtonFlags_EnableNav) &&
            !locked) {
            actions.geometry_action(GeometryAction::Toggle, i);
        }
        if (locked) {
            ImGui::SetItemTooltip("Visibility belongs to the merged parent");
        } else {
            ImGui::SetItemTooltip("%s this branch", row.visible ? "Hide" : "Show");
        }
        return ImGui::IsItemHovered();
    };
    bool eye_hovered = false;
    if (!style.eyes_right) {
        eye_hovered = eye();
        ImGui::SameLine();
    }
    bool caret_hovered = false;
    if (branch) {
        if (offset > 0.f) {
            ImGui::Dummy({offset, h});
            ImGui::SameLine();
        }
        if (ImGui::InvisibleButton("##expand", {caret_width, h}, ImGuiButtonFlags_EnableNav)) {
            tree.expand(i);
        }
        caret_hovered = ImGui::IsItemHovered();
        ImGui::SameLine();
    }
    const float name_width = right - left - (branch ? offset + caret_width : 0.f);
    if (ImGui::InvisibleButton("##name", {name_width, h}, ImGuiButtonFlags_EnableNav)) {
        actions.geometry_action(searching ? GeometryAction::Reveal : GeometryAction::Select, i);
    }
    const bool name_hovered = ImGui::IsItemHovered();
    if (ImGui::BeginItemTooltip()) {
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 32.f * ImGui::GetFontSize());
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
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
    if (style.eyes_right) {
        ImGui::SameLine();
        eye_hovered = eye();
    }
    ImGui::PopID();

    auto &draw = *ImGui::GetWindowDrawList();
    const bool hovered = name_hovered || eye_hovered || caret_hovered;
    const bool selected = i == tree.selection();
    const bool hidden = locked ? row.hidden : !row.visible;
    const auto accent = ImGui::GetColorU32(ImGuiCol_CheckMark);
    if (selected || hovered) {
        const auto fill = selected ? ImGui::GetColorU32(ImGuiCol_CheckMark, hovered ? .25f : .17f)
                                   : ImGui::GetColorU32(ImGuiCol_Text, .07f);
        draw.AddRectFilled(pos, {pos.x + width, pos.y + h}, fill, ImGui::GetStyle().FrameRounding);
    }
    if (selected) {
        draw.AddRectFilled({pos.x, pos.y + 2.f}, {pos.x + 2.f, pos.y + h - 2.f}, accent, 1.f);
    }
    const float first_center = left + caret_width * .5f;
    if (style.guides) {
        for (std::size_t level = 0; level < depth; ++level) {
            const float x = first_center + static_cast<float>(level) * indent;
            draw.AddLine({x, pos.y}, {x, pos.y + h}, ImGui::GetColorU32(ImGuiCol_Text, .14f));
        }
    }
    if (branch) {
        const auto tint =
            caret_hovered ? accent : ImGui::GetColorU32(ImGuiCol_Text, hidden ? .38f : .78f);
        drawChevron(draw, first_center + offset, pos.y + h * .5f, row.expanded, tint);
    }
    const float y = pos.y + std::floor((h - ImGui::GetFontSize()) * .5f);
    const float eye_x = (style.eyes_right ? right : pos.x) + eye_width * .5f;
    const char *icon = locked                    ? ICON_FA_LOCK
                       : !row.visible            ? ICON_FA_EYE_SLASH
                       : row.visible < row.total ? ICON_FA_EYE_LOW_VISION
                                                 : ICON_FA_EYE;
    const float alpha = hidden || locked ? .38f : hovered || selected ? .93f : .61f;
    const auto icon_color =
        eye_hovered && !locked ? accent : ImGui::GetColorU32(ImGuiCol_Text, alpha);
    draw.AddText({eye_x - ImGui::CalcTextSize(icon).x * .5f, y}, icon_color, icon);

    // Clip on the CPU so long names don't cover visibility controls or split the
    // draw list into a separate scissor command per visible row.
    const ImVec4 clip{left, pos.y, right - 2.f, pos.y + h};
    float x = left + offset + caret_width + 1.f;
    const auto tint = hidden     ? ImGui::GetColorU32(ImGuiCol_TextDisabled)
                      : selected ? accent
                                 : ImGui::GetColorU32(ImGuiCol_Text);
    if (row.sensitive || row.merged) {
        const char *badge = row.sensitive ? ICON_FA_MICROCHIP : ICON_FA_LAYER_GROUP;
        draw.AddText(nullptr, 0.f, {x, y}, hidden ? tint : ImGui::GetColorU32(cyan), badge, nullptr,
                     0.f, &clip);
        x += ImGui::CalcTextSize(badge).x + ImGui::GetStyle().ItemInnerSpacing.x;
    }
    draw.AddText(nullptr, 0.f, {x, y}, tint, name.data(), name.data() + name.size(), 0.f, &clip);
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
    const float step = static_cast<float>(state.tree_style.height);
    const float available = ImGui::GetContentRegionAvail().y;
    if (reveal || edited) {
        auto it = std::ranges::find(lines, tree.selection(), &DetectorTree::Line::index);
        const float y = reveal && it != lines.end()
                            ? static_cast<float>(it - lines.begin()) * step - available * 0.45f
                            : 0.f;
        ImGui::SetNextWindowScroll({0.f, std::max(0.f, y)});
    }
    ImGui::SetNextWindowContentSize({0.f, static_cast<float>(lines.size()) * step});
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImGui::GetStyleColorVec4(ImGuiCol_MenuBarBg));
    if (ImGui::BeginChild("##tree")) {
        if (lines.empty()) {
            ImGui::TextDisabled("No matching placements");
        }
        // The clipper, scroll offsets and every hit box use the same row height.
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2{0.f, 0.f});
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(lines.size()), step);
        while (clipper.Step()) {
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                treeRow(tree, lines.at(static_cast<std::size_t>(i)), state.geometry_search[0] != 0,
                        state.tree_style, actions);
            }
        }
        ImGui::PopStyleVar();
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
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
    renderHierarchy(state, ctx, actions);
    ImGui::End();
}

void renderHierarchy(UiState &state, const ViewerUiContext &ctx, const UiActions &actions) {
    auto *tree = ctx.scene_uploaded && actions.geometry_tree ? actions.geometry_tree() : nullptr;
    if (!tree) {
        ImGui::TextDisabled(ctx.scene_uploaded ? "No geometry available" : "Loading geometry...");
        return;
    }
    if (state.mode == DesktopMode::Advanced) {
        heading("Pick mode");
        int mode = static_cast<int>(*ctx.pick_mode);
        constexpr const char *options[] = {"Auto", "Detector", "Sensitive"};
        ImGui::BeginGroup();
        if (segmented("pick", mode, std::span(options).first(tree->hasSensitive() ? 3 : 2))) {
            *ctx.pick_mode = static_cast<PickMode>(mode);
        }
        ImGui::EndGroup();
        ImGui::SetItemTooltip(
            "Auto picks events even through material. Detector picks the visible surface.\n%s",
            tree->hasSensitive() ? "Sensitive looks through passive material."
                                 : "No sensitive placements identified in this geometry.");
        ImGui::Separator();
    }
    const auto &style = ImGui::GetStyle();
    const float show_width = ImGui::CalcTextSize("Show all").x + 2.f * style.FramePadding.x;
    const float buttons_width = ImGui::GetFrameHeight() + style.ItemSpacing.x + show_width;
    const float buttons_x =
        ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - buttons_width;
    ImGui::AlignTextToFramePadding();
    heading("Hierarchy");
    if (buttons_x >= ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x + style.ItemSpacing.x) {
        ImGui::SameLine(buttons_x);
    }
    treeOptions(state.tree_style);
    ImGui::SameLine();
    if (ImGui::Button("Show all")) {
        actions.geometry_action(GeometryAction::ShowAll, 0);
    }
    if (ctx.events && !ctx.events->show_detector) {
        ImGui::TextDisabled("Detector hidden in Events");
    }
    hierarchy(*tree, state, actions);
}

} // namespace nodehammer::viewer::ui
