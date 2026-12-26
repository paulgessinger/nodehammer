#pragma once

#include <cstdint>
#include <string_view>

namespace nodehammer::detail {

/// IDs cross both C strings and browser URLs. Accept exactly UTF-8 scalar
/// values other than NUL. The caller decides which fields may be empty.
inline bool validEventIdentity(std::string_view text) noexcept {
    while (!text.empty()) {
        const auto lead = static_cast<unsigned char>(text.front());
        text.remove_prefix(1);
        if (lead == 0) {
            return false;
        }
        if (lead < 0x80) {
            continue;
        }
        if (lead < 0xc2 || lead > 0xf4) {
            return false;
        }
        const unsigned trailing = lead < 0xe0 ? 1u : (lead < 0xf0 ? 2u : 3u);
        if (text.size() < trailing) {
            return false;
        }
        std::uint32_t scalar = lead & (0x3fu >> trailing);
        for (const char c : text.substr(0, trailing)) {
            const auto part = static_cast<unsigned char>(c);
            if ((part & 0xc0u) != 0x80u) {
                return false;
            }
            scalar = (scalar << 6) | (part & 0x3fu);
        }
        if ((trailing == 2 && scalar < 0x800) || (trailing == 3 && scalar < 0x10000) ||
            (scalar >= 0xd800 && scalar <= 0xdfff) || scalar > 0x10ffff) {
            return false;
        }
        text.remove_prefix(trailing);
    }
    return true;
}

} // namespace nodehammer::detail
