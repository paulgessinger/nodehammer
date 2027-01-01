#include "publish_dialog.hpp"

#include "ui_context.hpp"

#include <imgui.h>

#include <algorithm>
#include <utility>

namespace nodehammer::viewer::ui {
namespace {

#ifndef __EMSCRIPTEN__
// Keep paths editable even on builds without native file dialogs. Resize the
// UTF-8 string on demand rather than truncating deep paths to a fixed buffer.
bool pathField(const UiActions &actions, PublishPath field, const char *label, const char *hint,
               std::string &value) {
    ImGui::PushID(label);
    ImGui::TextUnformatted(label);
    float width = -1.f;
    if (actions.pick_publish_path) {
        width = -ImGui::CalcTextSize("Browse...").x - ImGui::GetStyle().FramePadding.x * 2.f -
                ImGui::GetStyle().ItemSpacing.x;
    }
    ImGui::SetNextItemWidth(width);
    const bool edited = ImGui::InputTextWithHint(
        "##path", hint, value.data(), value.capacity() + 1, ImGuiInputTextFlags_CallbackResize,
        [](ImGuiInputTextCallbackData *data) {
            auto &path = *static_cast<std::string *>(data->UserData);
            path.resize(static_cast<std::size_t>(data->BufTextLen));
            data->Buf = path.data();
            return 0;
        },
        &value);
    if (actions.pick_publish_path) {
        ImGui::SameLine();
        if (ImGui::Button("Browse...")) {
            actions.pick_publish_path(field);
        }
    }
    ImGui::PopID();
    return edited;
}
#endif

void jsonReader(PublishDialog &draft) {
    const auto formats = eventReadFormats();
    const auto selected = std::ranges::find(formats, draft.json_reader, &EventFormat::name);
    std::string preview = selected == formats.end() ? "Auto" : std::string(selected->label);
    if (draft.energy_scale) {
        preview += *draft.energy_scale == 1. ? " (GeV)" : " (MeV)";
    }
    if (ImGui::BeginCombo("JSON reader", preview.c_str())) {
        if (ImGui::Selectable("Auto", draft.json_reader == "auto")) {
            draft.json_reader = "auto";
            draft.energy_scale.reset();
        }
        for (const auto &reader : formats) {
            if (reader.extension != ".json") {
                continue;
            }
            const auto choice = [&](const char *suffix, std::optional<double> scale) {
                const auto label = std::string(reader.label) + suffix;
                if (ImGui::Selectable(label.c_str(), preview == label)) {
                    draft.json_reader = reader.name;
                    draft.energy_scale = scale;
                }
            };
            if (reader.configurableEnergy) {
                choice(" (GeV)", 1.);
                choice(" (MeV)", 0.001);
            } else {
                choice("", std::nullopt);
            }
        }
        ImGui::EndCombo();
    }
    if (draft.json_reader == "auto") {
        ImGui::TextWrapped("Auto assumes GeV for Phoenix. Choose Phoenix (MeV) for MeV inputs.");
    }
}

void eventOptions(PublishDialog &draft, const UiActions &actions) {
    ImGui::SeparatorText("Event data");
    if (!draft.project.empty() &&
        ImGui::RadioButton("Project contents only", draft.source == PublishSource::Project)) {
        draft.source = PublishSource::Project;
    }
    if (!draft.published.source.empty()) {
        if (ImGui::RadioButton("Keep published recording",
                               draft.source == PublishSource::Published)) {
            draft.source = PublishSource::Published;
        }
        ImGui::SameLine();
        ImGui::TextDisabled("%s", draft.published.source.c_str());
    }
    if (ImGui::RadioButton("Include a recording", draft.source == PublishSource::File)) {
        draft.source = PublishSource::File;
    }
    if (draft.source == PublishSource::File) {
#ifdef __EMSCRIPTEN__
        if (ImGui::Button("Choose file...")) {
            actions.pick_publish_path(PublishPath::Recording);
        }
        ImGui::SameLine();
        ImGui::TextWrapped("%s", draft.recording.empty() ? "Indexed .nhe or .json"
                                                         : draft.recording.c_str());
#else
        if (pathField(actions, PublishPath::Recording, "Recording", "Indexed .nhe or .json",
                      draft.recording)) {
            draft.recordingChanged();
        }
#endif
        if (draft.isJson()) {
            jsonReader(draft);
        }
    }
    if (draft.source == PublishSource::Project) {
        if (!draft.published.source.empty()) {
            ImGui::TextWrapped("The site's separate recording will be omitted.");
        }
        return;
    }
    if (draft.source == PublishSource::Published) {
        ImGui::Checkbox("Keep published start", &draft.keep_start);
        if (draft.keep_start) {
            ImGui::SameLine();
            if (draft.published.initialEvent.empty()) {
                ImGui::TextDisabled("Index %zu", draft.published.event_index.value_or(0));
            } else {
                ImGui::TextDisabled("%s", draft.published.initialEvent.c_str());
            }
        }
    }
    if (draft.source == PublishSource::File || !draft.keep_start) {
        ImGui::SetNextItemWidth(150.f);
        ImGui::InputInt("Initial event index", draft.source == PublishSource::File
                                                   ? &draft.index
                                                   : &draft.published_index);
        ImGui::SetItemTooltip("The first event is index 0.");
    }
    ImGui::TextWrapped("The package will include the entire recording.");
#ifdef __EMSCRIPTEN__
    ImGui::TextWrapped(
        "For files over 64 MiB use Publish on desktop or nodehammer project publish.");
#endif
}

} // namespace

bool renderPublishDialog(PublishDialog &draft, const UiActions &actions) {
    constexpr auto title = "Publish package";
    if (std::exchange(draft.opening, false)) {
        ImGui::OpenPopup(title);
    }
    const auto *vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->GetWorkCenter(), ImGuiCond_Appearing, {0.5f, 0.5f});
    ImGui::SetNextWindowSize({std::min(550.f, vp->WorkSize.x - 20.f),
                              std::min(platform::kIsWeb ? 470.f : 600.f, vp->WorkSize.y - 20.f)},
                             ImGuiCond_Appearing);
    if (!ImGui::BeginPopupModal(title, nullptr, ImGuiWindowFlags_NoSavedSettings)) {
        return !draft.finished;
    }
    if (draft.finished) {
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return false;
    }
    ImGui::BeginDisabled(draft.busy);
    if (ImGui::BeginChild("##options", {0.f, -ImGui::GetFrameHeightWithSpacing() - 6.f})) {
        ImGui::SeparatorText("Package contents");
        ImGui::TextWrapped("Web viewer%s%s", draft.project.empty() ? "" : " and ",
                           draft.project.c_str());
        if (!draft.title.empty()) {
            ImGui::TextWrapped("Site title    %s", draft.title.c_str());
        }
        if (draft.omitted_settings) {
            ImGui::TextWrapped("Some site settings cannot be copied safely. Only a plain title "
                               "and supported view defaults are retained.");
        }
        if (draft.scale) {
            ImGui::Text("Detector units per mm    %g", *draft.scale);
        } else {
            ImGui::TextDisabled("Detector units from catalog, otherwise mm");
        }
        if (draft.session_units_override) {
            ImGui::TextWrapped("The current unit override is temporary. Set the detector units "
                               "in Project to publish that scale.");
        }
        if (!draft.archive_files.empty()) {
            ImGui::TextWrapped("These files are already inside the project and will be shared:");
            for (const auto &file : draft.archive_files) {
                ImGui::TextWrapped("  %s", file.c_str());
            }
        }
        if (draft.locked_copy) {
            ImGui::TextWrapped("The downloaded copy keeps project editing locked. "
                               "The original site stays unchanged. Private overlays are excluded.");
        } else if (!draft.project.empty()) {
            ImGui::Checkbox("Lock project editing", &draft.lock);
            ImGui::SetItemTooltip("Anyone with the package can still read every file.");
        }
        eventOptions(draft, actions);
#ifndef __EMSCRIPTEN__
        ImGui::SeparatorText("Deployment");
        pathField(actions, PublishPath::Destination, "Output folder",
                  "Choose a new or empty folder", draft.destination);
        pathField(actions, PublishPath::Runtime, "Web runtime folder", "Detect automatically",
                  draft.runtime);
#endif
        if (!draft.error.empty()) {
            ImGui::Spacing();
            ImGui::TextWrapped("%s", draft.error.c_str());
        }
    }
    ImGui::EndChild();
    ImGui::Separator();
    const bool cancel =
        ImGui::Button("Cancel") || (!draft.busy && ImGui::IsKeyPressed(ImGuiKey_Escape));
    ImGui::SameLine();
    const bool missing = (draft.source == PublishSource::File && draft.recording.empty()) ||
                         (draft.source == PublishSource::Project && draft.project.empty()) ||
                         (!platform::kIsWeb && draft.destination.empty());
    ImGui::BeginDisabled(missing);
    if (ImGui::Button(platform::kIsWeb ? "Download package" : "Publish") && !cancel) {
        actions.publish_package();
    }
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    if (draft.busy) {
        ImGui::SameLine();
        ImGui::TextDisabled("Preparing package...");
    }
    const bool done = cancel || draft.finished;
    if (done) {
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
    return !done;
}

} // namespace nodehammer::viewer::ui
