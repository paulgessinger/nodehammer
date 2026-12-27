#pragma once

#include <nodehammer/event_io.hpp>

#include <optional>
#include <string_view>

namespace nodehammer::detail {

/// Read a text event file with the viewer and CLI's "auto" detection.
/// An explicit energy scale, including 1, is valid only for Phoenix input.
[[nodiscard]] EventReadResult readTextEvents(std::string_view input, std::string_view format,
                                             std::optional<double> energyScale);

} // namespace nodehammer::detail
