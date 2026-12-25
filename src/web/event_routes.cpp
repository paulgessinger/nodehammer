#include "web/event_routes.hpp"

#include <nodehammer/diagnostics.hpp>

#include <httplib.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <charconv>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <utility>

namespace nodehammer::web {
namespace {

using namespace std::chrono_literals;
using viewer::Admission;
using viewer::EventStep;
using viewer::StepStatus;

void error(httplib::Response &response, int status, const std::string &message) {
    response.status = status;
    const nlohmann::json body{{"error", message}};
    response.set_content(body.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace),
                         "application/json");
}

void stale(httplib::Response &response, const std::string &message) {
    response.set_header("X-NH-Stale", "1");
    error(response, 409, message);
}

void respond(httplib::Response &response, const EventStep &step) {
    switch (step.status()) {
    case StepStatus::Next:
        response.set_content(R"({"action":"next"})", "application/json");
        return;
    case StepStatus::Stop:
        response.set_content(R"({"action":"stop"})", "application/json");
        return;
    case StepStatus::Failed:
        return error(response, step.rejected() ? 422 : 500, step.error());
    case StepStatus::Cancelled:
        return error(response, 503, "Event cancelled");
    case StepStatus::Loading:
    case StepStatus::Presented:
        return error(response, 409, "Event already pending");
    }
}

bool validId(const httplib::Request &request, const std::string &name) {
    const auto value = request.get_header_value(name);
    return request.get_header_value_count(name) == 1 && !value.empty() && value.size() <= 64 &&
           std::ranges::all_of(value, [](char c) {
               return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                      c == '-' || c == '_';
           });
}

bool sameOrigin(const httplib::Request &request) {
    // An SSH tunnel may use a different local port. Compare the browser's
    // Origin to its request authority, and never accept arbitrary DNS names.
    const auto host = request.get_header_value("Host");
    const auto name = host.substr(0, host.find(':'));
    return request.get_header_value_count("Host") == 1 &&
           (name == "127.0.0.1" || name == "localhost") &&
           (!request.has_header("Origin") ||
            (request.get_header_value_count("Origin") == 1 &&
             request.get_header_value("Origin") == "http://" + host)) &&
           request.get_header_value("Sec-Fetch-Site", "same-origin") == "same-origin";
}

bool pending(StepStatus status) {
    return status == StepStatus::Loading || status == StepStatus::Presented;
}

} // namespace

struct EventRoutes::Browser {
    using Clock = std::chrono::steady_clock;

    struct Attempt {
        std::shared_ptr<EventStep> step;
        std::string id;

        bool matches(const httplib::Request &request) const {
            return step && request.get_header_value_count("X-NH-Session") == 1 &&
                   request.get_header_value_count("X-NH-Sequence") == 1 &&
                   request.get_header_value_count("X-NH-Request") == 1 &&
                   request.get_header_value("X-NH-Session") == step->session &&
                   request.get_header_value("X-NH-Sequence") == std::to_string(step->sequence) &&
                   request.get_header_value("X-NH-Request") == id;
        }
    };

    viewer::EventProducer &producer;
    const std::chrono::milliseconds lease;
    std::mutex mutex;
    std::condition_variable changed;
    std::string controller;
    std::unordered_set<std::string> detached;
    Clock::time_point deadline{Clock::time_point::max()};
    bool closed{};
    bool polling{};
    bool announce{};
    std::string ended;
    std::uint64_t generation{};
    Attempt current, previous;
    std::string format, body;

    Browser(viewer::EventProducer &source, std::chrono::milliseconds timeout)
        : producer(source), lease(timeout) {}

    // Called with mutex held. In addition to a held POST there may be a
    // browser waiting for its very first event.
    void close() {
        closed = true;
        producer.shutdown();
        changed.notify_all();
    }

    void disconnect() {
        detached.insert(controller);
        controller.clear();
        deadline = Clock::time_point::max();
        producer.disconnect();
        changed.notify_all();
    }

    void checkLease() {
        if (!closed && !controller.empty() && Clock::now() >= deadline) {
            disconnect();
        }
    }

    viewer::EndResult end(const std::string &session, std::uint64_t sequence) {
        const std::lock_guard lock{mutex};
        checkLease();
        const auto result = producer.end(session, sequence);
        if (result == viewer::EndResult::Ended) {
            ended = session;
            announce = true;
            changed.notify_all();
        }
        return result;
    }

