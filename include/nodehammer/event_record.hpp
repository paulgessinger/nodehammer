#pragma once

#include <nodehammer/diagnostics.hpp>
#include <nodehammer/event_scene.hpp>

#include <cstddef>
#include <span>
#include <vector>

namespace nodehammer {

/// Experimental NHE1 framing. A pushed event and a record in a file have
/// exactly the same bytes. Each compressed record owns one zstd frame.
inline constexpr std::size_t eventRecordHeaderSize = 28;
inline constexpr std::size_t maxEventRecordSize = eventRecordHeaderSize + (128u << 20);

/// Inspect the first 28 bytes to determine the total length, including the
/// header. Payload integrity and schema validation happen on decode.
[[nodiscard]] NH_API std::size_t eventRecordSize(std::span<const std::byte> header);

/// Encode one immutable scene, retaining exact identities and associations.
[[nodiscard]] NH_API std::vector<std::byte> encodeEventRecord(const EventScene &scene,
                                                              bool compress = true);

/// Decode exactly one record. Incomplete and trailing bytes are errors.
/// NH1411 reports invalid data, NH1412 an unsupported version or codec.
[[nodiscard]] NH_API EventScene decodeEventRecord(std::span<const std::byte> record);

} // namespace nodehammer
