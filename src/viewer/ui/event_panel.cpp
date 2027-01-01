#include "event_panel.hpp"

#include "controls.hpp"
#include "icon_font.hpp"

#include <viewer/calo_projection.hpp>
#include <viewer/event_outlines.hpp>
#include <viewer/event_source.hpp>
#include <viewer/event_step.hpp>
#include <viewer/project_manifest.hpp>

#include <glm/gtc/type_ptr.hpp>
#include <imgui.h>
#include <nodehammer/event_io.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <limits>
#include <span>

namespace nodehammer::viewer::ui {
namespace {

void formatChoices(const std::function<void(std::string_view, std::optional<double>)> &choose) {
    for (const auto &format : eventReadFormats()) {
        const std::string label(format.label);
        if (ImGui::Selectable((label + (format.configurableEnergy ? " (GeV)" : "")).c_str())) {
            choose(format.name, format.configurableEnergy ? std::optional{1.} : std::nullopt);
        }
        if (format.configurableEnergy && ImGui::Selectable((label + " (MeV)").c_str())) {
            choose(format.name, 0.001);
        }
    }
}

constexpr ImVec2 kTransportButton{28.f, 28.f};

std::size_t eventArrows(const EventView &view, bool transport) {
    const auto count = view.source.size();
    const auto target = view.loading_index.value_or(view.index);
    auto next = target;
    ImGui::BeginDisabled(target == 0);
    if (transport ? ImGui::Button(ICON_FA_CHEVRON_LEFT, kTransportButton)
                  : ImGui::ArrowButton("##previous", ImGuiDir_Left)) {
        --next;
    }
    ImGui::SetItemTooltip("Previous event");
    ImGui::EndDisabled();
    if (transport) {
        const auto label = view.loading_index ? std::format("Loading {}", target + 1)
                           : count >= 10000   ? std::format("{} / {}", target + 1, count)
                                              : std::format("Event {} / {}", target + 1, count);
        const float gap = 2.f + std::max(0.f, (88.f - ImGui::CalcTextSize(label.c_str()).x) * .5f);
        ImGui::SameLine(0.f, gap);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(label.c_str());
        ImGui::SameLine(0.f, gap);
    } else {
        ImGui::SameLine();
    }
    ImGui::BeginDisabled(target + 1 >= count);
    if (transport ? ImGui::Button(ICON_FA_CHEVRON_RIGHT, kTransportButton)
                  : ImGui::ArrowButton("##next", ImGuiDir_Right)) {
        ++next;
    }
    ImGui::SetItemTooltip("Next event");
    ImGui::EndDisabled();
    return next;
}

void collisionButton(const ViewerUiContext &ctx, const UiActions &actions, bool live,
                     bool transport) {
    const char *reason = nullptr;
    if (!ctx.collision_playing) {
        if (!ctx.events->current.instance_count) {
            reason = "This event has no drawable objects.";
        } else if (live && ctx.event_step->monitor && !ctx.events_paused) {
            reason = "Pause monitoring to animate one event.";
        } else if (ctx.quality.debug_view != DebugView::Off) {
            reason = "Turn off the debug view to play.";
        }
    }
    const char *label = ctx.collision_playing ? "Skip collision" : "Play collision";
    const char *icon = ctx.collision_playing ? ICON_FA_STOP : ICON_FA_PLAY;
    ImGui::BeginDisabled(reason != nullptr);
    if (transport ? ImGui::Button(icon, kTransportButton) : ImGui::Button(label)) {
        actions.play_collision(!ctx.collision_playing);
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        if (reason || transport) {
            ImGui::SetTooltip("%s", reason ? reason : label);
        } else if (!ctx.collision_playing) {
            ImGui::SetTooltip("Stylized sweep from the detector origin. Timing is illustrative.");
        }
    }
    ImGui::EndDisabled();
}

} // namespace

// Keep Stop reachable during decode, even before the first event arrives.
bool renderLiveControls(const ViewerUiContext &ctx, const UiActions &actions) {
    if (!ctx.event_connection_error.empty()) {
        ImGui::TextWrapped("%.*s", static_cast<int>(ctx.event_connection_error.size()),
                           ctx.event_connection_error.data());
        return false;
    }
    if (ctx.event_stopping) {
        ImGui::TextDisabled("Session stopped");
        return false;
    }
    if (!ctx.event_step) {
        if (ctx.cfg.live_events) {
            ImGui::TextDisabled("Waiting for producer...");
        }
        return false;
    }
    const auto &step = *ctx.event_step;
    const auto status = step.status();
    if (step.monitor && ctx.events_paused) {
        ImGui::TextDisabled("Monitor paused");
    } else {
        ImGui::TextDisabled("%s   Step %llu", step.monitor ? "Monitor" : "Live",
                            static_cast<unsigned long long>(step.sequence));
    }
    ImGui::SetItemTooltip("Session %s", step.session.c_str());
    if (status == StepStatus::Failed) {
        ImGui::TextWrapped("%s", step.error().c_str());
        if (!step.failedWhileAttached()) {
            return false;
        }
    }
    if (status == StepStatus::Cancelled || status == StepStatus::Stop) {
        ImGui::TextDisabled("%s", status == StepStatus::Stop ? "Stopped" : "Cancelled");
        return false;
    }
    // Monitoring can replace a step between mouse-down and mouse-up.
    // Keep a stable control ID for the lifetime of the publishing job.
    if (step.monitor) {
        ImGui::PushID(step.session.c_str());
        if (ImGui::Button(ctx.events_paused ? "Resume" : "Pause")) {
            actions.pause_events(!ctx.events_paused);
        }
    } else {
        ImGui::PushID(&step);
        ImGui::BeginDisabled(status != StepStatus::Presented);
        if (ImGui::Button("Next")) {
            actions.next_step();
        }
        ImGui::EndDisabled();
    }
    ImGui::SameLine();
    if (ImGui::Button("Stop")) {
        actions.stop_step();
    }
    ImGui::PopID();
    if (!step.monitor && status == StepStatus::Next) {
        ImGui::TextDisabled("Waiting for producer...");
    } else if (status == StepStatus::Loading && !ctx.events_paused) {
        if (ctx.quality.debug_view == DebugView::Overdraw) {
            ImGui::TextWrapped("Turn off Overdraw to display the event.");
        } else {
            ImGui::TextDisabled("Loading event...");
        }
    }
    return true;
}

void renderEventOrigin(const ViewerUiContext &ctx, const UiActions &actions) {
    const auto &source = ctx.events->source;
    const bool included = ctx.archive_manifest && !source.project_key.empty() &&
                          source.project_key == ctx.archive_manifest->event_source &&
                          ctx.events->index == ctx.archive_manifest->initial_index;
    ImGui::PushTextWrapPos();
    if (source.live) {
        ImGui::TextDisabled("Live  ·  Session only");
    } else if (source.published) {
        ImGui::TextDisabled("Published  ·  Separate recording");
    } else if (!source.project_key.empty()) {
        ImGui::TextDisabled("Project  ·  %s%s", source.project_key.c_str(),
                            included ? " (opening event)" : "");
    } else {
        ImGui::TextDisabled("Local  ·  Session only");
    }
    ImGui::PopTextWrapPos();
    const char *reason = nullptr;
    if (included && source.size() == 1) {
        reason = "Already included as the project's opening event.";
    } else if (ctx.viewer_locked) {
        reason = "Download the archive and open it in the application to edit a copy.";
    } else if (ctx.archive_fetch_pending) {
        reason = "Wait for the project to load.";
    } else if (!actions.include_event) {
        if (ctx.can_create_archive) {
            reason = "Choose File > Create archive from scene first.";
        } else if (ctx.is_archive_mode) {
            reason = "Select the config and geometry in Project. Check nodehammer.toml if present.";
        } else {
            reason = "Open a detector archive or build a scene and create an archive first.";
        }
    }
    constexpr auto label = "Include current event in project…";
    const auto width = ImGui::CalcTextSize(label).x + 2.f * ImGui::GetStyle().FramePadding.x;
    ImGui::BeginDisabled(reason != nullptr);
    if (ImGui::Button(width <= ImGui::GetContentRegionAvail().x ? label : "Include event…")) {
        actions.include_event();
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("%s",
                          reason ? reason : "Save a complete copy as the project's opening event.");
    }
}

void renderEventTransport(const ViewerUiContext &ctx, const UiActions &actions) {
    const auto &view = *ctx.events;
    ImGui::PushID("transport");
    ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(0, 0, 0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {4.f, 7.f});
    if (view.source.size() > 1) {
        const auto next = eventArrows(view, true);
        if (next != view.loading_index.value_or(view.index)) {
            actions.select_event(next, view.current.world_scale);
        }
        ImGui::SameLine(0.f, 2.f);
    }
    collisionButton(ctx, actions, false, true);
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    ImGui::PopID();
}

void renderCollisionControls(const ViewerUiContext &ctx, const UiActions &actions, bool live) {
    const auto &view = *ctx.events;
    const bool multiple = !live && view.source.size() > 1;
    const bool empty = !view.current.instance_count;
    if (empty && !multiple && !ctx.collision_cycle) {
        return;
    }

    // Narrow panels and touch layouts may need a separate line per checkbox.
    const auto beside = [](const char *label) {
        const auto &style = ImGui::GetStyle();
        const float width = ImGui::GetItemRectSize().x + style.ItemSpacing.x +
                            ImGui::GetFrameHeight() + style.ItemInnerSpacing.x +
                            ImGui::CalcTextSize(label).x;
        if (width <= ImGui::GetContentRegionAvail().x) {
            ImGui::SameLine();
        }
    };
    collisionButton(ctx, actions, live, false);
    beside("Auto");
    bool automatic = ctx.collision_auto;
    if (ImGui::Checkbox("Auto##collision", &automatic)) {
        actions.auto_collision(automatic);
    }
    ImGui::SetItemTooltip("Play on file navigation and new blocking steps. Monitoring stays live.");

    bool hide = ctx.collision_hide_unlit;
    if (ImGui::Checkbox("Hide unlit", &hide)) {
        actions.hide_unlit(hide);
    }
    ImGui::SetItemTooltip("Reveal event objects only as the pulse reaches them.\n"
                          "Sensor outlines and event picking return after the sweep.");
    if (multiple || ctx.collision_cycle) {
        beside("Cycle events");
        bool cycle = ctx.collision_cycle;
        // A pending seek or an empty event must never prevent stopping the loop.
        ImGui::BeginDisabled(!cycle && !ctx.collision_cycle_available);
        if (ImGui::Checkbox("Cycle events", &cycle)) {
            actions.cycle_events(cycle);
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip("%s",
                              !cycle && !ctx.collision_cycle_available
                                  ? "Finish loading or exporting and turn off the debug view."
                                  : "Play from this event, hold each result for 1.2 seconds,\n"
                                    "then advance. Wrap to the first event after the last.");
        }
        ImGui::EndDisabled();
    }
}

namespace {

void eventSelector(const EventView &view, float scale, const UiActions &actions) {
    const auto &events = view.source;
    const auto target = view.loading_index.value_or(view.index);
    auto next = eventArrows(view, false);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-1.f);
    if (ImGui::BeginCombo("##event", view.current.source.key().c_str())) {
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(events.size()));
        clipper.IncludeItemByIndex(static_cast<int>(target));
        while (clipper.Step()) {
            for (auto i = static_cast<std::size_t>(clipper.DisplayStart);
                 i < static_cast<std::size_t>(clipper.DisplayEnd); ++i) {
                ImGui::PushID(static_cast<int>(i));
                if (ImGui::Selectable(events.key(i).c_str(), i == target)) {
                    next = i;
                }
                ImGui::PopID();
            }
        }
        ImGui::EndCombo();
    }
    if (next != target) {
        actions.select_event(next, scale);
    }
    if (events.recording || events.browser) {
        ImGui::TextDisabled("NHE   %zu / %zu", view.index + 1, events.size());
        if (view.loading_index) {
            ImGui::SameLine();
            ImGui::TextDisabled("Loading %zu...", *view.loading_index + 1);
        }
    }
    const auto &scene = view.current.source;
    ImGui::TextDisabled("Run %s    Event %s", scene.runNumber().value_or("-").c_str(),
                        scene.eventNumber().value_or("-").c_str());
}

