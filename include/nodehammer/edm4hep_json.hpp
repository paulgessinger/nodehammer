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
/// may omit link targets. Numeric references are retained. Unavailable
/// podio entries (-1/-2) keep their slots in subsets and are skipped in
/// relation lists. A list with only unavailable entries is unknown, not
/// known empty. Diagnostics summarize missing targets per source collection,
/// relation and target collection.
[[nodiscard]] NH_API Edm4hepResult fromEdm4hepJson(std::string_view json);

} // namespace nodehammer
