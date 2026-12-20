#pragma once

#include <nodehammer/diagnostics.hpp>
#include <nodehammer/event_scene.hpp>

#include <string_view>
#include <vector>

namespace nodehammer {

struct Edm4hepResult {
    std::vector<EventScene> events;
    DiagnosticList diags;
};

/// Read the ordered event map produced by edm4hep2json. EDM4hep already uses
/// mm, ns, GeV and radians. Throws Error on malformed input. A filtered dump
/// may omit link targets, which are retained and reported in diags.
[[nodiscard]] NH_API Edm4hepResult fromEdm4hepJson(std::string_view json);

} // namespace nodehammer
