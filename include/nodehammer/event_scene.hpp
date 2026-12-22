#pragma once

#include <memory>

namespace nodehammer {

namespace detail {
struct EventData;
struct EventAccess;
} // namespace detail

/// One immutable event. Copying the handle shares its storage. Build with
/// EventBuilder or obtain a scene from a reader. Default and moved-from
/// handles are empty.
class EventScene {
  public:
    [[nodiscard]] bool valid() const noexcept { return static_cast<bool>(data_); }

  private:
    friend struct detail::EventAccess;
    std::shared_ptr<const detail::EventData> data_;
};

} // namespace nodehammer
