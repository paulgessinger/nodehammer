#include <viewer/event_step.hpp>

#include <utility>

namespace nodehammer::viewer {
namespace {

bool pending(StepStatus status) {
    return status == StepStatus::Loading || status == StepStatus::Presented;
}

} // namespace

EventStep::EventStep(std::string session_id, std::uint64_t sequence_number)
    : session(std::move(session_id)), sequence(sequence_number) {}

StepStatus EventStep::status() const {
    const std::lock_guard lock{mutex_};
    return status_;
}

std::string EventStep::error() const {
    const std::lock_guard lock{mutex_};
    return error_;
}

bool EventStep::rejected() const {
    const std::lock_guard lock{mutex_};
    return rejected_;
}

bool EventStep::presented() {
    const std::lock_guard lock{mutex_};
    if (status_ != StepStatus::Loading) {
        return false;
    }
    status_ = StepStatus::Presented;
    return true;
}

bool EventStep::finish(StepStatus result, std::string message, bool rejected) {
    {
        const std::lock_guard lock{mutex_};
        if (!pending(status_) || (result == StepStatus::Next && status_ != StepStatus::Presented)) {
            return false;
        }
        error_ = std::move(message);
        rejected_ = rejected;
        status_ = result;
    }
    done_.notify_all();
    return true;
}

bool EventStep::next() { return finish(StepStatus::Next); }
bool EventStep::stop() { return finish(StepStatus::Stop); }
bool EventStep::cancel() { return finish(StepStatus::Cancelled); }
bool EventStep::fail(std::string message) { return finish(StepStatus::Failed, std::move(message)); }

bool EventStep::stopAfterNext() {
    const std::lock_guard lock{mutex_};
    if (status_ != StepStatus::Next) {
        return false;
    }
    stop_requested_ = true;
    return true;
}

bool EventStep::stopRequested() const {
    const std::lock_guard lock{mutex_};
    return stop_requested_;
}

StepStatus EventStep::waitFor(std::chrono::milliseconds timeout) const {
    std::unique_lock lock{mutex_};
    done_.wait_for(lock, timeout, [this] { return !pending(status_); });
    return status_;
}

EventProducer::~EventProducer() { shutdown(); }

void EventProducer::retire() {
    final_ = loading_ ? loading_ : latest_;
    const auto last_next = final_->status() == StepStatus::Next ? final_->sequence : 0;
    retired_.emplace(final_->session, Receipt{last_next, final_->stopRequested()});
    loading_.reset();
    latest_.reset();
}

Submission EventProducer::submit(std::string session, std::uint64_t sequence) {
    const std::lock_guard lock{mutex_};
    // No HTTP request is outstanding between steps. Honour the viewer's
    // Stop before admitting either the old producer or its replacement.
    if (!loading_ && latest_ && latest_->stopRequested()) {
        retire();
    }
    if (final_ && final_->session == session && final_->sequence == sequence) {
        return {Admission::Retry, final_};
    }
    if (const auto it = retired_.find(session); it != retired_.end()) {
        if (it->second.stopped_after_next && sequence > it->second.last_next) {
            return {Admission::Stopped, {}};
        }
        return {Admission::Closed, {}};
    }
    if (const auto &current = loading_ ? loading_ : latest_) {
        const auto status = current->status();
        // A tab can close just after accepting the final action. An HTTP
        // retry may still recover that reply without reopening the session.
        if (current->session == session && current->sequence == sequence &&
            (!closed_ || status == StepStatus::Next || status == StepStatus::Stop)) {
            return {Admission::Retry, current};
        }
        if (closed_) {
            return {Admission::Closed, {}};
        }
        // Stop can arrive directly at a step during decoding. Observe that
        // action before comparing a subsequent job with the old binding.
        if (!pending(status) && status != StepStatus::Next) {
            retire();
            if (retired_.contains(session)) {
                return {Admission::Closed, {}};
            }
        } else if (current->session == session && sequence < current->sequence) {
            return {Admission::Stale, {}};
        } else if (latest_ && latest_->session != session) {
            return {Admission::WrongSession, {}};
        } else if (pending(status)) {
            return {Admission::Busy, {}};
        }
    } else if (closed_) {
        return {Admission::Closed, {}};
    }
    loading_ = std::make_shared<EventStep>(std::move(session), sequence);
    return {Admission::Accepted, loading_};
}

bool EventProducer::accept(const std::shared_ptr<EventStep> &step) {
    const std::lock_guard lock{mutex_};
    if (!loading_ || loading_ != step || step->status() != StepStatus::Loading) {
        return false;
    }
    latest_ = std::move(loading_);
    return true;
}

bool EventProducer::reject(const std::shared_ptr<EventStep> &step, std::string message) {
    const std::lock_guard lock{mutex_};
    if (!loading_ || loading_ != step ||
        !step->finish(StepStatus::Failed, std::move(message), true)) {
        return false;
    }
    loading_.reset();
    return true;
}

EndResult EventProducer::end(const std::string &session, std::uint64_t sequence) {
    const std::lock_guard lock{mutex_};
    if (const auto it = retired_.find(session); it != retired_.end()) {
        return it->second.last_next != 0 && it->second.last_next == sequence ? EndResult::Retry
                                                                             : EndResult::Conflict;
    }
    if (closed_ || loading_ || !latest_ || latest_->session != session ||
        latest_->sequence != sequence || latest_->status() != StepStatus::Next) {
        return EndResult::Conflict;
    }
    retire();
    return EndResult::Ended;
}

void EventProducer::disconnect() {
    const std::lock_guard lock{mutex_};
    if (const auto &current = loading_ ? loading_ : latest_) {
        current->cancel();
        retire();
    }
}

void EventProducer::shutdown() {
    const std::lock_guard lock{mutex_};
    closed_ = true;
    if (const auto &current = loading_ ? loading_ : latest_) {
        current->cancel();
    }
}

} // namespace nodehammer::viewer
