#pragma once

#include <viewer/byte_buffer.hpp>
#include <viewer/event_source.hpp>
#include <viewer/native_job.hpp>

#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <optional>
#include <string>
#include <variant>

namespace nodehammer::viewer {

/// A disk path, owned bytes from a project, or a retained source for a seek.
/// The worker never borrows storage from the viewer or its project filesystem.
struct EventLoadRequest {
    std::uint32_t request{};
    std::variant<std::filesystem::path, std::string, ByteBuffer, EventSource> input;
    EventDisplayOptions options{};
    std::optional<std::size_t> index{};
    std::string format{"auto"};
    std::optional<double> energy_scale{};
    std::string key{};
    std::string project_key{};
    /// Reuse a decoded scene when display options changed during preparation.
    EventScene decoded{};
};

struct EventLoadResult {
    std::uint32_t request{};
    EventSource source;
    std::size_t index{};
    EventRenderData data;
    EventDisplayOptions options;
    std::exception_ptr error;
    std::string undecided_json;
};

/// Viewer-thread controller for native event reads and CPU instance preparation.
/// Keep one worker and at most one waiting request. Only the newest request
/// can yield a result, and the session still checks its ID before GPU upload.
class EventLoadJob {
  public:
    void start(EventLoadRequest request);
    /// Drop any waiting request. An in-flight read drains on subsequent polls.
    void cancel();
    /// Cancelled work still needs polling but has no user-visible request.
    [[nodiscard]] bool busy() const { return active_.has_value(); }
    [[nodiscard]] bool pending() const { return busy() && (!cancelled_ || waiting_); }
    [[nodiscard]] std::optional<EventLoadResult> poll();
    /// Finish an initial CLI request before starting the platform event loop.
    [[nodiscard]] std::optional<EventLoadResult> wait();

  private:
    NativeJob<EventLoadResult> worker_;
    std::optional<std::uint32_t> active_;
    std::optional<EventLoadRequest> waiting_;
    bool cancelled_{};
};

} // namespace nodehammer::viewer
