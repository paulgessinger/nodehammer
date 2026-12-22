#pragma once

#include <nodehammer/diagnostics.hpp>
#include <nodehammer/event_scene.hpp>

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace nodehammer {

/// How many canonical units one input (or output) unit represents.
/// For example, set energyToGeV to 0.001 for a producer using MeV.
struct PhoenixUnits {
    double lengthToMm{1};
    double energyToGeV{1};
    double timeToNs{1};
};

struct PhoenixResult {
    std::vector<EventScene> events;
    PhoenixUnits units;
    DiagnosticList diags;
};

/// Decode a Phoenix event map in file order. Throws Error on malformed data.
[[nodiscard]] NH_API PhoenixResult fromPhoenixJson(std::string_view json, PhoenixUnits units = {});

/// Encode an ordered event map. Identifiers are emitted as decimal or source
/// strings so that JavaScript can read them without losing precision.
[[nodiscard]] NH_API std::string toPhoenixJson(std::span<const EventScene> events,
                                               PhoenixUnits units = {});

[[nodiscard]] inline std::string toPhoenixJson(const EventScene &event, PhoenixUnits units = {}) {
    return toPhoenixJson(std::span{&event, 1}, units);
}

} // namespace nodehammer
