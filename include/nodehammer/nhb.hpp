#pragma once
#include <filesystem>
#include <nodehammer/semantic_scene.hpp>
#include <span>
#include <vector>

namespace nodehammer {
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
