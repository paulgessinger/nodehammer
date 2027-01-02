#include <viewer/event_load_job.hpp>
#include <viewer/project_recording.hpp>

#include <stdexcept>
#include <utility>

namespace nodehammer::viewer {

OpenedEvent EventLoadRequest::open(std::string *undecided_json) && {
    EventSource source;
    if (auto *member = std::get_if<ByteBuffer>(&input)) {
        source.recording = std::make_shared<EventRecording>(projectRecording(std::move(*member)));
    } else if (auto *retained = std::get_if<EventSource>(&input)) {
        source = std::move(*retained);
    } else if (const auto *owned = std::get_if<std::string>(&input)) {
        source = loadEvents(*owned, format, energy_scale, undecided_json);
    } else if (const auto *bytes = std::get_if<std::string_view>(&input)) {
        source = loadEvents(*bytes, format, energy_scale, undecided_json);
    } else {
        throw std::logic_error("Disk paths must be opened by the native event worker");
    }
    if (!project_key.empty()) {
        source.project_key = std::move(project_key);
    }
    const auto ordinal = source.find(key, index);
    return {std::move(source), ordinal};
}

} // namespace nodehammer::viewer