template <class Mode> bool modeCombo(const char *label, Mode &mode, const char *choices) {
    int index = static_cast<int>(mode);
    if (!ImGui::Combo(label, &index, choices)) {
        return false;
    }
    mode = static_cast<Mode>(index);
    return true;
}

void xrayControl(Config &cfg, const UiActions &actions) {
    constexpr std::array labels{"Off", "Selected", "All"};
    // Keep an outline-only CLI session identifiable until the user picks a mode.
    const char *preview = cfg.event_outline_xray
                              ? "Outlines only"
                              : labels.at(static_cast<std::size_t>(cfg.event_xray));
    if (ImGui::BeginCombo("X-ray", preview)) {
        for (std::size_t i = 0; i < labels.size(); ++i) {
            const auto mode = static_cast<EventXray>(i);
            const bool active = !cfg.event_outline_xray && cfg.event_xray == mode;
            if (ImGui::Selectable(labels[i], active) && !active) {
                cfg.event_outline_xray = false;
                cfg.event_xray = mode;
                actions.event_style_changed();
            }
            if (active) {
                ImGui::SetItemDefaultFocus();
            }
        }
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip(
        "Show occluded portions dimly through detector material.\n"
        "Selected includes the inspected object, linked hits or cells and their sensor outlines.\n"
        "All includes every visible event collection. Visibility and cuts still apply.");
}

// Keep the preview in the panel. Rebuilding the current event on every
// slider tick would repeatedly resample tracks and upload all instances.
void stagedSlider(const char *id, float &value, float min, float max, const char *format,
                  ImGuiSliderFlags flags = 0) {
    auto *storage = ImGui::GetStateStorage();
    const auto key = ImGui::GetID(id);
    constexpr float idle = std::numeric_limits<float>::quiet_NaN();
    float pending = storage->GetFloat(key, idle);
    if (!std::isfinite(pending)) {
        pending = value;
    }
    ImGui::SetNextItemWidth(-1.f);
    ImGui::SliderFloat(id, &pending, min, max, format, flags | ImGuiSliderFlags_AlwaysClamp);
    if (ImGui::IsItemDeactivatedAfterEdit() && std::isfinite(pending)) {
        value = std::clamp(pending, min, max);
    }
    storage->SetFloat(key, ImGui::IsItemActive() ? pending : idle);
}

void trackPaths(const EventRenderData &data, const UiActions &actions) {
    float field = data.field_z;
    bool all_states = data.all_states;
    const bool changed = ImGui::Checkbox("Include all track states", &all_states);
    ImGui::SetItemTooltip(
        "By default, curves and markers use accepted measurements on tracks with state flags.\n"
        "Enable to include passive material, holes and outliers, and show reference markers.\n"
        "Supplied trajectories stay unchanged. The inspector always lists every state.");
    stagedSlider("##field", field, -20.f, 20.f, "Fallback Bz   %.2f T");
    ImGui::SetItemTooltip("Uniform field for tracks with only initial parameters.\n"
                          "Supplied paths and fitted states are unchanged.");
    if (field != data.field_z || changed) {
        actions.event_paths_changed(field, all_states);
    }
}

void hitAndTrackControls(EventRenderData &data, const UiActions &actions) {
    const auto has = [&](EventKind kind) {
        return std::ranges::any_of(data.layers, [kind](const auto &l) { return l.kind == kind; });
    };
    const bool hits = has(EventKind::Hit);
    const bool tracks = has(EventKind::Track);
    if ((!hits && !tracks) || !ImGui::CollapsingHeader("Hits and tracks")) {
        return;
    }
    auto &style = data.style;
    bool visibility_changed = false;
    bool style_changed = false;
    ImGui::PushItemWidth(-ImGui::CalcTextSize("Track color").x -
                         ImGui::GetStyle().ItemInnerSpacing.x);
    if (hits) {
        visibility_changed |= modeCombo("Hits", style.hits, "All\0Selected only\0Hidden\0");
        ImGui::SetItemTooltip("Selected only shows the inspected hit or hits linked to the "
                              "selected track.\nHidden collections stay hidden.");
    }
    if (tracks) {
        visibility_changed |= modeCombo("States", style.states, "All\0Selected track\0Hidden\0");
        ImGui::SetItemTooltip("Choose which tracks show fitted state markers.");
        visibility_changed |= ImGui::Checkbox("Isolate selected track", &style.isolate_track);
        ImGui::SetItemTooltip("Select a track in the scene or a collection.\n"
                              "Clear the selection to see all tracks again.");
        style_changed |=
            modeCombo("Track color", style.track_color, "Collection\0Charge\0Momentum\0");
        ImGui::PushTextWrapPos(0.f);
        if (style.track_color == TrackColor::Charge) {
            ImGui::TextDisabled("+ coral, - blue. Neutral and unknown use the collection color.");
        } else if (style.track_color == TrackColor::Momentum) {
            ImGui::TextDisabled("|p| in GeV/c (log scale)\n0.1 blue, 1 teal, 10 gold, 100 pink. "
                                "Unknown uses the collection color.");
        }
        ImGui::PopTextWrapPos();
    }
    ImGui::PopItemWidth();

    if (ImGui::BeginTable("##sizes", hits && tracks ? 3 : 2)) {
        ImGui::TableSetupColumn("##labels", ImGuiTableColumnFlags_WidthFixed);
        if (hits) {
            ImGui::TableSetupColumn("Hits", ImGuiTableColumnFlags_WidthStretch);
        }
        if (tracks) {
            ImGui::TableSetupColumn("Tracks", ImGuiTableColumnFlags_WidthStretch);
        }
        ImGui::TableHeadersRow();
        const auto slider = [](const char *id, float &value, float min, float max,
                               const char *format) {
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-1.f);
            return ImGui::SliderFloat(id, &value, min, max, format, ImGuiSliderFlags_AlwaysClamp);
        };
        const auto row = [&](const char *label, const char *hint, float &hit, float &track,
                             float min, float max, const char *format) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(label);
            ImGui::SetItemTooltip("%s", hint);
            ImGui::PushID(label);
            bool changed = hits && slider("##hit", hit, min, max, format);
            changed |= tracks && slider("##track", track, min, max, format);
            ImGui::PopID();
            return changed;
        };
        style_changed |= row("Size", "Scale hit diameters and track widths in detector units.",
                             style.hit_scale, style.track_scale, 0.1f, 5.f, "%.2fx");
        style_changed |= row("Minimum", "Minimum on-screen size when zoomed out. Zero disables it.",
                             style.min_hit_pixels, style.min_track_pixels, 0.f, 10.f, "%.1f px");
        visibility_changed |= row("Opacity", "Zero hides the objects. One makes them opaque.",
                                  style.hit_opacity, style.track_opacity, 0.f, 1.f, "%.2f");
        ImGui::EndTable();
    }
    if (visibility_changed) {
        actions.event_visibility_changed();
    } else if (style_changed) {
        actions.event_style_changed();
    }
    if (tracks) {
        trackPaths(data, actions);
    }
}

