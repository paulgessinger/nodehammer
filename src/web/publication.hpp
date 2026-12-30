#pragma once

#include <nodehammer/event_recording.hpp>

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace nodehammer::web {

/// Only the published file name belongs here. Local paths and live connection
/// details are deliberately outside the sidecar's data model.
struct PublicationEvents {
    std::string source{};
    std::string initialEvent{};
    std::optional<std::size_t> event_index{};
    std::optional<double> event_world_scale{};
    std::optional<double> event_energy_scale{};
    std::string event_format{"auto"};
};

/// Empty for application mode (no archive, events or scale).
[[nodiscard]] std::string publicationManifest(std::string_view archive, bool lock,
                                              const PublicationEvents &events,
                                              std::string_view title = {},
                                              std::string_view view_defaults = {});

/// Validate the selection and derive a site-relative name from the snapshot.
/// Native publishing only needs the index and selected event of a large run.
[[nodiscard]] std::string publicationFileName(std::uint64_t size,
                                              const EventRecording::ReadAt &read, bool nhe,
                                              const PublicationEvents &events);
[[nodiscard]] std::string publicationFileName(std::span<const std::byte> bytes, bool nhe,
                                              const PublicationEvents &events);

} // namespace nodehammer::web
