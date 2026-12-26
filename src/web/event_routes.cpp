#include "web/event_routes.hpp"

#include <nodehammer/diagnostics.hpp>

#include <httplib.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <charconv>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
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

    viewer::EndResult end(const std::string &session, std::uint64_t sequence, bool expire_monitor) {
        const std::lock_guard lock{mutex};
        checkLease();
        const auto result = producer.end(session, sequence, expire_monitor);
        if (result == viewer::EndResult::Ended) {
            ended = session;
            std::string{}.swap(body);
            announce = true;
            changed.notify_all();
        }
        return result;
    }

    viewer::Submission offer(Input input, const std::string &session, std::uint64_t sequence,
                             bool monitor = false) {
        const std::lock_guard lock{mutex};
        // Expire the previous tab before reserving work for its successor.
        // No deadline applies while waiting for the first page to load.
        checkLease();
        auto submission = producer.submit(session, sequence, monitor);
        if (submission.admission != Admission::Accepted) {
            return submission;
        }
        // A malformed event may be corrected and resubmitted under the same
        // producer sequence. Late browser actions belong to the old attempt.
        try {
            previous = std::move(current);
            current = {submission.step, std::to_string(++generation)};
            format = input.format;
            body = input.bytes;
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
                if (current.step->monitor) {
                    response.set_header("X-NH-Monitor", "1");
                }
                response.set_content(body,
                                     format == "nhe" ? "application/x-nhe" : "application/json");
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
        } else if (action == "stop" && step->rejected() && current.step &&
                   (current.step == step || (step->monitor && current.step->monitor &&
                                             current.step->session == step->session))) {
            // A monitor may already have advanced within the same job. A
            // blocking Stop must match the attempt, even on a corrected retry.
            const auto &target = current.step;
            if (target->status() == StepStatus::Stop || target->stop() || target->stopAfterNext() ||
                target->stopAfterFailure()) {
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

// One worker handles monitoring independently of HTTP request lifetimes.
// The active payload is stable through presentation and pause. Only the
// undisplayed successor may be replaced. Blocking events bypass this queue.
struct EventRoutes::Monitor {
    struct Packet {
        std::uint64_t sequence;
        std::string format, bytes;
    };

    using Clock = std::chrono::steady_clock;
    EventRoutes &routes;
    const std::chrono::milliseconds idle, drain;
    std::mutex mutex;
    std::condition_variable changed;
    std::thread worker;
    bool closed{}, draining{};
    Clock::time_point deadline{};
    std::shared_ptr<EventStep> active;
    std::optional<Packet> native, latest;

    Monitor(EventRoutes &owner, std::chrono::milliseconds idle_timeout,
            std::chrono::milliseconds drain_timeout)
        : routes(owner), idle(idle_timeout), drain(drain_timeout) {}

    // Called with mutex held. Browser control takes only the browser lock,
    // never this one. Native CPU preparation runs outside both locks.
    Admission start(const std::string &session, Packet packet) {
        const auto [admission, step] =
            routes.browser_ ? routes.browser_->offer({packet.format, packet.bytes}, session,
                                                     packet.sequence, true)
                            : routes.producer_.submit(session, packet.sequence, true);
        if (admission == Admission::Accepted) {
            active = step;
            if (routes.deliver_) {
                native = std::move(packet);
            }
            changed.notify_one();
        } else if (admission == Admission::Retry) {
            if (step->status() == StepStatus::Stop) {
                return Admission::Stopped;
            }
            if (step->status() != StepStatus::Next || step->stopRequested()) {
                return Admission::Closed;
            }
        }
        return admission;
    }

    void clear() {
        active.reset();
        native.reset();
        latest.reset();
        draining = false;
    }

    std::uint64_t lastSequence() const { return latest ? latest->sequence : active->sequence; }

    // Keep ownership even between samples, including after a rejected decode.
    // A slow publisher can resume after the idle period until another job
    // claims the viewer. An explicit end always has a bounded grace period.
    // Delayed requests from already retired jobs must never evict a new one.
    void checkSession(const std::string &incoming = {}) {
        if (!active) {
            return;
        }
        const auto status = active->status();
        if (active->stopRequested() ||
            (!pending(status) && status != StepStatus::Next && !active->rejected()) ||
            routes.producer_.released(active->session)) {
            clear();
            return;
        }
        const bool elapsed = Clock::now() >= deadline;
        if ((draining && elapsed) ||
            ((draining || elapsed) && !incoming.empty() && incoming != active->session &&
             !routes.producer_.released(incoming))) {
            routes.end(active->session, lastSequence(), true);
            clear();
        }
    }

    viewer::Submission debug(const std::string &session, std::uint64_t sequence, Input input) {
        const std::lock_guard lock{mutex};
        checkSession(session);
        return routes.browser_ ? routes.browser_->offer(input, session, sequence)
                               : routes.producer_.submit(session, sequence);
    }

    Admission publish(const std::string &session, std::uint64_t sequence, Input input) {
        const std::lock_guard lock{mutex};
        if (closed) {
            return Admission::Closed;
        }
        checkSession(session);
        if (active) {
            if (active->session != session) {
                if (routes.producer_.released(session)) {
                    // Recover the old Stop even while a new monitor is live.
                    return routes.producer_.submit(session, sequence, true).admission;
                }
                return Admission::WrongSession;
            }
            if (sequence == lastSequence()) {
                return Admission::Retry;
            }
            if (draining || sequence < lastSequence()) {
                return Admission::Stale;
            }
            latest = Packet{sequence, std::string(input.format), std::string(input.bytes)};
            deadline = Clock::now() + idle;
            changed.notify_one();
            return Admission::Accepted;
        }
        if (!worker.joinable()) {
            worker = std::thread([this] { run(); });
        }
        deadline = Clock::now() + idle;
        return start(session, {sequence, std::string(input.format), std::string(input.bytes)});
    }

    viewer::EndResult end(const std::string &session, std::uint64_t sequence) {
        const std::lock_guard lock{mutex};
        checkSession();
        if (active && active->session == session) {
            if (lastSequence() != sequence) {
                return viewer::EndResult::Conflict;
            }
            if (latest || pending(active->status())) {
                // A retry never extends the grace period.
                if (!draining) {
                    draining = true;
                    deadline = Clock::now() + drain;
                    changed.notify_one();
                }
                return viewer::EndResult::Draining;
            }
            clear();
        }
        return routes.end(session, sequence);
    }

    void run() {
        std::unique_lock lock{mutex};
        for (;;) {
            changed.wait(lock, [&] { return closed || active; });
            if (closed) {
                return;
            }
            const auto step = active;
            auto work = std::exchange(native, std::nullopt);
            lock.unlock();
            try {
                if (work && step->status() == StepStatus::Loading) {
                    routes.deliver_(routes.producer_, step, {work->format, work->bytes});
                }
            } catch (const std::exception &error) {
                if (!routes.producer_.reject(step, error.what())) {
                    step->fail(error.what());
                }
            } catch (...) {
                step->cancel();
            }
            work.reset();
            const auto status = routes.poll(step);
            lock.lock();
            if (closed || active != step) {
                continue;
            }
            try {
                checkSession();
                if (!active || pending(status)) {
                    continue;
                }
                if (latest) {
                    auto packet = std::move(*latest);
                    latest.reset();
                    if (start(step->session, std::move(packet)) == Admission::Accepted) {
                        continue;
                    }
                } else if (draining) {
                    routes.end(step->session, step->sequence);
                } else {
                    // There is no outstanding socket between samples. Keep
                    // checking the lease and Stop even if the publisher died.
                    changed.wait_for(lock, 100ms);
                    continue;
                }
            } catch (...) {
                // Let a fresh job attach after allocation or mailbox failure.
                step->stopAfterNext();
            }
            clear();
        }
    }

    void shutdown() {
        {
            const std::lock_guard lock{mutex};
            if (closed) {
                return;
            }
            closed = true;
            changed.notify_all();
        }
        if (worker.joinable()) {
            worker.join();
        }
    }
};

EventRoutes::EventRoutes(httplib::Server &server, Deliver deliver, std::chrono::milliseconds lease,
                         Ended ended, std::chrono::milliseconds monitor_idle,
                         std::chrono::milliseconds monitor_drain)
    : ended_(std::move(ended)), deliver_(std::move(deliver)),
      monitor_(std::make_unique<Monitor>(*this, monitor_idle, monitor_drain)) {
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
    if (!deliver_) {
        browser_ = std::make_unique<Browser>(producer_, lease);
        const auto control = [this](const httplib::Request &req, httplib::Response &res) {
            browser_->control(req, res);
        };
        server.Get("/wait-event", control);
        server.Post("/(presented|advance|heartbeat|disconnect)", control);
    }
    server.Post("/(event|end|publish)",
                [this](const httplib::Request &request, httplib::Response &response) {
                    postEvent(request, response);
                });
}

EventRoutes::~EventRoutes() { shutdown(); }

void EventRoutes::shutdown() {
    if (browser_) {
        const std::lock_guard lock{browser_->mutex};
        browser_->close();
    } else {
        producer_.shutdown();
    }
    monitor_->shutdown();
}

viewer::EndResult EventRoutes::end(const std::string &session, std::uint64_t sequence,
                                   bool expire_monitor) {
    const auto result = browser_ ? browser_->end(session, sequence, expire_monitor)
                                 : producer_.end(session, sequence, expire_monitor);
    if (result == viewer::EndResult::Ended && ended_) {
        ended_(session);
    }
    return result;
}

void EventRoutes::postEvent(const httplib::Request &request, httplib::Response &response) {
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
        const auto result = monitor_->end(session, sequence);
        if (result == viewer::EndResult::Conflict) {
            return error(response, 409, "Session can only end after the matching Next");
        }
        response.status = result == viewer::EndResult::Draining ? 202 : 204;
        return;
    }
    const auto type = request.get_header_value("Content-Type");
    const auto format = request.get_header_value("X-NH-Format");
    const auto expected = format == "nhe" ? "application/x-nhe" : "application/json";
    if (request.get_header_value_count("Content-Type") != 1 ||
        type.substr(0, type.find(';')) != expected) {
        return error(response, 415, std::string("Expected ") + expected);
    }
    if (request.get_header_value_count("X-NH-Format") != 1 ||
        (format != "phoenix" && format != "edm4hep" && format != "nhe")) {
        return error(response, 400, "Expected nhe, phoenix or edm4hep in X-NH-Format");
    }

    const Input input{format, request.body, &request};
    if (request.path == "/publish") {
        const auto admission = monitor_->publish(session, sequence, input);
        if (admission == Admission::Accepted || admission == Admission::Retry) {
            response.status = 202;
            return;
        }
        if (admission == Admission::Stopped) {
            response.set_content(R"({"action":"stop"})", "application/json");
            return;
        }
        if (admission == Admission::Closed) {
            return error(response, 503, "Monitor session closed");
        }
        return error(response, 409,
                     admission == Admission::Stale ? "Stale publication or monitor ending"
                                                   : "Viewer is attached to another session");
    }

    // Only the original request may occupy a worker while the user inspects
    // this event. A retry can recover a lost reply without a second advance.
    const auto [admission, step] = monitor_->debug(session, sequence, input);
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
        if (deliver_) {
            deliver_(producer_, step, input);
        }
    } catch (const Error &e) {
        return reject(e.what());
    } catch (const std::invalid_argument &e) {
        return reject(e.what());
    } catch (...) {
        step->cancel();
        throw;
    }

    while (pending(poll(step))) {
        if (request.is_connection_closed()) {
            step->cancel();
        }
    }
    respond(response, *step);
}

StepStatus EventRoutes::poll(const std::shared_ptr<EventStep> &step) {
    // Next, Stop and shutdown wake this wait directly. A timeout allows
    // either mode to check its own source, plus the browser lease.
    const auto status = step->waitFor(100ms);
    if (browser_) {
        const std::lock_guard lock{browser_->mutex};
        browser_->checkLease();
        if (!pending(status) && browser_->current.step == step) {
            std::string{}.swap(browser_->body);
        }
    }
    return status;
}

} // namespace nodehammer::web
