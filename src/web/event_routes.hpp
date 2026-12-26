#pragma once

#include <viewer/event_step.hpp>

#include <chrono>
#include <functional>
#include <memory>
#include <string_view>

namespace httplib {
struct Request;
struct Response;
class Server;
} // namespace httplib

namespace nodehammer::web {

/// One producer at a time. Blocking submissions hold their socket. Monitoring
/// copies the payload before returning and never owns the publisher's socket.
class EventRoutes {
  public:
    struct Input {
        std::string_view format, bytes;
        const httplib::Request *connection{};
    };
    using Deliver = std::function<void(viewer::EventProducer &,
                                       const std::shared_ptr<viewer::EventStep> &, Input)>;
    using Ended = std::function<void(std::string)>;

    explicit EventRoutes(httplib::Server &server, Deliver deliver = {},
                         std::chrono::milliseconds lease = std::chrono::minutes(3),
                         Ended ended = {},
                         std::chrono::milliseconds monitor_idle = std::chrono::minutes(3),
                         std::chrono::milliseconds monitor_drain = std::chrono::seconds(10));
    ~EventRoutes();

    /// Cancel held requests before joining the server's workers. The routes
    /// must stay alive until all workers have returned.
    void shutdown();

  private:
    struct Browser;
    struct Monitor;
    viewer::EventProducer producer_;
    std::unique_ptr<Browser> browser_;
    Ended ended_;
    Deliver deliver_;
    std::unique_ptr<Monitor> monitor_;

    void postEvent(const httplib::Request &request, httplib::Response &response);
    viewer::StepStatus poll(const std::shared_ptr<viewer::EventStep> &step);
    viewer::EndResult end(const std::string &session, std::uint64_t sequence,
                          bool expire_monitor = false);
};

} // namespace nodehammer::web
