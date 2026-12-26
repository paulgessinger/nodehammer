#include <viewer/event_step.hpp>
#include <viewer/viewer_connection.hpp>

#include <utility>

namespace nodehammer::viewer {

void ViewerConnection::setEventOptions(const EventDisplayOptions &options) {
    const std::lock_guard lock{mutex_};
    event_options_ = options;
}

EventDisplayOptions ViewerConnection::eventOptions() {
    const std::lock_guard lock{mutex_};
    return event_options_;
}

void ViewerConnection::submit(commands::Command command) {
    const std::lock_guard lock{mutex_};
    if (std::holds_alternative<commands::BeginEvent>(command)) {
        // A producer can disconnect or reject input faster than a stalled
        // viewer drains its mailbox. Release abandoned payloads before
        // queuing the next attempt, preserving the order of camera commands.
        std::erase_if(commands_, [](const auto &queued) {
            if (const auto *show = std::get_if<commands::ShowEvent>(&queued)) {
                return show->step && show->step->status() != StepStatus::Loading;
            }
            if (const auto *begin = std::get_if<commands::BeginEvent>(&queued)) {
                return begin->step && begin->step->status() != StepStatus::Loading;
            }
            return false;
        });
    }
    commands_.push_back(std::move(command));
}

std::vector<commands::Command> ViewerConnection::takeCommands() {
    const std::lock_guard lock{mutex_};
    return std::exchange(commands_, {});
}

void ViewerConnection::publish(events::Event event) {
    const std::lock_guard lock{mutex_};
    // A slow consumer needs the latest pose, not every intermediate animation
    // frame. Never coalesce across a response or a scene lifecycle event.
    if (std::holds_alternative<events::CameraChanged>(event) && !events_.empty() &&
        std::holds_alternative<events::CameraChanged>(events_.back())) {
        events_.back() = std::move(event);
    } else {
        events_.push_back(std::move(event));
    }
}

std::vector<events::Event> ViewerConnection::takeEvents() {
    const std::lock_guard lock{mutex_};
    // Move the queued batch out and leave an empty queue, under the same lock.
    return std::exchange(events_, {});
}

} // namespace nodehammer::viewer
