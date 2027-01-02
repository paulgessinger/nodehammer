#pragma once

#include <viewer/byte_buffer.hpp>
#include <viewer/event_source.hpp>

#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

namespace nodehammer::viewer {

/// Inline reads can go straight to EventSession, even before GPU startup.
struct OpenedEvent {
    EventSource source;
    std::size_t index{};
};

/// A string_view borrows picker bytes until start() returns. A project
/// recording retains its immutable ByteBuffer across subsequent seeks.
struct EventLoadRequest {
    std::uint32_t request{};
    std::variant<std::filesystem::path, std::string, std::string_view, ByteBuffer, EventSource>
        input;
    EventDisplayOptions options{};
    std::optional<std::size_t> index{};
    std::string format{"auto"};
    std::optional<double> energy_scale{};
    std::string key{};
    std::string project_key{};
    /// Reuse a decoded scene when display options changed during preparation.
    EventScene decoded{};

    /// Resolve the source and ordinal before preparing any display geometry.
    [[nodiscard]] OpenedEvent open(std::string *undecided_json = nullptr) &&;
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

/// Native reads run on a worker and yield prepared data via poll() or wait().
/// The browser opens local bytes inline. Remote ranges use BrowserRecording.
class EventLoadJob {
  public:
    EventLoadJob();
    ~EventLoadJob();
    EventLoadJob(const EventLoadJob &) = delete;
    EventLoadJob &operator=(const EventLoadJob &) = delete;

    /// An immediate open returns the selected event. Deferred reads return
    /// nullopt and keep at most the newest request queued behind the worker.
    std::optional<OpenedEvent> start(EventLoadRequest request);
    /// In-memory recording seeks can use EventSession::select directly.
    [[nodiscard]] bool needsWorkerSeek(const EventSource &source) const;
    /// Drop any waiting request. An in-flight read drains on subsequent polls.
    void cancel();
    /// Cancelled work still needs polling but has no user-visible request.
    [[nodiscard]] bool busy() const;
    [[nodiscard]] bool pending() const;
    [[nodiscard]] std::optional<EventLoadResult> poll();
    /// Finish an initial CLI request before starting the platform event loop.
    [[nodiscard]] std::optional<EventLoadResult> wait();

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace nodehammer::viewer
