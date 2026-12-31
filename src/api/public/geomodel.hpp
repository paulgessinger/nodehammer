#pragma once
#include <functional>
#include <nodehammer/element_identification.hpp>
#include <nodehammer/semantic_scene.hpp>
#include <optional>
#include <span>

class GeoVPhysVol;

namespace nodehammer {
/// Borrowed during the callback. Path contains zero-based daughter indices from the root.
struct GeoModelElementContext : ElementContext {
    const GeoVPhysVol &volume;
    const GeoVPhysVol *parent;
    std::optional<int> placementId;
    std::span<const std::size_t> path;
};

struct GeoModelOptions {
    /// Retain GeoUnidentifiedShape payloads with a warning instead of an error.
    /// The resulting opaque shapes cannot be rendered.
    bool allowOpaqueShapes = false;
    /// Called once per occurrence, including the root. No automatic GeoModel bindings.
    std::function<ElementIdentification(const GeoModelElementContext &)> identifyElement{};
};

/// Snapshot the nominal geometry under a caller-owned volume. Keep a GeoModel
/// reference (e.g. GeoIntrusivePtr) to the root throughout the call. A root
/// with zero references throws Error (NH1300) before traversal. The returned
/// scene retains no GeoModel pointers. Check diags before using the scene.
[[nodiscard]] NH_API SemanticResult fromGeoModel(const GeoVPhysVol &root,
                                                 GeoModelOptions options = {});
} // namespace nodehammer
