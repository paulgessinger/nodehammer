#pragma once

#include "event_data.hpp"

#include <flatbuffers/detached_buffer.h>

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <utility>

namespace nodehammer::detail {

// Unsigned arithmetic makes wraparound reversible, even for decreasing IDs.
// Each field has its own history. Missing and textual IDs skip the stream.
template <std::unsigned_integral T> class IdDelta {
  public:
    T encode(T value) { return value - std::exchange(previous_, value); }
    T decode(T delta) { return previous_ += delta; }

    std::optional<T> encode(std::optional<T> value) {
        return value ? std::optional{encode(*value)} : std::nullopt;
    }
    std::optional<T> decode(std::optional<T> delta) {
        return delta ? std::optional{decode(*delta)} : std::nullopt;
    }

  private:
    T previous_{};
};

struct ReferenceIds {
    IdDelta<std::uint64_t> row;
    IdDelta<std::uint32_t> collection;
};

// Local to a single vector, including each nested relation or state vector.
struct IdColumns {
    IdDelta<std::uint64_t> cell, element;
    IdDelta<std::uint32_t> collection, index;
    ReferenceIds link, decayVertex;
};

flatbuffers::DetachedBuffer encodeEventFlatBuffer(const EventData &event,
                                                  std::uint64_t required_features);
std::shared_ptr<EventData> decodeEventFlatBuffer(std::span<const std::byte> bytes,
                                                 std::size_t &remaining);

} // namespace nodehammer::detail
