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
    return busy() || (step_ && !stopping() && step_->status() == StepStatus::Next);
}

std::uint32_t EventSession::request() { return ++request_; }

bool EventSession::current(std::uint32_t id) const { return id == request_ && !attached(); }

void EventSession::install(EventSource source, std::size_t index, EventRenderData data) {
    view.source = std::move(source);
    view.index = index;
    view.current = std::move(data);
    view.fields.clear();
    view.visible_outlines = 0;
    view.outline_note.clear();
    ++request_;
}

bool EventSession::open(std::uint32_t id, EventSource source, std::size_t index,
                        const EventDisplayOptions &options, const Upload &upload) {
    if (!current(id)) {
        return false;
    }
    auto data = view.prepare(source, index, options);
    upload(data);
    install(std::move(source), index, std::move(data));
    step_.reset();
    installed_ = false;
    return true;
}

void EventSession::select(std::size_t index, const EventDisplayOptions &options,
                          const Upload &upload) {
    auto data = view.prepare(index, options);
    upload(data);
    view.current = std::move(data);
    view.index = index;
    view.fields.clear();
    ++request_;
}

void EventSession::clear() {
    if (step_) {
        if (!step_->cancel()) {
            stop(step_);
        }
    }
    step_.reset();
    clearView();
}

void EventSession::clearView() {
    installed_ = false;
    view = {};
    ++request_;
}

void EventSession::stop(const std::shared_ptr<EventStep> &step) {
    if (step && step == step_ && (step->stop() || step->stopAfterNext())) {
        // Cover a submission already in flight when the user clicked Stop.
        stopped_session_ = step->session;
    }
}

void EventSession::end(std::string_view session) {
    // A previous job's end can be queued behind the first step of a new job.
    // Keep the last event and its selection available for inspection.
    if (step_ && step_->session == session && step_->status() == StepStatus::Next) {
        step_.reset();
        installed_ = false;
        stopped_session_.reset();
    }
}

void EventSession::disconnect(std::string message) {
    if (step_) {
        step_->cancel();
        step_.reset();
    }
    installed_ = false;
    stopped_session_.reset();
    connection_error_ = std::move(message);
}

bool EventSession::begin(std::shared_ptr<EventStep> step) {
    if (!step || step->status() != StepStatus::Loading || step == step_) {
        return false;
    }
    if (stopped_session_ == step->session) {
        step->stop();
        return false;
    }
    if (busy()) {
        step->fail("Another event is pending");
        return false;
    }
    ++request_;
    stopped_session_.reset();
    connection_error_.clear();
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
        install(std::move(source), 0, std::move(data));
        installed_ = true;
        return true;
    } catch (const std::exception &error) {
        step->fail(error.what());
        return false;
    }
}

void EventSession::presented() {
    if (installed_) {
        step_->presented();
        installed_ = false;
    }
}

} // namespace nodehammer::viewer
