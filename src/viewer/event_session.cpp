#include <viewer/event_session.hpp>

#include <exception>
#include <utility>

namespace nodehammer::viewer {

EventSession::~EventSession() {
    if (step_) {
        step_->cancel();
    }
}

bool EventSession::busy() const {
    if (!step_) {
        return false;
    }
    const auto status = step_->status();
    return status == StepStatus::Loading || status == StepStatus::Presented;
}

bool EventSession::attached() const {
    return busy() || (step_ && !stopping() &&
                      (step_->status() == StepStatus::Next || step_->failedWhileAttached()));
}

std::uint32_t EventSession::request(std::optional<std::size_t> seek) {
    if (!seek && animation.cycling()) {
        animation.play(false);
    }
    view.loading_index = seek;
    return ++request_;
}

bool EventSession::canCycle() const {
    return !attached() && !view.loading_index && view.source.size() > 1;
}

std::optional<std::size_t> EventSession::cycleTarget(double now) {
    if (!canCycle() || !animation.advance(now)) {
        return {};
    }
    return (view.index + 1) % view.source.size();
}

bool EventSession::current(std::uint32_t id) const { return id == request_ && !attached(); }

void EventSession::install(EventSource source, std::size_t index, EventRenderData data,
                           bool monitor) {
    view.source = std::move(source);
    view.index = index;
    view.loading_index.reset();
    view.current = std::move(data);
    view.select(std::nullopt);
    view.visible_outlines = 0;
    view.outline_note.clear();
    animation.installed(view.current.instance_count != 0, monitor);
    ++request_;
}

bool EventSession::open(std::uint32_t id, EventSource source, std::size_t index,
                        const EventDisplayOptions &options, const Upload &upload,
                        EventRenderData prepared) {
    if (!current(id)) {
        return false;
    }
    if (prepared.source.valid()) {
        view.applyStyles(prepared);
    } else {
        prepared = view.prepare(source, index, options);
    }
    upload(prepared);
    install(std::move(source), index, std::move(prepared));
    paused_ = false;
    deferred_.reset();
    step_.reset();
    installed_ = false;
    return true;
}

void EventSession::select(std::size_t index, const EventDisplayOptions &options,
                          const Upload &upload) {
    // A unit change needs only the resident scene. In particular it must not
    // contend with a worker seeking the same recording on disk.
    auto data = index == view.index && view.current.source.valid()
                    ? prepareEvent(view.current.source, options)
                    : prepareEvent(view.source.read(index), options);
    view.applyStyles(data);
    upload(data);
    view.current = std::move(data);
    view.select(std::nullopt);
    // Rebuilding the current event in new units must not invalidate an
    // outstanding file read. Only an actual navigation changes the request.
    if (view.index != index) {
        view.index = index;
        animation.installed(view.current.instance_count != 0);
        ++request_;
    }
}

void EventSession::rebuild(const EventDisplayOptions &options, const Upload &upload) {
    auto data = prepareEvent(view.current.source, options);
    view.applyStyles(data);
    data.selection = view.current.selection;
    auto fields = data.selection ? inspectEvent(data, *data.selection) : EventFields{};
    upload(data);
    view.current = std::move(data);
    view.fields = std::move(fields);
}

void EventSession::clear() {
    if (step_) {
        if (!step_->cancel()) {
            stop(step_);
        }
    }
    paused_ = false;
    deferred_.reset();
    step_.reset();
    clearView();
}

void EventSession::clearView() {
    installed_ = false;
    animation.play(false);
    view = {};
    ++request_;
}

void EventSession::expireFile() {
    if (view.loading_index) {
        ++request_;
    }
    animation.play(false);
    view = {};
}

void EventSession::stop(const std::shared_ptr<EventStep> &step) {
    if (step && step == step_ &&
        (step->stop() || step->stopAfterNext() || step->stopAfterFailure())) {
        // Cover a submission already in flight when the user clicked Stop.
        stopped_session_ = step->session;
        deferred_.reset();
        paused_ = false;
    }
}

void EventSession::end(std::string_view session) {
    // A previous job's end can be queued behind the first step of a new job.
    // Keep the last event and its selection available for inspection.
    if (step_ && step_->session == session &&
        (step_->status() == StepStatus::Next || step_->failedWhileAttached() ||
         (step_->monitor && !busy()))) {
        paused_ = false;
        deferred_.reset();
        step_.reset();
        installed_ = false;
        stopped_session_.reset();
    }
}

void EventSession::disconnect(std::string message) {
    if (step_) {
        step_->cancel();
        paused_ = false;
        deferred_.reset();
        step_.reset();
    }
    installed_ = false;
    stopped_session_.reset();
    connection_error_ = std::move(message);
}

bool EventSession::begin(std::shared_ptr<EventStep> step) {
    // Decode can finish before the mailbox is drained. Keep Stop available
    // whenever the failed attempt still belongs to an active session.
    if (!step || step == step_ ||
        (step->status() != StepStatus::Loading && !step->failedWhileAttached())) {
        return false;
    }
    if (stopped_session_ == step->session) {
        if (!step->stop()) {
            step->stopAfterFailure();
        }
        return false;
    }
    if (busy()) {
        step->fail("Another event is pending");
        return false;
    }
    request();
    stopped_session_.reset();
    connection_error_.clear();
    if (!step->monitor || !continues(step)) {
        paused_ = false;
    }
    deferred_.reset();
    step_ = std::move(step);
    installed_ = false;
    return true;
}

bool EventSession::show(commands::ShowEvent event, const EventDisplayOptions &options,
                        const Upload &upload) {
    auto &[step, source, data, prepared_options] = event;
    if (!step || step != step_ || installed_ || step->status() != StepStatus::Loading) {
        return false;
    }
    if (step->monitor && paused_ && view.current.source.valid()) {
        // Pause can land after /advance but before the next delivery.
        // Pin the inspected event and retain at most this one pending step.
        deferred_ = std::move(event);
        return false;
    }
    if (source.events.size() != 1) {
        step->fail("A live step requires exactly one event");
        return false;
    }
    try {
        if (data.source.valid() && options == prepared_options) {
            view.applyStyles(data);
        } else {
            data = view.prepare(source, 0, options);
        }
        if (step->status() != StepStatus::Loading) {
            return false;
        }
        upload(data);
        source.live = true;
        install(std::move(source), 0, std::move(data), step->monitor);
        installed_ = true;
        return true;
    } catch (const std::exception &error) {
        step->fail(error.what());
        return false;
    }
}

void EventSession::pause(bool paused) {
    if (!step_ || !step_->monitor) {
        return;
    }
    paused_ = paused;
    if (!paused && step_->status() == StepStatus::Presented) {
        step_->next();
    }
}

std::optional<commands::ShowEvent> EventSession::resumePending() {
    if (paused_) {
        return std::nullopt;
    }
    return std::exchange(deferred_, std::nullopt);
}

void EventSession::presented() {
    if (installed_) {
        if (step_->presented() && step_->monitor && !paused_) {
            step_->next();
        }
        installed_ = false;
    }
}

} // namespace nodehammer::viewer
