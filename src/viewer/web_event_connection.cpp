#include "event/event_record_internal.hpp"
#include "event/event_record_validation.hpp"

#include <viewer/event_source.hpp>
#include <viewer/event_step.hpp>
#include <viewer/web_event_connection.hpp>

#include <emscripten/emscripten.h>

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>

// clang-format off
EM_JS(void, nh_live_action, (const char *action, const char *reason), {
    if (Module['liveEventAction']) {
        Module['liveEventAction'](UTF8ToString(action), UTF8ToString(reason));
    }
});
// clang-format on

namespace nodehammer::viewer {
namespace {

class WebEventConnection final : public ViewerConnection {
  public:
    bool begin(std::string_view session, std::string_view sequence, std::string_view format,
               bool monitor) {
        // Keep the original decimal sequence on the JS side for replies. JS
        // numbers cannot represent all the identifiers in the protocol.
        std::uint64_t number{};
        const auto end = sequence.data() + sequence.size();
        const auto [ptr, ec] = std::from_chars(sequence.data(), end, number);
        if (session.empty() || ec != std::errc{} || ptr != end || number == 0 ||
            (format != "phoenix" && format != "edm4hep" && format != "nhe")) {
            return false;
        }
        format_ = format;
        const bool follows_next =
            step_ && step_->session == session &&
            (step_->status() == StepStatus::Next || step_->failedWhileAttached());
        step_ = std::make_shared<EventStep>(std::string(session), number, monitor, follows_next);
        reported_ = StepStatus::Loading;
        reported_stop_ = false;
        submit(commands::BeginEvent{step_});
        return true;
    }

    void deliver(std::string_view bytes, bool worker_decoded = false) {
        if (!step_ || step_->status() != StepStatus::Loading) {
            return;
        }
        try {
            EventSource source;
            if (worker_decoded && format_ == "nhe") {
                // Only unpackEventRecord in the compute worker supplies these
                // verified NHF2 bytes. Keep row and semantic checks in this heap.
                auto remaining = nodehammer::detail::sceneBudget;
                source.events.push_back(nodehammer::detail::materializeEvent(
                    std::as_bytes(std::span{bytes}), remaining));
            } else {
                source = loadSingleEvent(bytes, format_);
            }
            submit(commands::ShowEvent{step_, std::move(source)});
        } catch (const std::exception &e) {
            step_->fail(e.what());
        }
    }

    void fail(const char *error) {
        if (step_ && step_->status() == StepStatus::Loading) {
            step_->fail(error);
        }
    }

    void detach(std::string_view error) {
        if (step_) {
            step_->cancel();
            step_.reset();
        }
        if (!error.empty()) {
            submit(commands::EventDisconnected{std::string(error)});
        }
    }

    void end(std::string_view session) {
        if (step_ && step_->session == session) {
            detach({});
        }
        submit(commands::EndEvents{std::string(session)});
    }

    void poll() override {
        (void)takeEvents(); // No camera protocol on the event connection.
        if (!step_) {
            return;
        }
        const auto status = step_->status();
        const bool changed = status != reported_;
        if (!changed && status != StepStatus::Next && !step_->failedWhileAttached()) {
            return;
        }
        reported_ = status;
        switch (status) {
        case StepStatus::Loading:
            break;
        case StepStatus::Presented:
            nh_live_action("presented", "");
            break;
        case StepStatus::Next:
            if (changed) {
                nh_live_action("next", "");
            }
            // Next is already final. A later Stop targets the idle producer,
            // and must never mutate or re-send that original outcome.
            if (!reported_stop_ && step_->stopRequested()) {
                reported_stop_ = true;
                nh_live_action("stop-after-next", "");
            }
            break;
        case StepStatus::Stop:
            nh_live_action("stop", "");
            break;
        case StepStatus::Failed:
            if (changed) {
                nh_live_action("failed", step_->error().c_str());
            }
            if (!reported_stop_ && step_->stopRequested()) {
                reported_stop_ = true;
                nh_live_action("stop-after-failure", "");
            }
            break;
        case StepStatus::Cancelled:
            nh_live_action("cancelled", "");
            break;
        }
    }

  private:
    std::shared_ptr<EventStep> step_;
    std::string format_;
    StepStatus reported_{StepStatus::Loading};
    bool reported_stop_{};
};

std::weak_ptr<WebEventConnection> active_connection;
} // namespace

std::shared_ptr<ViewerConnection> makeWebEventConnection() {
    auto connection = std::make_shared<WebEventConnection>();
    active_connection = connection;
    return connection;
}

} // namespace nodehammer::viewer

extern "C" {
EMSCRIPTEN_KEEPALIVE
int nh_live_begin(const char *session, const char *sequence, const char *format, int monitor) {
    auto connection = nodehammer::viewer::active_connection.lock();
    return connection && session && sequence && format &&
           connection->begin(session, sequence, format, monitor != 0);
}

EMSCRIPTEN_KEEPALIVE
void nh_live_data(const char *data, std::size_t size) {
    if (auto connection = nodehammer::viewer::active_connection.lock(); connection && data) {
        connection->deliver({data, size});
    }
}

EMSCRIPTEN_KEEPALIVE
void nh_live_decoded(const char *data, std::size_t size, const char *error) {
    if (auto connection = nodehammer::viewer::active_connection.lock()) {
        if (error) {
            connection->fail(error);
        } else if (data) {
            connection->deliver({data, size}, true);
        }
    }
}

EMSCRIPTEN_KEEPALIVE
void nh_live_detach(const char *error) {
    if (auto connection = nodehammer::viewer::active_connection.lock()) {
        connection->detach(error ? error : "");
    }
}

EMSCRIPTEN_KEEPALIVE
void nh_live_end(const char *session) {
    if (auto connection = nodehammer::viewer::active_connection.lock(); connection && session) {
        connection->end(session);
    }
}

EMSCRIPTEN_KEEPALIVE
void nh_live_control(const char *message) {
    if (auto connection = nodehammer::viewer::active_connection.lock()) {
        connection->submit(nodehammer::viewer::commands::EventDisconnected{message ? message : ""});
    }
}
} // extern "C"
