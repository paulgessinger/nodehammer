#pragma once

#include <nodehammer/phoenix_json.hpp>

#include <httplib.h>
#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdint>
#include <random>
#include <stdexcept>
#include <string>
#include <utility>

namespace nodehammer::example {

enum class Action { Next, Stop };

/// One loopback session per reconstruction job. Call from a single producer
/// thread. Only this example needs cpp-httplib and nlohmann/json headers.
class EventClient {
  public:
    explicit EventClient(int port, std::chrono::seconds inspection_timeout = std::chrono::hours(24))
        : http_("127.0.0.1", port) {
        if (port < 1 || port > 65535 || inspection_timeout.count() <= 0) {
            throw std::invalid_argument("Invalid viewer port or inspection timeout");
        }
        std::random_device random;
        session_ = std::to_string(random()) + "-" + std::to_string(random());
        http_.set_read_timeout(inspection_timeout);
    }

    [[nodiscard]] Action showAndWait(const EventScene &event) {
        if (next_sequence_ == 0) {
            throw std::logic_error("The event session has ended");
        }
        // Phoenix cannot represent detector references, track states or all
        // associations. Propagate NH1401 before sending anything in that case.
        const auto body = toPhoenixJson(event);
        if (body.size() > 32 * 1024 * 1024) {
            throw std::length_error("Phoenix JSON exceeds the viewer's 32 MiB event limit");
        }
        // A lost response leaves the outcome unknown. A rejected payload
        // can be corrected and retried with the same sequence number.
        const auto sequence = std::exchange(next_sequence_, 0);
        const httplib::Headers headers{{"X-NH-Session", session_},
                                       {"X-NH-Sequence", std::to_string(sequence)},
                                       {"X-NH-Format", "phoenix"}};
        const auto reply = http_.Post("/event", headers, body, "application/json");
        if (!reply) {
            throw std::runtime_error("Viewer POST failed: " + httplib::to_string(reply.error()));
        }
        if (reply->status != 200) {
            if (reply->status == 422) {
                next_sequence_ = sequence;
            }
            throw std::runtime_error("Viewer HTTP " + std::to_string(reply->status) + " " +
                                     reply->body);
        }
        const auto data = nlohmann::json::parse(reply->body, nullptr, false);
        if (data.contains("action") && data.at("action") == "next") {
            next_sequence_ = sequence + 1;
            return Action::Next;
        }
        if (data.contains("action") && data.at("action") == "stop") {
            return Action::Stop;
        }
        throw std::runtime_error("Unexpected viewer response: " + reply->body);
    }

    /// Call after the final Next, including when abandoning a rejected event.
    /// Stop and unknown outcomes never send /end. Cleanup is explicit to
    /// keep network requests out of the destructor.
    void finish() {
        if (next_sequence_ > 1) {
            const httplib::Headers headers{{"X-NH-Session", session_},
                                           {"X-NH-Sequence", std::to_string(next_sequence_ - 1)}};
            const auto reply = http_.Post("/end", headers, "", "text/plain");
            if (!reply || reply->status != 204) {
                throw std::runtime_error("Could not end the event session: " +
                                         (reply ? reply->body : httplib::to_string(reply.error())));
            }
        }
        next_sequence_ = 0;
    }

  private:
    httplib::Client http_;
    std::string session_;
    std::uint64_t next_sequence_{1};
};

} // namespace nodehammer::example