void towerScaleControls(const EventRenderData &data, CaloStyle &style) {
    ImGui::PushItemWidth(-ImGui::CalcTextSize("Direction").x -
                         ImGui::GetStyle().ItemInnerSpacing.x);
    modeCombo("Quantity", style.quantity, "Energy\0Transverse energy\0");
    ImGui::SetItemTooltip("Scale tower lengths by absolute energy or its transverse component.\n"
                          "Cuts and the inspector always use the original energy.");
    modeCombo("Scaling", style.scale, "Linear\0Square root\0Logarithmic\0Asinh\0");
    ImGui::SetItemTooltip("Nonlinear scales use a fixed reference of 10 GeV across events.\n"
                          "Asinh is nearly linear at low energies and compresses long towers.");
    if (data.has_projected_towers) {
        modeCombo("Direction", style.direction, "Outward\0Centered\0");
        ImGui::SetItemTooltip(
            "Start projected towers at the calorimeter surface or center them on it.\n"
            "Supplied positions, explicit lengths and planar cell anchors stay unchanged.");
    }
    ImGui::PopItemWidth();
    stagedSlider("##calo_scale", style.length_per_gev, 1.f, 300.f, "Scale   %.1f mm/GeV",
                 ImGuiSliderFlags_Logarithmic);
    ImGui::SetItemTooltip("Adjust the height scale. Ctrl-click to enter a value.");
    stagedSlider("##calo_max", style.max_length, 10.f, 50000.f, "Max length   %.0f mm",
                 ImGuiSliderFlags_Logarithmic);
    ImGui::SetItemTooltip("Limit generated tower lengths. Ctrl-click to enter a value.");
}

