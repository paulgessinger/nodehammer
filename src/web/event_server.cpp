#include "web/event_server.hpp"

#include "diagnostic_codes.hpp"
#include "web/event_routes.hpp"

#include <nodehammer/diagnostics.hpp>
#include <viewer/event_render_data.hpp>
#include <viewer/event_source.hpp>
#include <viewer/viewer_connection.hpp>

#include <httplib.h>

#include <format>
#include <mutex>
#include <thread>
#include <utility>

namespace nodehammer::web {
namespace {

EventRoutes::Deliver nativeDelivery(std::shared_ptr<viewer::ViewerConnection> connection) {
    return [connection = std::move(connection)](viewer::EventProducer &producer,
                                                const std::shared_ptr<viewer::EventStep> &step,
                                                EventRoutes::Input input) {
        connection->submit(viewer::commands::BeginEvent{step});
        auto source = viewer::loadSingleEvent(input.bytes, input.format);
        if (input.connection && input.connection->is_connection_closed()) {
            step->cancel();
            return;
        }
        if (step->status() != viewer::StepStatus::Loading) {
            return;
        }
        const auto options = connection->eventOptions();
        auto data = viewer::prepareEvent(source.events.front(), options);
        if (input.connection && input.connection->is_connection_closed()) {
            step->cancel();
            return;
        }
        if (producer.accept(step)) {
            connection->submit(
                viewer::commands::ShowEvent{step, std::move(source), std::move(data), options});
        }
    };
}

} // namespace

struct EventServer::Impl {
    httplib::Server server;
    EventRoutes routes;
    int port{};
    std::thread thread;
    std::once_flag stopped;

    explicit Impl(std::shared_ptr<viewer::ViewerConnection> connection)
        : routes(server, nativeDelivery(connection), {}, [connection](std::string session) {
              connection->submit(viewer::commands::EndEvents{std::move(session)});
          }) {}

    ~Impl() { stop(); }

    void stop() noexcept {
        std::call_once(stopped, [&] {
            routes.shutdown();
            server.stop();
            if (thread.joinable()) {
                thread.join();
            }
        });
    }
};

EventServer::EventServer() noexcept = default;
EventServer::EventServer(EventServer &&) noexcept = default;
EventServer &EventServer::operator=(EventServer &&) noexcept = default;
EventServer::~EventServer() = default;

int EventServer::port() const noexcept { return impl_ ? impl_->port : 0; }

void EventServer::stop() noexcept {
    if (impl_) {
        impl_->stop();
    }
}

EventServer serveEvents(std::shared_ptr<viewer::ViewerConnection> connection, int port) {
    if (!connection || port < 0 || port > 65535) {
        throw Error{codes::kFatalWebServeBind, "Invalid event listener configuration"};
    }
    EventServer handle;
    handle.impl_ = std::make_unique<EventServer::Impl>(std::move(connection));
    auto &impl = *handle.impl_;
    auto &server = impl.server;
    server.set_default_headers({{"Cache-Control", "no-store"}});

    constexpr auto host = "127.0.0.1";
    impl.port = port;
    if (port == 0) {
        impl.port = server.bind_to_any_port(host);
    } else if (!server.bind_to_port(host, port)) {
        impl.port = -1;
    }
    if (impl.port <= 0) {
        throw Error{codes::kFatalWebServeBind,
                    std::format("Cannot bind event listener to {}:{}", host, port)};
    }
    impl.thread = std::thread([&server] { server.listen_after_bind(); });
    server.wait_until_ready();
    return handle;
}

} // namespace nodehammer::web
