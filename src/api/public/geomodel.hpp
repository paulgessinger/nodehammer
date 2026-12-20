#pragma once
#include <nodehammer/semantic_scene.hpp>

class GeoVPhysVol;

namespace nodehammer {
struct GeoModelOptions {
    /// Retain GeoUnidentifiedShape payloads with a warning instead of an error.
    /// The resulting opaque shapes cannot be rendered.
    bool allowOpaqueShapes = false;
};

/// Snapshot the nominal geometry under a caller-owned volume. Keep a GeoModel
/// reference (e.g. GeoIntrusivePtr) to the root throughout the call. A root
/// with zero references throws Error (NH1300) before traversal. The returned
/// scene retains no GeoModel pointers. Check diags before using the scene.
[[nodiscard]] NH_API SemanticResult fromGeoModel(const GeoVPhysVol &root,
                                                 GeoModelOptions options = {});
} // namespace nodehammer
