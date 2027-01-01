#include "selection_panel.hpp"

#include "controls.hpp"
#include "icon_font.hpp"

#include <viewer/detector_tree.hpp>
#include <viewer/event_inspector.hpp>
#include <viewer/event_outlines.hpp>
#include <viewer/event_source.hpp>

#include <imgui.h>

#include <algorithm>
#include <format>
#include <span>
#include <utility>

namespace nodehammer::viewer::ui {
namespace {

constexpr auto none = DetectorTree::none;

void geometryDetails(DetectorTree &tree, const ViewerUiContext &ctx, const UiActions &actions,
                     bool workspace) {
    const auto i = tree.selection();
    if (i == none) {
        return;
    }
    const auto &row = tree.rows().at(i);
    if (ImGui::SmallButton(ICON_FA_COPY)) {
        ImGui::SetClipboardText(tree.details().path.c_str());
    }
    ImGui::SetItemTooltip("Copy placement path");
    ImGui::SameLine();
    const auto name = row.name.empty() ? std::string_view{"(unnamed)"} : row.name;
    ImGui::PushTextWrapPos(0.f);
    ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_CheckMark), "%.*s",
                       static_cast<int>(name.size()), name.data());
    ImGui::PopTextWrapPos();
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
        if (ImGui::Button(ICON_FA_ARROW_TURN_UP)) {
            actions.geometry_action(GeometryAction::Reveal, row.parent);
            return;
        }
        ImGui::SetItemTooltip("Select parent");
    }
    if (!workspace) {
        tree.resetInspector = false;
        ImGui::TextWrapped("%s", tree.details().path.c_str());
        return;
    }
    if (std::exchange(tree.resetInspector, false) || ImGui::IsWindowAppearing()) {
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
                                    ImGui::CalcTextSize("Logical volume").x + 4.f);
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

void detailFields(const char *id, const EventFields &fields, float lines) {
    if (ImGui::BeginChild(id, {0.f, ImGui::GetTextLineHeightWithSpacing() * lines})) {
        for (const auto &[key, value] : fields) {
            ImGui::TextWrapped("%s  %s", key.c_str(), value.c_str());
        }
    }
    ImGui::EndChild();
}

void trackStateDetails(EventView &view, const UiActions &actions) {
    const ImU64 first = 0, last = view.track_state->count - 1;
    const ImU64 original = view.track_state->index;
    ImU64 index = original;
    ImGui::BeginDisabled(index == first);
    if (ImGui::ArrowButton("##previous_state", ImGuiDir_Left)) {
        --index;
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(index == last);
    if (ImGui::ArrowButton("##next_state", ImGuiDir_Right)) {
        ++index;
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-1.f);
    ImGui::BeginDisabled(first == last);
    ImGui::SliderScalar("##state", ImGuiDataType_U64, &index, &first, &last, "State [%llu]",
                        ImGuiSliderFlags_AlwaysClamp);
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("Track state index (0 to %llu). Ctrl-click to enter an index.", last);
    if (index != original) {
        view.selectState(static_cast<std::size_t>(index));
    }
    if (view.reset_inspector_scroll || index != original) {
        ImGui::SetNextWindowScroll({0.f, 0.f});
    }
    detailFields("##state_fields", view.track_state->fields, 8.f);
    if (const auto hit = view.track_state->hit) {
        const bool visible = eventRowVisible(view.current, *hit);
        ImGui::BeginDisabled(!visible);
        if (ImGui::SmallButton("Inspect linked hit")) {
            actions.select_event_row(hit->layer, hit->row, 0);
        }
        ImGui::EndDisabled();
        if (!visible && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip("Enable hits and their collection to select this hit.");
        }
    }
}

void selectionDetails(EventView &view, const ViewerUiContext &ctx, const UiActions &actions,
                      bool workspace) {
    if (!view.current.selection) {
        ImGui::TextDisabled("Select a row or click an event object.");
        return;
    }
    const auto selected = *view.current.selection;
    const auto &layer = view.current.layers.at(selected.layer);
    ImGui::TextWrapped("%s  %s[%zu]", eventKindName(layer.kind), layer.name.c_str(), selected.row);
    if (ImGui::SmallButton("Clear selection")) {
        actions.clear_event_selection();
        return;
    }
    if (ctx.outlines && *ctx.outlines && actions.reveal_placement) {
        const auto state = view.track_state ? view.track_state->index : 0;
        if (const auto ordinal = (*ctx.outlines)->placement(view.current, selected, state)) {
            ImGui::SameLine();
            if (ImGui::SmallButton("Inspect geometry")) {
                actions.reveal_placement(*ordinal);
            }
            ImGui::SetItemTooltip("Reveal this detector element in the Geometry tree");
        }
    }
    if (!workspace) {
        const auto count = std::min<std::size_t>(3, view.fields.size());
        for (const auto &[key, value] : std::span(view.fields).first(count)) {
            ImGui::TextWrapped("%s  %s", key.c_str(), value.c_str());
        }
        view.reset_inspector_scroll = false;
        return;
    }
    if (view.reset_inspector_scroll || ImGui::IsWindowAppearing()) {
        ImGui::SetNextWindowScroll({0.f, 0.f});
    }
    detailFields("##fields", view.fields, view.track_state ? 4.f : 0.f);
    if (view.track_state) {
        trackStateDetails(view, actions);
    }
    if (view.current.selection == selected) {
        view.reset_inspector_scroll = false;
    }
}

} // namespace

