#pragma once

#include <memory>

namespace nodehammer::viewer {
class ViewerConnection;
}

namespace nodehammer::web {

/// Loopback listener for a native viewer. Stopping it releases the producer
/// before joining the HTTP workers, including on destruction.
class EventServer {
  public:
    EventServer() noexcept;
    ~EventServer();
    EventServer(EventServer &&) noexcept;
    EventServer &operator=(EventServer &&) noexcept;
    EventServer(const EventServer &) = delete;
    EventServer &operator=(const EventServer &) = delete;

    [[nodiscard]] int port() const noexcept;
    void stop() noexcept;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    friend EventServer serveEvents(std::shared_ptr<viewer::ViewerConnection>, int);
};

/// Bind to 127.0.0.1. Port zero requests an available port from the OS.
[[nodiscard]] EventServer serveEvents(std::shared_ptr<viewer::ViewerConnection> connection,
                                      int port);

} // namespace nodehammer::web