void calorimeterControls(const EventRenderData &data, const UiActions &actions) {
    const bool project = data.projection && (data.surface_towers || data.fallback_towers);
    if ((!project && !data.has_scaled_towers) || !ImGui::CollapsingHeader("Calorimeter")) {
        return;
    }
    auto style = data.calo;
    if (project) {
        ImGui::BeginDisabled(data.projection_mismatch);
        ImGui::Checkbox("Use detector surfaces", &style.use_detector);
        ImGui::SetItemTooltip(
            "Place angular cells and clusters on the first marked surface.\n"
            "Missing surfaces use the default barrel or endcap. Counts are before energy cuts.");
        ImGui::EndDisabled();
        if (data.projection_mismatch) {
            ImGui::TextWrapped("Detector revision differs. Using default surfaces.");
        } else if (data.calo.use_detector) {
            ImGui::TextDisabled("%zu projected   %zu fallback", data.surface_towers,
                                data.fallback_towers);
            if (data.projection->truncated()) {
                ImGui::TextWrapped("Projection limit reached. Mark fewer or simpler volumes.");
            }
        }
    }
    if (data.has_scaled_towers) {
        towerScaleControls(data, style);
    }
    if (ImGui::SmallButton("Reset calorimeter")) {
        style = {};
    }
    if (style != data.calo) {
        actions.event_calo_changed(style);
    }
}

