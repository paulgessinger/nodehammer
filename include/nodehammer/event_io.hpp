#pragma once

#include <nodehammer/diagnostics.hpp>
#include <nodehammer/event_scene.hpp>
#include <span>
#include <string_view>
#include <vector>

namespace nodehammer {

struct EventReadResult {
    std::vector<EventScene> events;
    DiagnosticList diags;
};

struct EventReadOptions {
    double energyToGeV{1}; ///< Phoenix only. Other formats require 1.
};

struct EventFormat {
    std::string_view name, label, extension;
    bool configurableEnergy;
};

/// Built-in readers in menu order. All views have library lifetime.
/// Extensions are hints only. Both JSON readers use .json.
[[nodiscard]] NH_API std::span<const EventFormat> eventReadFormats() noexcept;

/// Decode in-memory data in source order. Throws Error on unknown format,
/// incompatible options or malformed input.
[[nodiscard]] NH_API EventReadResult fromEventData(std::string_view input, std::string_view format,
                                                   EventReadOptions options = {});

/// Decode a single ATLAS JiveXML Event without loading external resources.
[[nodiscard]] NH_API EventReadResult fromJiveXml(std::string_view xml);

} // namespace nodehammer
