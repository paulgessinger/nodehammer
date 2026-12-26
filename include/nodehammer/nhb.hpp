#pragma once
#include <cstdint>
#include <filesystem>
#include <map>
#include <nodehammer/semantic_scene.hpp>
#include <span>
#include <string>
#include <vector>

namespace nodehammer {
/// Physical placements are numbered in depth-first source order. The root
/// has ordinal zero and daughters follow their stored order.
struct DetectorElementBinding {
    std::string readout;
    std::uint64_t id{};
    std::uint64_t ordinal{};
};

struct DetectorCatalog {
    double worldUnitsPerMillimeter{1.};
    std::string alignment{};
    std::vector<DetectorElementBinding> elements{};
    /// Optional per-readout display layout, e.g. {{"pixels", "sensor:20,layer:8"}}.
    /// Unsigned fields start at bit zero and occupy at most 64 bits together.
    /// Lookup always uses the complete ID, including any undescribed high bits.
    std::map<std::string, std::string> idSpecs{};
};

/// Return an annotated copy. An empty set of elements removes the catalog.
/// A readout and ID pair must identify exactly one source occurrence.
[[nodiscard]] NH_API SemanticScene withDetectorCatalog(const SemanticScene &scene,
                                                       DetectorCatalog catalog);
/// Return the bindings ordered by readout and ID. Geometry-only scenes have none.
[[nodiscard]] NH_API DetectorCatalog detectorCatalog(const SemanticScene &scene);
/// Compute the event binding from final annotated NHB bytes, raw or zstd.
/// Throws Error if the scene has no valid detector catalog.
[[nodiscard]] NH_API std::string detectorRevision(std::span<const std::byte> nhb);

/// Read an NHB file directly, including zstd-compressed geometry.
/// Throws Error on file or decoding failures.
[[nodiscard]] NH_API SemanticResult readNhb(const std::filesystem::path &path);
/// Write NHS9 geometry. A .zst suffix selects zstd compression at the requested
/// level. Otherwise the output is raw NHB. Throws Error on failure.
NH_API void writeNhb(const SemanticScene &scene, const std::filesystem::path &path,
                     int compressionLevel = 3);

/// Decode raw or zstd-compressed NHS8/NHS9 bytes. The input is borrowed for this call.
[[nodiscard]] NH_API SemanticResult fromNhb(std::span<const std::byte> bytes);
/// Encode a scene as NHS9 without compression. Throws Error for an empty handle.
[[nodiscard]] NH_API std::vector<std::byte> toNhb(const SemanticScene &scene);
/// Encode a scene as NHS9 with zstd compression, using zstd's compression level scale.
[[nodiscard]] NH_API std::vector<std::byte> toNhbZstd(const SemanticScene &scene,
                                                      int compressionLevel = 3);
} // namespace nodehammer
