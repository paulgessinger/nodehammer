#pragma once

#include <viewer/event_step.hpp>

#include <chrono>
#include <functional>
#include <memory>

namespace httplib {
struct Request;
struct Response;
class Server;
} // namespace httplib

namespace nodehammer::web {

/// One blocking producer endpoint shared by the native listener and viewer
/// serve. A native viewer installs a delivery callback. The browser uses HTTP
/// to receive the step and acknowledge presentation and user actions.
class EventRoutes {
  public:
    using Deliver =
        std::function<void(viewer::EventProducer &, const std::shared_ptr<viewer::EventStep> &,
                           const httplib::Request &)>;
    using Ended = std::function<void(std::string)>;

    explicit EventRoutes(httplib::Server &server, Deliver deliver = {},
                         std::chrono::milliseconds lease = std::chrono::minutes(3),
                         Ended ended = {});
    ~EventRoutes();

    /// Cancel held requests before joining the server's workers. The routes
    /// must stay alive until all workers have returned.
    void shutdown();

  private:
    struct Browser;
    viewer::EventProducer producer_;
    std::unique_ptr<Browser> browser_;
    Ended ended_;

    void postEvent(const httplib::Request &request, httplib::Response &response,
                   const Deliver &deliver);
};

} // namespace nodehammer::web
