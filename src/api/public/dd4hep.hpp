#pragma once
#include <functional>
#include <nodehammer/element_identification.hpp>
#include <nodehammer/semantic_scene.hpp>
#include <optional>
#include <span>
namespace dd4hep {
class Detector;
class DetElement;
class PlacedVolume;
} // namespace dd4hep

namespace nodehammer {
/// Borrowed during the callback. An exact DetElement may be absent.
struct DD4hepElementContext : ElementContext {
    const dd4hep::DetElement *element;
    const dd4hep::PlacedVolume &placement;
    std::span<const std::size_t> path;
    std::optional<DetectorElementKey> defaultKey;
};

struct DD4hepOptions {
    /// Called for each sensitive occurrence. Defaults to readout and encoded volume ID.
    std::function<ElementIdentification(const DD4hepElementContext &)> identifyElement{};
};

/// Traverse caller-owned geometry. The input remains owned by the caller;
/// the returned scene owns an independent imported representation.
[[nodiscard]] NH_API SemanticResult fromDD4hep(dd4hep::Detector &detector,
                                               DD4hepOptions options = {});
} // namespace nodehammer
