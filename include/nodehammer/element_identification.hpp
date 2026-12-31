#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <variant>

namespace nodehammer {
struct DetectorElementKey {
    std::string readout;
    std::uint64_t id{};
};

namespace detail {
struct ElementResolver;
}

/// Decision for a single physical occurrence. The importer supplies its ordinal.
class ElementIdentification {
  public:
    [[nodiscard]] static ElementIdentification useDefault() {
        return ElementIdentification{Default{}};
    }
    [[nodiscard]] static ElementIdentification skip() { return ElementIdentification{Skip{}}; }
    [[nodiscard]] static ElementIdentification bind(std::string readout, std::uint64_t id) {
        return ElementIdentification{DetectorElementKey{std::move(readout), id}};
    }

  private:
    struct Default {};
    struct Skip {};
    using Decision = std::variant<Default, Skip, DetectorElementKey>;
    explicit ElementIdentification(Decision decision) : decision_(std::move(decision)) {}
    Decision decision_;
    friend struct detail::ElementResolver;
};

/// Convenience factories shared by the native import callback contexts.
struct ElementContext {
    [[nodiscard]] static ElementIdentification useDefault() {
        return ElementIdentification::useDefault();
    }
    [[nodiscard]] static ElementIdentification skip() { return ElementIdentification::skip(); }
    [[nodiscard]] static ElementIdentification bind(std::string readout, std::uint64_t id) {
        return ElementIdentification::bind(std::move(readout), id);
    }
};
} // namespace nodehammer
