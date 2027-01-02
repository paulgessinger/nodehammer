#include <viewer/event_load_job.hpp>
#include <viewer/native_job.hpp>

#include <utility>

namespace nodehammer::viewer {
namespace {

EventLoadResult load(EventLoadRequest job) {
    EventLoadResult result;
    result.request = job.request;
    result.options = std::move(job.options);
    try {
        if (const auto *path = std::get_if<std::filesystem::path>(&job.input)) {
            job.input = openEventPath(*path, job.format, job.energy_scale, &result.undecided_json);
        }
        auto decoded = std::move(job.decoded);
        auto opened = std::move(job).open(&result.undecided_json);
        result.source = std::move(opened.source);
        result.index = opened.index;
        const auto scene = decoded.valid() ? std::move(decoded) : result.source.read(result.index);
        result.data = prepareEvent(scene, result.options);
    } catch (...) {
        result.error = std::current_exception();
    }
    return result;
}

} // namespace

struct EventLoadJob::Impl {
    NativeJob<EventLoadResult> worker;
    std::optional<std::uint32_t> active;
    std::optional<EventLoadRequest> waiting;
    bool cancelled{};
};

EventLoadJob::EventLoadJob() : impl_(std::make_unique<Impl>()) {}
EventLoadJob::~EventLoadJob() = default;

bool EventLoadJob::needsWorkerSeek(const EventSource &source) const {
    return source.recording != nullptr;
}

bool EventLoadJob::busy() const { return impl_->active.has_value(); }
bool EventLoadJob::pending() const { return busy() && (!impl_->cancelled || impl_->waiting); }

std::optional<OpenedEvent> EventLoadJob::start(EventLoadRequest job) {
    // Neither the queued request nor the worker can borrow the caller's buffer.
    if (const auto *bytes = std::get_if<std::string_view>(&job.input)) {
        job.input = std::string{*bytes};
    }
    if (busy()) {
        impl_->waiting = std::move(job);
        return std::nullopt;
    }
    impl_->active = job.request;
    impl_->cancelled = false;
    impl_->worker.start([job = std::move(job)]() mutable { return load(std::move(job)); });
    return std::nullopt;
}

void EventLoadJob::cancel() {
    impl_->waiting.reset();
    impl_->cancelled = true;
}

std::optional<EventLoadResult> EventLoadJob::poll() {
    if (!impl_->active || !impl_->worker.poll()) {
        return std::nullopt;
    }
    EventLoadResult result;
    try {
        result = impl_->worker.take();
    } catch (...) {
        result.request = *impl_->active;
        result.error = std::current_exception();
    }
    impl_->active.reset();
    if (impl_->waiting) {
        auto next = std::move(*impl_->waiting);
        impl_->waiting.reset();
        start(std::move(next));
        return std::nullopt;
    }
    if (impl_->cancelled) {
        return std::nullopt;
    }
    return result;
}

std::optional<EventLoadResult> EventLoadJob::wait() {
    while (busy()) {
        impl_->worker.wait();
        if (auto result = poll()) {
            return result;
        }
    }
    return std::nullopt;
}

} // namespace nodehammer::viewer
