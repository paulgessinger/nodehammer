#pragma once

#include "event_data.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <type_traits>

namespace nodehammer::detail {

inline constexpr std::size_t sceneBudget = 256u << 20;
inline constexpr std::size_t maxDepth = 128;

[[noreturn]] void malformed(std::string_view message);
[[noreturn]] void unsupported(std::string_view message);

namespace event_record {

inline constexpr std::uint64_t driftCircles = 1;
inline constexpr std::uint64_t supportedFeatures = driftCircles;

template <class T, template <class...> class Family> constexpr bool instanceOf = false;
template <template <class...> class Family, class... Args>
constexpr bool instanceOf<Family<Args...>, Family> = true;

// NHE1 charges the same number of bytes on wasm32, LP64 and Windows.
// Include margin for container layout and temporary collection indexes.
template <class T> constexpr std::size_t rowCost() {
    if constexpr (std::is_same_v<T, char>) {
        return 1;
    } else if constexpr (std::is_same_v<T, std::size_t> || std::is_same_v<T, EventObjectId>) {
        return 8;
    } else if constexpr (std::is_same_v<T, std::optional<double>>) {
        return 16;
    } else if constexpr (std::is_same_v<T, Vec3>) {
        return 24;
    } else if constexpr (std::is_same_v<T, EventValue> || instanceOf<T, EventRef> ||
                         std::is_same_v<T, EventMissingEnergy>) {
        return 64;
    } else if constexpr (instanceOf<T, EventCollection> || instanceOf<T, std::pair> ||
                         std::is_same_v<T, EventVertex::TrackGroup>) {
        return 96;
    } else if constexpr (std::is_same_v<T, EventCaloContribution>) {
        return 192;
    } else if constexpr (std::is_same_v<T, EventCaloDeposit> || std::is_same_v<T, EventHit> ||
                         std::is_same_v<T, EventTrackState>) {
        return 352;
    } else {
        return 512;
    }
}

constexpr std::size_t eventCost = 1024;
static_assert(sizeof(EventData) <= eventCost);

} // namespace event_record

// Charge retained rows and strings before allocating. A valid FlatBuffer
// can refer to the same data more than once, so count every expanded copy.
class EventBudget {
  public:
    explicit EventBudget(std::size_t remaining) : limit_(std::min(remaining, sceneBudget)) {
        if (used_ > limit_) {
            malformed("Event exceeds the scene allocation limit");
        }
    }

    template <class T> void charge(std::size_t n) {
        constexpr auto width = event_record::rowCost<T>();
        static_assert(sizeof(T) <= width);
        if (n > (limit_ - used_) / width) {
            malformed("Event exceeds the scene allocation limit");
        }
        used_ += n * width;
    }

    [[nodiscard]] std::size_t used() const { return used_; }

  private:
    std::size_t limit_;
    std::size_t used_{event_record::eventCost};
};

// Derive the required feature mask while validating the rows on either side of the codec.
[[nodiscard]] std::uint64_t validateEvent(const EventData &event);

} // namespace nodehammer::detail
