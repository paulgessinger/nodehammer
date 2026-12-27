#pragma once

#include <viewer/touch_navigation.hpp>

struct sapp_event;

namespace nodehammer::viewer {

/// Own each touch sequence until the last finger lifts. The generic ImGui
/// backend turns finger zero into a mouse drag, including during pinches.
class WebTouchInput {
  public:
    bool handle(const sapp_event &event, bool compact);
    [[nodiscard]] bool navigating() const {
        return owner_ == Owner::Scene || tap_ || motion_.orbit != glm::vec2{} ||
               motion_.pan != glm::vec2{} || motion_.zoom != 1.f;
    }
    TouchMotion takeMotion();
    std::optional<TouchTap> takeTap();
    void cancel();

  private:
    enum class Owner { None, Scene, Widget, PendingScroll, Scroll, Ignored };
    Owner owner_{};
    TouchNavigation navigation_;
    TouchMotion motion_;
    std::optional<TouchTap> tap_;
    glm::vec2 start_{};
    float last_x_{};
    unsigned int scroll_window_{};
    float initial_scroll_{};
};

} // namespace nodehammer::viewer
