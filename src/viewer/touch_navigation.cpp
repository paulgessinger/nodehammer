#include <viewer/touch_navigation.hpp>

#include <glm/geometric.hpp>

#include <algorithm>

namespace nodehammer::viewer {
namespace {
using namespace std::chrono_literals;
constexpr float kDragThreshold = 8.f;
constexpr float kDoubleTapRadius = 24.f;
constexpr auto kTapDuration = 450ms;
constexpr auto kDoubleTapInterval = 350ms;
} // namespace

void TouchNavigation::rebase(std::span<const glm::vec2> active) {
    count_ = active.size();
    dragging_ = false;
    if (count_ == 1) {
        anchor_ = active.front();
    } else if (count_ == 2) {
        anchor_ = (active.front() + active.back()) * 0.5f;
        separation_ = glm::distance(active.front(), active.back());
    }
}

void TouchNavigation::begin(std::span<const glm::vec2> active, Clock::time_point now) {
    if (count_ == 0 && active.size() == 1) {
        tap_start_ = now;
    } else {
        tap_start_.reset();
    }
    rebase(active);
}

TouchMotion TouchNavigation::move(std::span<const glm::vec2> active) {
    TouchMotion motion;
    if (count_ == 0) {
        return motion;
    }
    if (count_ != active.size()) {
        tap_start_.reset();
        rebase(active);
    } else if (count_ == 1) {
        // Keep the original anchor through small jitters. After a drag starts,
        // even a return to the press point can no longer produce a tap.
        if (dragging_ || glm::distance(active.front(), anchor_) >= kDragThreshold) {
            dragging_ = true;
            motion.orbit = active.front() - anchor_;
            anchor_ = active.front();
        }
    } else if (count_ == 2) {
        const auto center = anchor_;
        const float distance = separation_;
        rebase(active);
        motion.pan = anchor_ - center;
        if (distance >= 1.f && separation_ >= 1.f) {
            motion.zoom = std::clamp(distance / separation_, 0.05f, 20.f);
        }
    }
    return motion;
}

std::optional<TouchTap> TouchNavigation::end(std::span<const glm::vec2> remaining,
                                             glm::vec2 released, Clock::time_point now) {
    if (count_ == 0) {
        return std::nullopt;
    }
    if (!remaining.empty() || !tap_start_ || dragging_ || now - *tap_start_ > kTapDuration ||
        glm::distance(released, anchor_) >= kDragThreshold) {
        cancel();
        rebase(remaining);
        return std::nullopt;
    }
    const bool twice = previous_tap_ && now - previous_tap_->time <= kDoubleTapInterval &&
                       glm::distance(released, previous_tap_->position) <= kDoubleTapRadius;
    cancel();
    if (!twice) {
        previous_tap_ = PreviousTap{released, now};
    }
    return TouchTap{released, twice};
}

} // namespace nodehammer::viewer
