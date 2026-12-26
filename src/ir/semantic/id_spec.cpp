#include <ir/semantic/id_spec.hpp>

#include <algorithm>
#include <charconv>
#include <limits>
#include <stdexcept>

namespace nodehammer::ir::semantic {
namespace {

std::string_view trim(std::string_view text) {
    const auto first = text.find_first_not_of(" \t");
    if (first == std::string_view::npos) {
        return {};
    }
    return text.substr(first, text.find_last_not_of(" \t") - first + 1);
}

} // namespace

std::vector<IdField> parseIdSpec(std::string_view spec) {
    std::vector<IdField> fields;
    unsigned offset = 0;
    for (;;) {
        const auto comma = spec.find(',');
        const auto field = spec.substr(0, comma);
        const auto colon = field.find(':');
        const auto name = trim(field.substr(0, colon));
        if (colon == std::string_view::npos || name.empty() ||
            std::ranges::any_of(name, [](unsigned char c) { return c < 32 || c == 127; })) {
            throw std::invalid_argument("expected an ID field of the form name:width");
        }
        if (std::ranges::find(fields, name, &IdField::name) != fields.end()) {
            throw std::invalid_argument("duplicate ID field name");
        }
        const auto digits = trim(field.substr(colon + 1));
        unsigned width = 0;
        if (digits.empty()) {
            throw std::invalid_argument("missing ID field width");
        }
        const auto *end = digits.data() + digits.size();
        const auto result = std::from_chars(digits.data(), end, width);
        if (result.ec != std::errc{} || result.ptr != end || width == 0 || width > 64 - offset) {
            throw std::invalid_argument(
                "ID fields need positive decimal widths totalling at most 64 bits");
        }
        // A 64-bit field is valid. Neither the mask nor the value extraction
        // may shift by the full width of the underlying integer.
        fields.push_back({name, offset, std::numeric_limits<std::uint64_t>::max() >> (64 - width)});
        offset += width;
        if (comma == std::string_view::npos) {
            return fields;
        }
        spec.remove_prefix(comma + 1);
    }
}

} // namespace nodehammer::ir::semantic
