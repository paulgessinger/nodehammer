#include <viewer/event_load_job.hpp>

#include <utility>

namespace nodehammer::viewer {

// Browser file and range requests deliver their bytes through the existing
// callbacks. Local reads complete during the callback, with no worker to drain.
struct EventLoadJob::Impl {};
EventLoadJob::EventLoadJob() = default;
EventLoadJob::~EventLoadJob() = default;

std::optional<OpenedEvent> EventLoadJob::start(EventLoadRequest job) {
    return std::move(job).open();
}

bool EventLoadJob::needsWorkerSeek(const EventSource &) const { return false; }
bool EventLoadJob::busy() const { return false; }
bool EventLoadJob::pending() const { return false; }
void EventLoadJob::cancel() {}
std::optional<EventLoadResult> EventLoadJob::poll() { return std::nullopt; }
std::optional<EventLoadResult> EventLoadJob::wait() { return std::nullopt; }

} // namespace nodehammer::viewer
