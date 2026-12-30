#include <viewer/event_load_job.hpp>
#include <viewer/project_recording.hpp>

#include <utility>

namespace nodehammer::viewer {
namespace {

EventLoadResult load(EventLoadRequest job) {
    EventLoadResult result;
    result.request = job.request;
    result.options = std::move(job.options);
    try {
        if (const auto *path = std::get_if<std::filesystem::path>(&job.input)) {
            result.source =
                openEventPath(*path, job.format, job.energy_scale, &result.undecided_json);
        } else if (const auto *bytes = std::get_if<std::string>(&job.input)) {
            result.source =
                loadEvents(*bytes, job.format, job.energy_scale, &result.undecided_json);
        } else if (auto *member = std::get_if<ByteBuffer>(&job.input)) {
            result.source.recording =
                std::make_shared<EventRecording>(projectRecording(std::move(*member)));
        } else {
            result.source = std::get<EventSource>(std::move(job.input));
        }
        if (!job.project_key.empty()) {
            result.source.project_key = std::move(job.project_key);
        }
        result.index = result.source.find(job.key, job.index);
        const auto scene =
            job.decoded.valid() ? std::move(job.decoded) : result.source.read(result.index);
        result.data = prepareEvent(scene, result.options);
    } catch (...) {
        result.error = std::current_exception();
    }
    return result;
}

} // namespace

void EventLoadJob::start(EventLoadRequest job) {
    if (busy()) {
        waiting_ = std::move(job);
        return;
    }
    active_ = job.request;
    cancelled_ = false;
    worker_.start([job = std::move(job)]() mutable { return load(std::move(job)); });
}

void EventLoadJob::cancel() {
    waiting_.reset();
    cancelled_ = true;
}

std::optional<EventLoadResult> EventLoadJob::poll() {
    if (!active_ || !worker_.poll()) {
        return std::nullopt;
    }
    EventLoadResult result;
    try {
        result = worker_.take();
    } catch (...) {
        result.request = *active_;
        result.error = std::current_exception();
    }
    active_.reset();
    if (waiting_) {
        auto next = std::move(*waiting_);
        waiting_.reset();
        start(std::move(next));
        return std::nullopt;
    }
    if (cancelled_) {
        return std::nullopt;
    }
    return result;
}

std::optional<EventLoadResult> EventLoadJob::wait() {
    while (busy()) {
        worker_.wait();
        if (auto result = poll()) {
            return result;
        }
    }
    return std::nullopt;
}

} // namespace nodehammer::viewer
