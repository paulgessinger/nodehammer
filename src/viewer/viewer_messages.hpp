#pragma once

#include <viewer/camera.hpp>
#include <viewer/event_source.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <variant>

namespace nodehammer::viewer {

class EventStep;

namespace commands {
struct SetCamera {
    static constexpr std::string_view name = "SetCamera";
    Camera pose;
    bool animate{false};
};
struct GetCamera {
    static constexpr std::string_view name = "GetCamera";
    std::uint64_t request_id{0};
};
// In-process only. The shared step carries acknowledgements back to the
// producer, independently of camera messages and detector readiness.
struct BeginEvent {
    std::shared_ptr<EventStep> step;
};
struct ShowEvent {
    std::shared_ptr<EventStep> step;
    EventSource source;
    EventRenderData data{};
    EventDisplayOptions options{};
};
struct EndEvents {
    std::string session;
};
struct EventDisconnected {
    std::string message;
};
using Command =
    std::variant<SetCamera, GetCamera, BeginEvent, ShowEvent, EndEvents, EventDisconnected>;

} // namespace commands

namespace events {
struct ScenePresented {
    static constexpr std::string_view name = "ScenePresented";
    Camera camera;
};
struct CameraChanged {
    static constexpr std::string_view name = "CameraChanged";
    Camera camera;
};
struct CameraResponse {
    static constexpr std::string_view name = "CameraResponse";
    std::uint64_t request_id;
    Camera camera;
};
using Event = std::variant<ScenePresented, CameraChanged, CameraResponse>;

} // namespace events

} // namespace nodehammer::viewer
