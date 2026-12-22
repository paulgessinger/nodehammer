#include "event_panel.hpp"

#include <viewer/event_source.hpp>

#include <glm/gtc/type_ptr.hpp>
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <span>

namespace nodehammer::viewer::ui {
namespace {

void eventSelector(const EventView &view, float scale, const UiActions &actions) {
    const auto &events = view.source.events;
    auto next = view.index;
    ImGui::BeginDisabled(next == 0);
    if (ImGui::ArrowButton("##previous", ImGuiDir_Left)) {
        --next;
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(next + 1 == events.size());
    if (ImGui::ArrowButton("##next", ImGuiDir_Right)) {
        ++next;
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-1.f);
    if (ImGui::BeginCombo("##event", view.current.source.key().c_str())) {
        for (std::size_t i = 0; i < events.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            if (ImGui::Selectable(events[i].key().c_str(), i == view.index)) {
                next = i;
            }
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    if (next != view.index) {
        actions.select_event(next, scale);
    }
    const auto &scene = view.current.source;
    ImGui::TextDisabled("Run %s    Event %s", scene.runNumber().value_or("-").c_str(),
                        scene.eventNumber().value_or("-").c_str());
}

void selectionDetails(const EventView &view, const UiActions &actions) {
    if (!view.current.selection) {
        ImGui::TextDisabled("Click an event object to inspect it.");
        return;
    }
    const auto selected = *view.current.selection;
    const auto &layer = view.current.layers.at(selected.layer);
    ImGui::SeparatorText("Selection");
    ImGui::TextWrapped("%s  %s[%zu]", eventKindName(layer.kind), layer.name.c_str(), selected.row);
    if (ImGui::SmallButton("Clear selection")) {
        actions.clear_event_selection();
        return;
    }
    if (ImGui::BeginChild("##fields", {0.f, ImGui::GetTextLineHeightWithSpacing() * 8.f})) {
        for (const auto &[key, value] : view.fields) {
            ImGui::TextWrapped("%s  %s", key.c_str(), value.c_str());
        }
    }
    ImGui::EndChild();
}

void layerControls(EventLayer &layer, const UiActions &actions) {
    bool changed = ImGui::Checkbox("##visible", &layer.visible);
    ImGui::SameLine();
    changed |= ImGui::ColorEdit3("##color", glm::value_ptr(layer.color),
                                 ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoLabel);
    ImGui::SameLine();
    ImGui::TextUnformatted(layer.name.c_str());
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s\n%zu of %zu rows have display geometry", layer.name.c_str(),
                          layer.drawable_rows, layer.rows);
    }
    ImGui::TextDisabled("%s  %zu / %zu", eventKindName(layer.kind), layer.drawable_rows,
                        layer.rows);
    if (layer.has_energy) {
        float cut = layer.energy_cut;
        ImGui::SetNextItemWidth(-1.f);
        if (ImGui::DragFloat("##cut", &cut, 0.01f, 0.f, 1.e6f, "|E| >= %.3f GeV",
                             ImGuiSliderFlags_AlwaysClamp) &&
            std::isfinite(cut)) {
            layer.energy_cut = std::max(cut, 0.f);
            changed = true;
        }
    }
    if (changed) {
        actions.event_changed();
    }
}

} // namespace

void renderEventPanel(bool *open, const ViewerUiContext &ctx, const UiActions &actions) {
    if (!ImGui::Begin("Events", open)) {
        ImGui::End();
        return;
    }
    auto &view = *ctx.events;
    if (ImGui::Button("Load ODD demo")) {
        actions.demo_events();
    }
    if (!view.current.source.valid()) {
        ImGui::Spacing();
        ImGui::TextWrapped("Add a JSON file in Project. Right-click it to choose Phoenix (GeV or "
                           "MeV) or EDM4hep.");
        ImGui::End();
        return;
    }
    ImGui::SameLine();
    if (ImGui::Button("Unload")) {
        actions.clear_events();
        ImGui::End();
        return;
    }
    ImGui::Separator();
    eventSelector(view, ctx.cfg.event_world_scale, actions);
    if (ImGui::Button("Frame event")) {
        actions.frame_event();
    }
    if (ctx.has_detector) {
        ImGui::SameLine();
        if (ImGui::Checkbox("Detector", &view.show_detector)) {
            actions.event_changed();
        }
    }
    if (ImGui::Checkbox("Ignore detector cut", &ctx.cfg.event_full_azimuth)) {
        actions.event_changed();
    }
    if (ImGui::Checkbox("Dark background", &view.dark_background)) {
        actions.event_changed();
    }
    ImGui::TextDisabled("Detector units");
    ImGui::SameLine();
    const float scale = ctx.cfg.event_world_scale;
    if (ImGui::RadioButton("mm", scale == 1.f) && scale != 1.f) {
        actions.select_event(view.index, 1.f);
    }
    ImGui::SameLine();
    if (ImGui::RadioButton("cm", scale == 0.1f) && scale != 0.1f) {
        actions.select_event(view.index, 0.1f);
    }
    if (scale != 1.f && scale != 0.1f) {
        ImGui::TextDisabled("%.6g world units per mm", static_cast<double>(scale));
    }
    if (view.source.diags.size() &&
        ImGui::TreeNode("notes", "Import notes (%zu)", view.source.diags.size())) {
        // Wrapped notes have variable heights. Bound the work per frame
        // even for files with many unsupported collections or events.
        constexpr std::size_t max_notes = 100;
        const auto &notes = view.source.diags;
        const auto count = std::min(max_notes, notes.size());
        for (const auto &note : std::span<const Diagnostic>{notes.begin(), count}) {
            ImGui::TextWrapped("%s  %s  %s", note.code.c_str(), note.context.c_str(),
                               note.message.c_str());
        }
        if (count < notes.size()) {
            ImGui::TextDisabled("%zu more notes omitted", notes.size() - count);
        }
        ImGui::TreePop();
    }
    ImGui::TextDisabled("%u draws   %u instances", ctx.event_draws, ctx.event_instances);
    selectionDetails(view, actions);
    ImGui::SeparatorText("Collections");
    if (!view.current.instance_count) {
        ImGui::TextWrapped("No drawable positions or directions in this event.");
    }
    for (std::size_t i = 0; i < view.current.layers.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        layerControls(view.current.layers[i], actions);
        ImGui::PopID();
        ImGui::Spacing();
    }
    ImGui::End();
}

} // namespace nodehammer::viewer::ui