    viewer::Submission offer(const httplib::Request &request, const std::string &session,
                             std::uint64_t sequence) {
        const std::lock_guard lock{mutex};
        // Expire the previous tab before reserving work for its successor.
        // No deadline applies while waiting for the first page to load.
        checkLease();
        auto submission = producer.submit(session, sequence);
        if (submission.admission != Admission::Accepted) {
            return submission;
        }
        // A malformed event may be corrected and resubmitted under the same
        // producer sequence. Late browser actions belong to the old attempt.
        try {
            previous = std::move(current);
            current = {submission.step, std::to_string(++generation)};
            format = request.get_header_value("X-NH-Format");
            body = request.body;
            announce = false;
            ended.clear();
        } catch (...) {
            submission.step->cancel();
            throw;
        }
        changed.notify_all();
        return submission;
    }

    void control(const httplib::Request &request, httplib::Response &response) {
        if (!sameOrigin(request)) {
            return error(response, 403, "Expected same-origin viewer");
        }
        if (!validId(request, "X-NH-Viewer") || request.has_header("Range") ||
            request.method == "HEAD" || request.get_header_value_count("X-NH-Action") > 1) {
            return error(response, 400, "Invalid viewer request");
        }
        const auto id = request.get_header_value("X-NH-Viewer");
        std::unique_lock lock{mutex};
        checkLease();
        if (closed) {
            return error(response, 503, "Event session closed");
        }
        if (controller.empty() && !detached.contains(id) &&
            (request.path == "/wait-event" || request.path == "/heartbeat")) {
            controller = id;
        }
        if (controller != id) {
            if (!controller.empty() && !detached.contains(id)) {
                response.set_header("X-NH-Controlled", "1");
            }
            return error(response, 409, "A different viewer controls this session");
        }
        deadline = Clock::now() + lease;
        response.status = 204;
        if (request.path == "/disconnect") {
            disconnect();
            return;
        }
        if (request.path == "/wait-event") {
            if (polling) {
                // A failed fetch can be retried before its old socket times
                // out. Let the same tab re-poll without holding another worker.
                return;
            }
            polling = true;
            changed.wait_for(lock, 5s, [&] {
                return closed || controller != id || announce ||
                       (current.step && pending(current.step->status()));
            });
            polling = false;
            if (closed) {
                return error(response, 503, "Event session closed");
            }
            if (controller != id) {
                return error(response, 409, "Viewer detached");
            }
            if (current.step && pending(current.step->status())) {
                response.status = 200;
                response.set_header("X-NH-Session", current.step->session);
                response.set_header("X-NH-Sequence", std::to_string(current.step->sequence));
                response.set_header("X-NH-Request", current.id);
                response.set_header("X-NH-Format", format);
                response.set_content(body, "application/json");
            } else if (!ended.empty()) {
                response.set_header("X-NH-Ended", ended);
                announce = false;
            }
            return;
        }
        if (request.path == "/heartbeat") {
            if (!request.has_header("X-NH-Session") && !request.has_header("X-NH-Sequence") &&
                !request.has_header("X-NH-Request")) {
                return;
            }
            if (!current.matches(request) || !pending(current.step->status())) {
                return stale(response, "Step no longer pending");
            }
            return;
        }
        // The producer may already have sent the next event when a lost ack
        // is retried. Retain one prior outcome, without its event bytes.
        const auto &attempt = current.matches(request) ? current : previous;
        if (!attempt.matches(request)) {
            return stale(response, "Unknown event step");
        }
        const auto &step = attempt.step;
        const auto action = request.get_header_value("X-NH-Action");
        const auto status = step->status();
        if (request.path == "/presented") {
            if (action == "failed") {
                const auto message = request.body.empty() ? "Viewer failed to load event"
                                                          : request.body.substr(0, 1024);
                if (status == StepStatus::Failed || producer.reject(step, message) ||
                    (status == StepStatus::Presented && step->fail(message))) {
                    return;
                }
            } else if (action.empty() &&
                       (status == StepStatus::Presented || status == StepStatus::Next ||
                        (producer.accept(step) && step->presented()))) {
                return;
            }
        } else if ((action == "stop-after-next" && current.step == step && step->stopAfterNext()) ||
                   (action == "next" && (status == StepStatus::Next || step->next())) ||
                   (action == "stop" && (status == StepStatus::Stop || step->stop())) ||
                   (action == "cancelled" && (status == StepStatus::Cancelled || step->cancel()))) {
            return;
        }
        return stale(response, "Invalid action for this step");
    }
};

