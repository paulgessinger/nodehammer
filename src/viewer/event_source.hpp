#pragma once

#include <viewer/event_inspector.hpp>
#include <viewer/event_render_data.hpp>

#include <nodehammer/diagnostics.hpp>
#include <nodehammer/event_scene.hpp>

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nodehammer::viewer {

struct EventDetector;

struct EventSource {
    std::vector<EventScene> events;
    DiagnosticList diags;
    std::shared_ptr<const EventDetector> detector{};
};

/// Only the selected event has display geometry. Copying a source handle
/// shares the immutable rows, including those with no drawable coordinates.
struct EventView {
    EventSource source;
    EventRenderData current;
    std::size_t index{};
    bool show_detector{true};
    bool dark_background{true};
    bool show_outlines{true};
    std::size_t visible_outlines{};
    std::string outline_note;
    EventFields fields;

    /// Format metadata only when the selection changes.
    void select(std::optional<EventSelection> picked);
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

/// Read the event map in source order. The scale converts Phoenix energies
/// to GeV. EDM4hep already supplies GeV. An empty map cannot be displayed.
[[nodiscard]] EventSource loadEvents(std::string_view json, std::string_view format = "auto",
                                     std::optional<double> energy_scale = std::nullopt);

/// A producer step must have exactly one event. Stop at a second key,
/// before parsing its payload.
[[nodiscard]] EventSource loadSingleEvent(std::string_view json, std::string_view format,
                                          std::optional<double> energy_scale = std::nullopt);

/// Two synthetic collisions and a close-up of ODD sensor associations.
[[nodiscard]] EventSource demoEvents();

} // namespace nodehammer::viewer