void collectionRows(const EventRenderData &data, std::size_t index, int reveal,
                    const UiActions &actions) {
    const auto count = data.layers.at(index).rows;
    if (count == 0) {
        ImGui::TextDisabled("Empty collection");
        return;
    }
    // Limit the scroll area, not the source rows. A large calorimeter
    // should neither push other collections away nor format offscreen rows.
    constexpr int max_visible = 8;
    constexpr std::size_t max_rows = std::numeric_limits<int>::max() - 1;
    const int rows = static_cast<int>(std::min(count, max_rows));
    const float step = ImGui::GetTextLineHeightWithSpacing();
    ImGui::SetNextWindowContentSize({0.f, step * static_cast<float>(rows)});
    if (reveal >= 0) {
        ImGui::SetNextWindowScroll(
            {0.f, step * static_cast<float>(std::max(0, reveal - max_visible / 2))});
    }
    const float height = step * static_cast<float>(std::min(rows, max_visible));
    if (ImGui::BeginChild("##rows", {0.f, height})) {
        ImGuiListClipper clipper;
        clipper.Begin(rows, step);
        while (clipper.Step()) {
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                const EventSelection ref{index, static_cast<std::size_t>(i)};
                const auto label = eventRowLabel(data, ref);
                ImGui::BeginDisabled(!eventRowVisible(data, ref));
                if (ImGui::Selectable(label.c_str(), data.selection == ref)) {
                    actions.select_event_row(index, ref.row, 0);
                }
                ImGui::EndDisabled();
            }
        }
    }
    ImGui::EndChild();
}

