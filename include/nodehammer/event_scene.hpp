#pragma once

#include <nodehammer/visibility.hpp>

#include <memory>
#include <optional>
#include <string>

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

    /// Owned identity values preserve the source spelling. Empty handles
    /// throw Error (NH1407). A missing header number yields std::nullopt.
    [[nodiscard]] NH_API std::string key() const;
    [[nodiscard]] NH_API std::optional<std::string> runNumber() const;
    [[nodiscard]] NH_API std::optional<std::string> eventNumber() const;
    /// Opaque identity of the annotated detector, when the event binds to one.
    [[nodiscard]] NH_API std::optional<std::string> detectorRevision() const;

  private:
    friend struct detail::EventAccess;
    std::shared_ptr<const detail::EventData> data_;
};

} // namespace nodehammer
