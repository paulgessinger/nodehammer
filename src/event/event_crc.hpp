#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace nodehammer::detail {

/// IEEE CRC-32 over stored bytes. Independently usable by the recording
/// index and the C++20 record codec, including when built without miniz.
inline std::uint32_t eventCrc32(std::span<const std::byte> bytes) noexcept {
    static constexpr auto table = [] {
        std::array<std::uint32_t, 256> entries{};
        for (std::uint32_t i = 0; i < entries.size(); ++i) {
            auto value = i;
            for (int bit = 0; bit < 8; ++bit) {
                value = (value >> 1) ^ ((value & 1u) ? 0xedb88320u : 0u);
            }
            entries[i] = value;
        }
        return entries;
    }();
    std::uint32_t crc = 0xffffffffu;
    for (const auto byte : bytes) {
        crc = (crc >> 8) ^ table[(crc ^ std::to_integer<unsigned>(byte)) & 0xffu];
    }
    return ~crc;
}

} // namespace nodehammer::detail