void renderSelectionPanel(UiState &state, const ViewerUiContext &ctx, const UiActions &actions,
                          float scene_right) {
    // The tree is lazy. Just checking for a selection must never construct it.
    auto *tree = ctx.geometry && ctx.has_detector && actions.geometry_tree ? actions.geometry_tree()
                                                                           : nullptr;
    const bool geometry = tree && tree->selection() != none;
    const bool event = ctx.events && ctx.events->current.selection.has_value();
    if (!geometry && !event) {
        return;
    }

    // Inspecting the element linked to a hit keeps the original hit available.
    if (!geometry || !event || tree->resetInspector) {
        state.inspect_event = !geometry;
    }
    const bool workspace = state.mode == DesktopMode::Advanced;
    const auto &vp = *ImGui::GetMainViewport();
    const float width = std::clamp(vp.WorkSize.x - 24.f, 180.f, workspace ? 326.f : 290.f);
    const float height = std::clamp(vp.WorkSize.y - 86.f, 140.f, 324.f);
    const float x = std::max(vp.WorkPos.x + 12.f, scene_right - width - 12.f);
    // Use different IDs so the floating Explore window never changes the
    // saved position or dock of its Workspace counterpart.
    const char *title = workspace ? "Selection" : "Selection###ExploreSelection";
    ImGuiWindowFlags flags = ImGuiWindowFlags_NoFocusOnAppearing;
    const bool reset = workspace && std::exchange(state.reset_selection_layout, false);
    const auto placement = reset ? ImGuiCond_Always : ImGuiCond_FirstUseEver;
    // The viewport work area is updated a frame after the first menu bar.
    const float top = std::max(vp.WorkPos.y, vp.Pos.y + ImGui::GetFrameHeight() + 10.f);
    ImGui::SetNextWindowPos({x, top + 12.f}, placement);
    if (workspace) {
        if (reset) {
            ImGui::SetNextWindowDockID(0);
        }
        ImGui::SetNextWindowSize({width, height}, placement);
        ImGui::SetNextWindowSizeConstraints({std::min(width, 248.f), 140.f}, vp.WorkSize);
    } else {
        flags |= ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings |
                 ImGuiWindowFlags_AlwaysAutoResize;
        ImGui::SetNextWindowSizeConstraints({width, 0.f}, {width, height});
    }
    ImGui::SetNextWindowBgAlpha(.96f);
    bool open = true;
    const bool picked =
        state.inspect_event ? ctx.events->reset_inspector_scroll : tree->resetInspector;
    const bool visible = ImGui::Begin(title, &open, flags);
    // A docked inspector may reappear behind a sibling tab. Bring it forward
    // once per new pick, leaving manual tab changes alone afterwards.
    if (workspace && picked && ImGui::IsWindowDocked() && !ImGui::IsWindowCollapsed()) {
        state.focus_selection = true;
    }
    if (visible) {
        if (geometry && event) {
            constexpr const char *tabs[] = {"Detector", "Event"};
            int tab = state.inspect_event ? 1 : 0;
            if (segmented("selection", tab, tabs)) {
                state.inspect_event = tab == 1;
            }
        }
        if (state.inspect_event) {
            selectionDetails(*ctx.events, ctx, actions, workspace);
        } else {
            geometryDetails(*tree, ctx, actions, workspace);
        }
        if (!workspace && ImGui::TextLink(state.inspect_event ? "Event details in Workspace"
                                                              : "Properties and event links")) {
            state.setMode(DesktopMode::Advanced);
            state.focus_selection = true;
        }
    }
    ImGui::End();
    if (workspace && std::exchange(state.focus_selection, false)) {
        ImGui::SetWindowFocus(title);
    }
    const bool escape = !ImGui::GetIO().WantTextInput && !ImGui::IsAnyItemActive() &&
                        !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup) &&
                        ImGui::Shortcut(ImGuiKey_Escape, ImGuiInputFlags_RouteGlobal);
    if (!open || escape) {
        if (geometry) {
            actions.geometry_action(GeometryAction::Clear, 0);
        }
        if (event) {
            actions.clear_event_selection();
        }
    }
}

} // namespace nodehammer::viewer::ui
