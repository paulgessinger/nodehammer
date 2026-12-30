#pragma once

#include <nodehammer/event_recording.hpp>

namespace nodehammer::detail {

/// A complete, independently seekable recording for an archive member.
[[nodiscard]] std::vector<std::byte> encodeEventExample(const EventScene &scene);

/// Check the two halves of an indexed read on either side of the worker boundary.
void verifyEventRange(std::span<const std::byte> record, std::uint64_t length,
                      std::uint32_t checksum);
void verifyEventIdentity(const EventIndexEntry &entry, const EventScene &scene);

/// Check framing and CRC, decompress and verify the size-prefixed FlatBuffer.
/// The returned payload borrows either the record or the caller's scratch space.
[[nodiscard]] std::span<const std::byte> unpackEventRecord(std::span<const std::byte> record,
                                                           std::vector<std::byte> &scratch);

/// Expand a verified, aligned payload into the receiving heap. Only for the
/// unchanged result of unpackEventRecord, never for file or network input.
[[nodiscard]] EventScene materializeEvent(std::span<const std::byte> payload,
                                          std::size_t &remaining);

} // namespace nodehammer::detail