EventRoutes::EventRoutes(httplib::Server &server, Deliver deliver, std::chrono::milliseconds lease,
                         Ended ended)
    : ended_(std::move(ended)) {
    // cpp-httplib defaults to SO_REUSEPORT where available. Two listeners on
    // the same port would distribute one job's steps across different viewers.
    server.set_socket_options([](socket_t socket) {
#ifdef _WIN32
        httplib::set_socket_opt(socket, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, 1);
#else
        httplib::set_socket_opt(socket, SOL_SOCKET, SO_REUSEADDR, 1);
#endif
    });
    server.set_payload_max_length(32 * 1024 * 1024);
    server.set_keep_alive_max_count(1);
    // At most one producer and one poll can block concurrently.
    server.new_task_queue = [] { return new httplib::ThreadPool(4, 8, 16); };
    if (!deliver) {
        browser_ = std::make_unique<Browser>(producer_, lease);
        const auto control = [this](const httplib::Request &req, httplib::Response &res) {
            browser_->control(req, res);
        };
        server.Get("/wait-event", control);
        server.Post("/(presented|advance|heartbeat|disconnect)", control);
    }
    server.Post("/(event|end)", [this, deliver = std::move(deliver)](
                                    const httplib::Request &request, httplib::Response &response) {
        postEvent(request, response, deliver);
    });
}

EventRoutes::~EventRoutes() = default;

void EventRoutes::shutdown() {
    if (browser_) {
        const std::lock_guard lock{browser_->mutex};
        browser_->close();
    } else {
        producer_.shutdown();
    }
}

void EventRoutes::postEvent(const httplib::Request &request, httplib::Response &response,
                            const Deliver &deliver) {
    // This endpoint is for a local process. Do not accept requests made by a
    // webpage, including a page served by a different port on localhost.
    if (request.has_header("Origin") || request.has_header("Sec-Fetch-Site")) {
        return error(response, 403, "Browser submissions are disabled");
    }
    const auto session = request.get_header_value("X-NH-Session");
    const auto number = request.get_header_value("X-NH-Sequence");
    if (!validId(request, "X-NH-Session")) {
        return error(response, 400, "Invalid X-NH-Session");
    }
    std::uint64_t sequence{};
    const auto end = number.data() + number.size();
    const auto [ptr, ec] = std::from_chars(number.data(), end, sequence);
    if (request.get_header_value_count("X-NH-Sequence") != 1 || ec != std::errc{} || ptr != end ||
        sequence == 0) {
        return error(response, 400, "Expected a positive integer in X-NH-Sequence");
    }
    if (request.path == "/end") {
        if (!request.body.empty()) {
            return error(response, 400, "Expected an empty end request");
        }
        const auto result =
            browser_ ? browser_->end(session, sequence) : producer_.end(session, sequence);
        if (result == viewer::EndResult::Conflict) {
            return error(response, 409, "Session can only end after the matching Next");
        }
        if (result == viewer::EndResult::Ended && ended_) {
            ended_(session);
        }
        response.status = 204;
        return;
    }
    const auto type = request.get_header_value("Content-Type");
    if (request.get_header_value_count("Content-Type") != 1 ||
        type.substr(0, type.find(';')) != "application/json") {
        return error(response, 415, "Expected application/json");
    }
    const auto format = request.get_header_value("X-NH-Format");
    if (request.get_header_value_count("X-NH-Format") != 1 ||
        (format != "phoenix" && format != "edm4hep")) {
        return error(response, 400, "Expected phoenix or edm4hep in X-NH-Format");
    }

    // Only the original request may occupy a worker while the user inspects
    // this event. A retry can recover a lost reply without a second advance.
    const auto [admission, step] = browser_ ? browser_->offer(request, session, sequence)
                                            : producer_.submit(session, sequence);
    switch (admission) {
    case Admission::Retry:
        return respond(response, *step);
    case Admission::Busy:
        return error(response, 409, "Another event is pending");
    case Admission::WrongSession:
        return error(response, 409, "Viewer is attached to another session");
    case Admission::Stale:
        return error(response, 409, "Stale event sequence");
    case Admission::Closed:
        return error(response, 503, "Event session closed");
    case Admission::Stopped:
        response.set_content(R"({"action":"stop"})", "application/json");
        return;
    case Admission::Accepted:
        break;
    }

    const auto reject = [&](std::string message) {
        if (producer_.reject(step, std::move(message))) {
            return error(response, 422, step->error());
        }
        // Stop or shutdown may have won the race with a bad payload.
        return respond(response, *step);
    };

    try {
        if (deliver) {
            deliver(producer_, step, request);
        }
    } catch (const Error &e) {
        return reject(e.what());
    } catch (const std::invalid_argument &e) {
        return reject(e.what());
    } catch (...) {
        step->cancel();
        throw;
    }

    // Inspection can continue while the producer socket and viewer lease
    // remain live. Next, Stop and shutdown wake this wait directly.
    for (;;) {
        const auto status = step->waitFor(100ms);
        if (browser_) {
            const std::lock_guard lock{browser_->mutex};
            browser_->checkLease();
            if (!pending(status) && browser_->current.step == step) {
                std::string{}.swap(browser_->body);
            }
        }
        if (!pending(status)) {
            return respond(response, *step);
        }
        if (request.is_connection_closed()) {
            step->cancel();
        }
    }
}

} // namespace nodehammer::web