void layerControls(EventRenderData &data, std::size_t index, const UiActions &actions, bool basic) {
    auto &layer = data.layers.at(index);
    bool visibility_changed = false;
    if (!layer.inspect_only) {
        visibility_changed = ImGui::Checkbox("##visible", &layer.visible);
        ImGui::SameLine();
        if (!basic) {
            if (ImGui::ColorEdit3("##color", glm::value_ptr(layer.color),
                                  ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoLabel)) {
                actions.event_style_changed();
            }
            ImGui::SameLine();
        }
    }
    // Reveal a scene pick once. Keep manual scrolling and collapsing
    // available while the selection is unchanged.
    const auto selectedRow = [&]() {
        const auto selected = data.selection;
        return selected && selected->layer == index ? static_cast<int>(selected->row) : -1;
    };
    const int row = selectedRow();
    const auto key = ImGui::GetID("##last_row");
    auto *storage = ImGui::GetStateStorage();
    const bool reveal = row != storage->GetInt(key, -1) && row >= 0;
    if (reveal) {
        ImGui::SetNextItemOpen(true);
    }
    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_SpanAvailWidth;
    if (row >= 0) {
        flags |= ImGuiTreeNodeFlags_Selected;
    }
    const bool open = ImGui::TreeNodeEx("##collection", flags, "%s", layer.name.c_str());
    if (reveal && !ImGui::IsItemVisible()) {
        ImGui::SetScrollHereY(0.25f);
    }
    if (ImGui::IsItemHovered()) {
        const char *description = "";
        if (layer.kind == EventKind::MissingEnergy) {
            description = "\nTransverse arrows show nonzero missing ET on a nonlinear scale.";
        } else if (layer.kind == EventKind::Muon || layer.kind == EventKind::Electron ||
                   layer.kind == EventKind::Photon) {
            description = "\nFixed-size arrows show direction only. Both eta and phi are required.";
        }
        ImGui::SetTooltip("%s\n%zu rows, %zu drawable%s", layer.name.c_str(), layer.rows,
                          layer.drawable_rows, description);
    }
    if (layer.inspect_only) {
        ImGui::TextDisabled("%s  %zu rows, inspect only", eventKindName(layer.kind), layer.rows);
    } else if (!basic || open) {
        ImGui::TextDisabled("%s  %zu / %zu", eventKindName(layer.kind), layer.drawable_rows,
                            layer.rows);
    }
    if (layer.has_energy && (!basic || open)) {
        float cut = layer.energy_cut;
        ImGui::SetNextItemWidth(-1.f);
        if (ImGui::DragFloat("##cut", &cut, 0.01f, 0.f, 1.e6f, "|E| >= %.3f GeV",
                             ImGuiSliderFlags_AlwaysClamp) &&
            std::isfinite(cut)) {
            layer.energy_cut = std::max(cut, 0.f);
            visibility_changed = true;
        }
    }
    if (visibility_changed) {
        actions.event_visibility_changed();
    }
    if (open) {
        collectionRows(data, index, reveal ? row : -1, actions);
        ImGui::TreePop();
    }
    // A row clicked here is already in view. Remember it after the click
    // so the next frame won't scroll it away from the pointer.
    storage->SetInt(key, selectedRow());
}

