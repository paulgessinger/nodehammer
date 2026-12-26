#pragma once

#include <cstdint>
#include <string_view>
#include <vector>

namespace nodehammer::ir::semantic {

struct IdField {
    std::string_view name;
    unsigned offset;
    std::uint64_t mask;

    [[nodiscard]] std::uint64_t value(std::uint64_t id) const { return (id >> offset) & mask; }
};

/// Parse consecutive unsigned name:width fields from least significant to most
/// significant. Field names borrow the spec. Throws invalid_argument on errors.
[[nodiscard]] std::vector<IdField> parseIdSpec(std::string_view spec);

} // namespace nodehammer::ir::semantic
