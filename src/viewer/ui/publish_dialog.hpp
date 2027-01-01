#pragma once

#include <viewer/event_file.hpp>
#include <web/publication.hpp>

#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace nodehammer::viewer::ui {

struct UiActions;
enum class PublishPath { Recording, Destination, Runtime };
enum class PublishSource { Project, Published, File };

/// One modal session. The source and starting position belong to this package
/// alone. No private overlay, live connection or current URL selection is read.
struct PublishDialog {
    std::uint32_t project_id{};
    std::uint64_t generation{};
    std::string project;
    std::vector<std::string> archive_files;
    web::PublicationEvents published;
    std::string title;
    std::string view_defaults;
    bool omitted_settings{};
    std::optional<double> scale;
    bool session_units_override{};
    PublishSource source{PublishSource::Project};
    std::string recording;
    std::string json_reader{"auto"};
    std::optional<double> energy_scale;
    std::string destination;
    std::string runtime;
    int index{};
    int published_index{};
    bool keep_start{true};
    bool locked_copy{};
    bool lock{true};
    bool opening{true};
    bool busy{};
    bool finished{};
    std::string error;

    void setUnits(std::optional<float> units, std::optional<float> session) {
        // Auto explicitly clears the old deployment scale. Keep the original
        // precision when the configured scale has not changed.
        scale = units;
        if (units && published.event_world_scale &&
            static_cast<float>(*published.event_world_scale) == *units) {
            scale = published.event_world_scale;
        }
        session_units_override = session && session != units;
    }

    void recordingChanged() {
        index = 0;
        json_reader = "auto";
        energy_scale.reset();
    }

    [[nodiscard]] bool isJson() const {
        const auto &name = source == PublishSource::Published ? published.source : recording;
        return eventFileExtension(name, ".json");
    }

    [[nodiscard]] bool yieldsToPrompt(bool pending) const { return pending && !busy; }

    [[nodiscard]] bool outputLocked() const { return locked_copy || lock; }

    [[nodiscard]] web::PublicationEvents selection() const {
        const bool reuse = source == PublishSource::Published;
        auto events = reuse ? published : web::PublicationEvents{};
        // Only the validated, renamed file belongs in the resulting manifest.
        events.source.clear();
        events.event_world_scale = scale;
        if (source == PublishSource::File && isJson()) {
            events.event_format = json_reader;
            events.event_energy_scale = energy_scale;
        }
        if (source != PublishSource::Project && !(reuse && keep_start)) {
            const int selected = reuse ? published_index : index;
            if (selected < 0) {
                throw std::runtime_error("Choose a starting index of 0 or greater");
            }
            events.initialEvent.clear();
            events.event_index = static_cast<std::size_t>(selected);
        }
        return events;
    }
};

/// False on cancellation or completion, when the caller can release the draft.
bool renderPublishDialog(PublishDialog &draft, const UiActions &actions);

} // namespace nodehammer::viewer::ui
