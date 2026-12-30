#pragma once

#include <viewer/event_inspector.hpp>
#include <viewer/event_render_data.hpp>

#include <nodehammer/diagnostics.hpp>
#include <nodehammer/event_recording.hpp>
#include <nodehammer/event_scene.hpp>

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nodehammer::viewer {

struct EventDetector;

/// Browser sources retain only their checked index and the current event.
/// Callback lifetime pins the matching File or immutable HTTP resource.
struct BrowserRecording {
    EventIndex index;
    std::function<void(std::uint32_t, std::span<const EventIndexEntry>)> fetch;
    bool published{};
};

struct EventSource {
    std::vector<EventScene> events;
    DiagnosticList diags;
    std::shared_ptr<const EventDetector> detector{};
    std::shared_ptr<const EventRecording> recording{};
    std::shared_ptr<const BrowserRecording> browser{};
    std::size_t ordinal{};
    bool published{};          ///< Only a manifest resource can be reopened from a shared URL.
    std::string project_key{}; ///< Nonempty only for an archive or project file.
    bool live{};               ///< Keep provenance after a producer disconnects.

    [[nodiscard]] std::size_t size() const;
    [[nodiscard]] std::string key(std::size_t i) const;
    [[nodiscard]] std::size_t find(std::string_view key,
                                   std::optional<std::size_t> position = {}) const;
    [[nodiscard]] EventScene read(std::size_t i) const;
};

/// Only the selected event has display geometry. Copying a source handle
/// shares the immutable rows, including those with no drawable coordinates.
struct EventView {
    EventSource source;
    EventRenderData current;
    std::size_t index{};
    std::optional<std::size_t> loading_index{};
    bool show_detector{true};
    bool dark_background{true};
    bool show_outlines{true};
    std::size_t visible_outlines{};
    std::string outline_note;
    EventFields fields;
    std::optional<TrackStateInspection> track_state;
    bool reset_inspector_scroll{};

    /// Format metadata only when the selection changes.
    void select(std::optional<EventSelection> picked);
    void selectState(std::size_t state_index);
    void clearHiddenSelection();
    void applyStyles(EventRenderData &result);

    [[nodiscard]] EventRenderData prepare(std::size_t next, const EventDisplayOptions &options);
    [[nodiscard]] EventRenderData prepare(const EventSource &candidate, std::size_t next,
                                          const EventDisplayOptions &options);

  private:
    struct LayerStyle {
        bool visible;
        glm::vec3 color;
        float energy_cut;
    };
    std::map<std::pair<EventKind, std::string>, LayerStyle> styles_;
};

/// Seek recordings from disk. Interpret a single record without a footer too.
/// On inconclusive auto detection, save the original bytes for a reader choice.
[[nodiscard]] EventSource openEventPath(const std::filesystem::path &path,
                                        std::string_view format = "auto",
                                        std::optional<double> energy_scale = {},
                                        std::string *undecided_json = nullptr);

/// Read the event map in source order. The scale converts Phoenix energies
/// to GeV. EDM4hep already supplies GeV. An empty map cannot be displayed.
[[nodiscard]] EventSource loadEvents(std::string_view json, std::string_view format = "auto",
                                     std::optional<double> energy_scale = std::nullopt,
                                     std::string *undecided_json = nullptr);

/// A producer step must have exactly one event. Stop at a second key,
/// before parsing its payload.
[[nodiscard]] EventSource loadSingleEvent(std::string_view json, std::string_view format,
                                          std::optional<double> energy_scale = std::nullopt);

/// Two synthetic collisions and a close-up of ODD sensor associations.
[[nodiscard]] EventSource demoEvents();

} // namespace nodehammer::viewer