void eventDisplayOptions(const ViewerUiContext &ctx, const UiActions &actions) {
    auto &view = *ctx.events;
    if (ImGui::Checkbox("Ignore detector cut", &ctx.cfg.event_full_azimuth)) {
        actions.event_style_changed();
    }
    xrayControl(ctx.cfg, actions);
    if (ImGui::Checkbox("Dark background", &view.dark_background)) {
        actions.event_style_changed();
    }
    ImGui::TextDisabled("Detector units");
    ImGui::SetItemTooltip("Session override. Save detector units in Project > Event settings.");
    ImGui::SameLine();
    const float scale = view.current.world_scale;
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
    if (view.current.has_elements) {
        if (ImGui::Checkbox("Sensor outlines", &view.show_outlines)) {
            actions.event_visibility_changed();
        }
        if (!view.outline_note.empty()) {
            ImGui::TextWrapped("%s", view.outline_note.c_str());
        } else if (view.show_outlines) {
            ImGui::TextDisabled("%zu visible outlines", view.visible_outlines);
        }
    }
}

void eventContents(const ViewerUiContext &ctx, const UiActions &actions, bool basic) {
    auto &view = *ctx.events;
    if (basic) {
        heading("Event source");
    }
    const bool live = renderLiveControls(ctx, actions);
    if (!live) {
        const ImVec2 size{-ImGui::GetFrameHeight() - ImGui::GetStyle().ItemSpacing.x, 0.f};
        if (basic ? primaryButton("Open events…", size) : ImGui::Button("Open events…")) {
            actions.pick_events("auto", std::nullopt);
        }
        ImGui::SameLine();
        if (ImGui::ArrowButton("##choose_reader", ImGuiDir_Down)) {
            ImGui::OpenPopup("Open events as");
        }
        ImGui::SetItemTooltip("Choose format and energy units");
        if (ImGui::BeginPopup("Open events as")) {
            formatChoices(actions.pick_events);
            ImGui::EndPopup();
        }
        if (actions.cancel_event_load) {
            ImGui::TextDisabled("Loading event...");
            ImGui::SameLine();
            if (ImGui::Button("Cancel")) {
                actions.cancel_event_load();
            }
        } else if (actions.resolve_format) {
            ImGui::TextWrapped("Could not identify the event format. Choose a reader.");
            formatChoices(actions.resolve_format);
            if (ImGui::Button("Cancel")) {
                actions.resolve_format({}, std::nullopt);
            }
        }
        const bool loaded = view.current.source.valid();
        if (loaded) {
            if (ImGui::Button("Unload", {basic ? -1.f : 0.f, 0.f})) {
                actions.clear_events();
                return;
            }
        } else if (!ctx.event_read_pending && !actions.cancel_event_load &&
                   !actions.resolve_format) {
            const ImVec2 button_size{basic ? -1.f : 0.f, 0.f};
            if (actions.open_default_events) {
                if (ImGui::Button("Load project events", button_size)) {
                    actions.open_default_events();
                }
            } else if (!ctx.cfg.published_events && ImGui::Button("Load ODD demo", button_size)) {
                actions.demo_events();
            }
        }
    }
    if (!view.current.source.valid()) {
        if (ctx.event_read_pending) {
            ImGui::TextDisabled("Loading events…");
        } else if (basic && !live && !actions.cancel_event_load && !actions.resolve_format) {
            ImGui::TextWrapped("Local event files are private to this session.");
        }
        return;
    }
    if (basic) {
        heading("Playback");
    } else {
        ImGui::Separator();
    }
    if (live) {
        ImGui::TextWrapped("%s", view.current.source.key().c_str());
    } else {
        eventSelector(view, view.current.world_scale, actions);
    }
    renderEventOrigin(ctx, actions);
    if (ImGui::Button("Frame event", {basic ? -1.f : 0.f, 0.f})) {
        actions.frame_event();
    }
    if (ctx.has_detector) {
        if (!basic) {
            ImGui::SameLine();
        }
        if (basic ? toggle("Show detector", view.show_detector)
                  : ImGui::Checkbox("Detector", &view.show_detector)) {
            actions.event_style_changed();
        }
    }
    renderCollisionControls(ctx, actions, live);
    if (!basic || ImGui::CollapsingHeader("Display options")) {
        eventDisplayOptions(ctx, actions);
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
    if (!basic) {
        ImGui::TextDisabled("%u draws   %u instances", ctx.event_draws, ctx.event_instances);
        hitAndTrackControls(view.current, actions);
        calorimeterControls(view.current, actions);
    }
    if (basic) {
        heading("Collections");
    } else {
        ImGui::SeparatorText("Collections");
    }
    if (!view.current.instance_count && !view.visible_outlines) {
        ImGui::TextWrapped("No drawable positions or directions in this event.");
    }
    for (std::size_t i = 0; i < view.current.layers.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        layerControls(view.current, i, actions, basic);
        ImGui::PopID();
        if (!basic) {
            ImGui::Spacing();
        }
    }
}

} // namespace

void renderBasicEvents(const ViewerUiContext &ctx, const UiActions &actions) {
    eventContents(ctx, actions, true);
}

void renderEventPanel(bool *open, const ViewerUiContext &ctx, const UiActions &actions) {
    if (ImGui::Begin("Events", open)) {
        eventContents(ctx, actions, false);
    }
    ImGui::End();
}

} // namespace nodehammer::viewer::ui
