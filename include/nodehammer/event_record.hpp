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

/// Encode one immutable scene as a size-prefixed FlatBuffer in an NHE1
/// record. Compression uses one independent zstd frame at level 3.
[[nodiscard]] NH_API std::vector<std::byte> encodeEventRecord(const EventScene &scene,
                                                              bool compress = true);

/// Decode exactly one NHE1 record with an NHF2 payload.
/// NH1411 reports invalid data, NH1412 an unsupported encoding or feature.
[[nodiscard]] NH_API EventScene decodeEventRecord(std::span<const std::byte> record);

} // namespace nodehammer
