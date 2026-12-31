#pragma once

#include "detail/utf8.hpp"

#include <string_view>

namespace nodehammer::detail {

/// IDs cross both C strings and browser URLs. The caller decides which fields may be empty.
inline bool validEventIdentity(std::string_view text) noexcept {
    return text.find('\0') == std::string_view::npos && validUtf8(text);
}

} // namespace nodehammer::detail
