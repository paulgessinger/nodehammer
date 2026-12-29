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
        std::array<std::array<std::uint32_t, 256>, 8> entries{};
        auto &first = entries.front();
        for (std::uint32_t i = 0; i < first.size(); ++i) {
            auto value = i;
            for (int bit = 0; bit < 8; ++bit) {
                value = (value >> 1) ^ ((value & 1u) ? 0xedb88320u : 0u);
            }
            first[i] = value;
        }
        // Slice k includes the effect of k trailing zero bytes.
        for (std::size_t k = 1; k < entries.size(); ++k) {
            const auto &previous = entries[k - 1];
            auto &slice = entries[k];
            for (std::size_t i = 0; i < slice.size(); ++i) {
                const auto value = previous[i];
                slice[i] = (value >> 8) ^ first[value & 0xffu];
            }
        }
        return entries;
    }();
    std::uint32_t crc = 0xffffffffu;
    // Slicing by eight lets the lookups run independently. Byte loads keep
    // range responses safe at any alignment and on either host byte order.
    while (bytes.size() >= 8) {
        const auto byte = [&](std::size_t i) { return std::to_integer<unsigned>(bytes[i]); };
        crc = table[7][(crc ^ byte(0)) & 0xffu] ^ table[6][((crc >> 8) ^ byte(1)) & 0xffu] ^
              table[5][((crc >> 16) ^ byte(2)) & 0xffu] ^ table[4][(crc >> 24) ^ byte(3)] ^
              table[3][byte(4)] ^ table[2][byte(5)] ^ table[1][byte(6)] ^ table[0][byte(7)];
        bytes = bytes.subspan(8);
    }
    for (const auto byte : bytes) {
        crc = (crc >> 8) ^ table[0][(crc ^ std::to_integer<unsigned>(byte)) & 0xffu];
    }
    return ~crc;
}

} // namespace nodehammer::detail
