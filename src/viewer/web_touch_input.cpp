#include "web_touch_input.hpp"

#include <imgui.h>
#include <imgui_internal.h>
#include <sokol_app.h>

#include <array>
#include <cfloat>
#include <cmath>
#include <utility>

namespace nodehammer::viewer {
namespace {
void pointer(glm::vec2 position) {
    auto &io = ImGui::GetIO();
    io.AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);
    io.AddMousePosEvent(position.x, position.y);
}

void button(glm::vec2 position, bool pressed) {
    pointer(position);
    ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, pressed);
    if (!pressed) {
        // Unlike a mouse, a lifted finger cannot hover.
        pointer({-FLT_MAX, -FLT_MAX});
    }
}
} // namespace

void WebTouchInput::cancel() {
    if (owner_ == Owner::Widget) {
        // Release outside buttons. ImGui can process the move a frame before
        // the release, so preserve x to avoid snapping a cut slider to zero.
        button({last_x_, -1000.f}, false);
    }
    *this = {};
}

TouchMotion WebTouchInput::takeMotion() { return std::exchange(motion_, {}); }

std::optional<TouchTap> WebTouchInput::takeTap() { return std::exchange(tap_, {}); }

bool WebTouchInput::handle(const sapp_event &event, bool compact) {
    const bool begin = event.type == SAPP_EVENTTYPE_TOUCHES_BEGAN;
    const bool end = event.type == SAPP_EVENTTYPE_TOUCHES_ENDED;
    if (event.type == SAPP_EVENTTYPE_TOUCHES_CANCELLED) {
        cancel();
        return true;
    }
    if (!begin && !end && event.type != SAPP_EVENTTYPE_TOUCHES_MOVED) {
        if (event.type == SAPP_EVENTTYPE_UNFOCUSED || event.type == SAPP_EVENTTYPE_SUSPENDED ||
            event.type == SAPP_EVENTTYPE_RESIZED) {
            cancel();
        }
        return false;
    }

    // Emscripten includes changedTouches in the end event. Pass only the
    // remaining contacts to the recognizer, in ImGui's logical pixels.
    std::array<glm::vec2, SAPP_MAX_TOUCHPOINTS> positions;
    std::size_t count = 0;
    glm::vec2 released{};
    for (const auto &point :
         std::span{event.touches}.first(static_cast<std::size_t>(event.num_touches))) {
        const auto pos = glm::vec2{point.pos_x, point.pos_y} / sapp_dpi_scale();
        if (end && point.changed) {
            released = pos;
        } else {
            positions.at(count++) = pos;
        }
    }
    const auto active = std::span{positions}.first(count);
    if (begin && owner_ == Owner::None && !active.empty()) {
        // WantCaptureMouse refers to the previous pointer location. Hit-test
        // the first finger against the actual windows, including dock holes.
        start_ = active.front();
        ImGuiWindow *window = nullptr;
        ImGui::FindHoveredWindowEx({start_.x, start_.y}, true, &window, nullptr);
        if (!window && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup)) {
            owner_ = Owner::Scene;
        } else {
            navigation_.cancel();
            // Wait for a direction before pressing a scrollable sheet control.
            // A vertical swipe starting on a slider must not change its value.
            if (count > 1) {
                owner_ = Owner::Ignored;
            } else if (compact && window && window->ScrollMax.y > 0.f &&
                       window->InnerRect.Contains({start_.x, start_.y})) {
                owner_ = Owner::PendingScroll;
                initial_scroll_ = window->Scroll.y;
                scroll_window_ = window->ID;
            } else {
                owner_ = Owner::Widget;
                last_x_ = start_.x;
                button(start_, true);
            }
            return true;
        }
    }
    if (owner_ == Owner::Scene) {
        if (begin) {
            navigation_.begin(active);
        } else if (end) {
            tap_ = navigation_.end(active, released);
        } else {
            const auto motion = navigation_.move(active);
            motion_.orbit += motion.orbit;
            motion_.pan += motion.pan;
            motion_.zoom *= motion.zoom;
        }
    } else if (owner_ != Owner::None && owner_ != Owner::Ignored) {
        if (event.num_touches > 1) {
            cancel();
            owner_ = Owner::Ignored;
            return true;
        }
        const auto pos = active.empty() ? released : active.front();
        const auto delta = pos - start_;
        if (owner_ == Owner::PendingScroll) {
            if (std::abs(delta.y) >= 8.f && std::abs(delta.y) > std::abs(delta.x)) {
                owner_ = Owner::Scroll;
            } else if (std::abs(delta.x) >= 8.f || end) {
                owner_ = Owner::Widget;
                button(start_, true);
            }
        }
        if (owner_ == Owner::Scroll) {
            if (auto *window = ImGui::FindWindowByID(scroll_window_)) {
                ImGui::SetScrollY(window, initial_scroll_ - delta.y);
            }
        } else if (owner_ == Owner::Widget) {
            last_x_ = pos.x;
            if (end) {
                button(pos, false);
            } else {
                pointer(pos);
            }
        }
    }
    if (end && active.empty()) {
        owner_ = Owner::None;
    }
    return true;
}

} // namespace nodehammer::viewer
