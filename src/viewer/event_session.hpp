#pragma once

#include <viewer/event_animation.hpp>
#include <viewer/event_source.hpp>
#include <viewer/event_step.hpp>
#include <viewer/viewer_messages.hpp>

#include <cstdint>
#include <functional>
#include <memory>

namespace nodehammer::viewer {

/// Viewer-thread state shared by file navigation and live debugging.
/// The upload callback must preserve the resident buffers on failure.
class EventSession {
  public:
    using Upload = std::function<void(const EventRenderData &)>;

    EventView view;
    EventAnimation animation;

    EventSession() = default;
    EventSession(const EventSession &) = delete;
    EventSession &operator=(const EventSession &) = delete;
    ~EventSession();

    /// Starting a new file request, seeking or detaching invalidates late file reads.
    std::uint32_t request(std::optional<std::size_t> seek = {});
    /// Only a local or published multi-event source can drive timed seeks.
    [[nodiscard]] bool canCycle() const;
    std::optional<std::size_t> cycleTarget(double now);
    [[nodiscard]] bool current(std::uint32_t id) const;
    /// A native worker may supply the already prepared selection. Presentation
    /// styles are always taken from the view at installation time.
    bool open(std::uint32_t id, EventSource source, std::size_t index,
              const EventDisplayOptions &options, const Upload &upload,
              EventRenderData prepared = {});
    void select(std::size_t index, const EventDisplayOptions &options, const Upload &upload);
    /// Change display geometry without a seek, a new step or a selection reset.
    void rebuild(const EventDisplayOptions &options, const Upload &upload);
    void clear();
    void clearView();
    /// The displayed file expired with its project. Retire a seek on that file,
    /// but leave the request for a newer, independent overlay intact.
    void expireFile();

    /// Commands carry the exact step handle across decode, upload and presentation.
    /// No run number or event key is assumed to be unique.
    [[nodiscard]] bool continues(const std::shared_ptr<EventStep> &step) const {
        return step_ && step && step_->session == step->session;
    }
    bool begin(std::shared_ptr<EventStep> step);
    bool show(commands::ShowEvent event, const EventDisplayOptions &options, const Upload &upload);
    void stop(const std::shared_ptr<EventStep> &step);
    void end(std::string_view session);
    void disconnect(std::string message);
    [[nodiscard]] const std::string &connectionError() const { return connection_error_; }
    [[nodiscard]] bool stopping() const { return stopped_session_.has_value(); }
    [[nodiscard]] const std::shared_ptr<EventStep> &step() const { return step_; }
    [[nodiscard]] bool busy() const;
    [[nodiscard]] bool attached() const;
    void presented();
    void pause(bool paused);
    [[nodiscard]] bool paused() const { return paused_; }
    std::optional<commands::ShowEvent> resumePending();

  private:
    std::uint32_t request_{};
    std::shared_ptr<EventStep> step_;
    std::optional<std::string> stopped_session_;
    std::string connection_error_;
    bool installed_{};
    bool paused_{};
    std::optional<commands::ShowEvent> deferred_;

    void install(EventSource source, std::size_t index, EventRenderData data, bool monitor = false);
};

} // namespace nodehammer::viewer
