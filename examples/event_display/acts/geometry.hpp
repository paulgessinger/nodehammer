#pragma once

#include <cstdint>
#include <filesystem>
#include <vector>

namespace Acts {
class GeometryContext;
class TrackingGeometry;
} // namespace Acts

namespace nodehammer::acts_example {

/// Write nominal sensitive planes as nodehammer semantic JSON in mm.
/// The returned geometry IDs match the root's children in order (source ordinal i + 1).
[[nodiscard]] std::vector<std::uint64_t> writeSensors(const Acts::TrackingGeometry &geometry,
                                                      const Acts::GeometryContext &gctx,
                                                      const std::filesystem::path &json);

} // namespace nodehammer::acts_example
