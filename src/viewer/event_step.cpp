#include <viewer/event_step.hpp>

#include <utility>

namespace nodehammer::viewer {
namespace {

bool pending(StepStatus status) {
    return status == StepStatus::Loading || status == StepStatus::Presented;
}

} // namespace

EventStep::EventStep(std::string session_id, std::uint64_t sequence_number, bool monitoring,
                     bool follows_next)
    : session(std::move(session_id)), sequence(sequence_number), monitor(monitoring),
      keep_on_failure_(monitoring || follows_next) {}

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
    keep_on_failure_ = monitor;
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

bool EventStep::failedWhileAttached() const {
    const std::lock_guard lock{mutex_};
    return keep_on_failure_ && status_ == StepStatus::Failed;
}

bool EventStep::stopAfterFailure() {
    const std::lock_guard lock{mutex_};
    if (!keep_on_failure_ || status_ != StepStatus::Failed) {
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

// Caller holds mutex_. A failed decode may arrive before the viewer receives
// BeginEvent. Stop on the last visible frame still belongs to this session.
bool EventProducer::stopping() const {
    return (loading_ && loading_->stopRequested()) ||
           (latest_ && (!loading_ || loading_->rejected()) && latest_->stopRequested());
}

void EventProducer::retire() {
    // A rejected last sample did not supersede the last accepted frame.
    final_ = loading_ && (!loading_->rejected() || !latest_) ? loading_ : latest_;
    const auto status = final_->status();
    const auto last_next = status == StepStatus::Next ? final_->sequence : 0;
    const auto stopped = stopping() || (final_->monitor && status == StepStatus::Stop);
    retired_.emplace(final_->session, Receipt{last_next, final_->monitor, stopped});
    loading_.reset();
    latest_.reset();
}

bool EventProducer::released(const std::string &session) {
    const std::lock_guard lock{mutex_};
    const auto &current = loading_ ? loading_ : latest_;
    return retired_.contains(session) || (current && current->session == session && stopping());
}

Submission EventProducer::submit(std::string session, std::uint64_t sequence, bool monitor) {
    const std::lock_guard lock{mutex_};
    // No HTTP request is outstanding between steps. Honour the viewer's
    // Stop before admitting either the old producer or its replacement.
    if (stopping()) {
        retire();
    }
    const auto receipt = retired_.find(session);
    if (monitor && receipt != retired_.end() && receipt->second.monitor &&
        receipt->second.stopped) {
        return {Admission::Stopped, {}};
    }
    if (final_ && final_->session == session && final_->sequence == sequence) {
        return final_->monitor == monitor ? Submission{Admission::Retry, final_}
                                          : Submission{Admission::WrongSession, {}};
    }
    if (receipt != retired_.end()) {
        if (!monitor && !receipt->second.monitor && receipt->second.stopped &&
            sequence > receipt->second.last_next) {
            return {Admission::Stopped, {}};
        }
        return {Admission::Closed, {}};
    }
    // Keep a rejected blocking attempt for Stop only. Sequence checks, a
    // replay of the last Next and a corrected retry use the accepted step.
    const bool reserved = loading_ && (loading_->monitor || !loading_->rejected());
    if (const auto &current = reserved ? loading_ : latest_) {
        const auto status = current->status();
        // A tab can close just after accepting the final action. An HTTP
        // retry may still recover that reply without reopening the session.
        if (current->session == session && current->sequence == sequence &&
            (!closed_ || status == StepStatus::Next || status == StepStatus::Stop)) {
            return current->monitor == monitor ? Submission{Admission::Retry, current}
                                               : Submission{Admission::WrongSession, {}};
        }
        if (closed_) {
            return {Admission::Closed, {}};
        }
        // Stop can arrive directly at a step during decoding. Observe that
        // action before comparing a subsequent job with the old binding.
        if (!pending(status) && status != StepStatus::Next && !current->rejected()) {
            retire();
            if (const auto it = retired_.find(session); it != retired_.end()) {
                return {monitor && it->second.monitor && it->second.stopped ? Admission::Stopped
                                                                            : Admission::Closed,
                        {}};
            }
        } else if (current->monitor != monitor) {
            return {Admission::WrongSession, {}};
        } else if (current->session == session && sequence < current->sequence) {
            return {Admission::Stale, {}};
        } else if ((latest_ || current->rejected()) && current->session != session) {
            return {Admission::WrongSession, {}};
        } else if (pending(status)) {
            return {Admission::Busy, {}};
        }
    } else if (closed_) {
        return {Admission::Closed, {}};
    }
    loading_ =
        std::make_shared<EventStep>(std::move(session), sequence, monitor, latest_ != nullptr);
    return {Admission::Accepted, loading_};
}

bool EventProducer::accept(const std::shared_ptr<EventStep> &step) {
    const std::lock_guard lock{mutex_};
    if (!loading_ || loading_ != step) {
        return false;
    }
    const std::lock_guard step_lock{step->mutex_};
    if (step->status_ != StepStatus::Loading) {
        return false;
    }
    // A display failure after acceptance is terminal for a blocking job.
    step->keep_on_failure_ = step->monitor;
    latest_ = std::move(loading_);
    return true;
}

bool EventProducer::reject(const std::shared_ptr<EventStep> &step, std::string message) {
    const std::lock_guard lock{mutex_};
    if (!loading_ || loading_ != step ||
        !step->finish(StepStatus::Failed, std::move(message), true)) {
        return false;
    }
    // Only the first malformed blocking request leaves the viewer unbound.
    if (!step->monitor && !latest_) {
        loading_.reset();
    }
    return true;
}

EndResult EventProducer::end(const std::string &session, std::uint64_t sequence,
                             bool expire_monitor) {
    const std::lock_guard lock{mutex_};
    if (const auto it = retired_.find(session); it != retired_.end()) {
        // A monitor's last publication can be in the dropped queue. Any
        // delayed end for that job is harmless. Blocking jobs stay exact.
        return it->second.monitor || (it->second.last_next != 0 && it->second.last_next == sequence)
                   ? EndResult::Retry
                   : EndResult::Conflict;
    }
    const auto &current = loading_ ? loading_ : latest_;
    if (!closed_ && current && current->monitor && current->session == session) {
        if (expire_monitor) {
            current->cancel();
        } else {
            const auto status = current->status();
            // A cancelled or failed display may have dropped the last
            // queued publication before its publisher sent the end request.
            if (pending(status) || ((status == StepStatus::Next || current->rejected()) &&
                                    !stopping() && current->sequence != sequence)) {
                return EndResult::Conflict;
            }
        }
        retire();
        return EndResult::Ended;
    }
    if (expire_monitor || closed_ || (loading_ && !loading_->rejected()) || !latest_ ||
        latest_->session != session || latest_->sequence != sequence ||
        latest_->status() != StepStatus::Next) {
        return EndResult::Conflict;
    }
    retire();
    return EndResult::Ended;
}

void EventProducer::disconnect() {
    const std::lock_guard lock{mutex_};
    if (const auto current = loading_ ? loading_ : latest_) {
        current->cancel();
        // Record an acknowledged Stop before marking a disconnected monitor
        // as unavailable to its worker. Disconnect alone is not user Stop.
        retire();
        if (current->monitor) {
            current->stopAfterNext();
        }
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
