#pragma once

#include <viewer/config.hpp>
#include <viewer/dynamic_render_scale.hpp>

#include <algorithm>
#include <cstdint>

namespace nodehammer::viewer {

/// Schedule at most one new sample per frame. Camera changes and active jobs
/// arrive through 'busy'. Compare the remaining inputs even when no widget
/// is held, e.g. a checkbox release or an asynchronous event upload.
class ProgressiveAa {
  public:
    struct View {
        RenderQualitySettings quality{};
        glm::uvec2 output_size{};
        std::uint64_t revision{}; // GPU uploads, event edits and lighting bakes
        CullOverride cull{};
        bool enable_pbr{};
        bool angle_cut{};
        bool shader_angle_cut{};
        bool boolean_cut{};
        float cut_start{};
        float cut_end{};
        bool cut_ready{};
        bool detector_ready{};
        bool allow_aa{};

        bool operator==(const View &) const = default;
    };

    struct Frame {
        bool render_scene{};
        bool use_history{};
        int sample{}; // 1..N blends a fresh sample, 0 leaves history untouched
    };

    [[nodiscard]] Frame update(const View &view, double now, bool busy, bool scene_resized) {
        const bool changed = !initialized_ || view != previous_;
        if (busy || changed) {
            last_change_ = now;
        }
        if (changed) {
            previous_ = view;
            initialized_ = true;
        }
        // A jump to the settled render scale also needs a fresh target,
        // but the camera has already waited out the settle delay.
        const bool reset = busy || changed || scene_resized;
        if (reset) {
            samples_ = 0;
        }
        const auto &q = view.quality;
        const int goal =
            std::clamp(q.progressive_aa_samples, 1, RenderQualitySettings::kMaxProgressiveSamples);
        const bool enabled = view.allow_aa && q.debug_view == DebugView::Off && goal > 1;
        const double quiet = now - last_change_;
        if (!enabled || quiet < DynamicRenderScale::kSettleDelaySeconds) {
            pending_ = enabled && !busy;
            // Preserve the original settle window for ordinary rendering.
            return {.render_scene = reset || !q.pause_when_static || (!enabled && quiet < 1.0)};
        }
        if (samples_ < goal) {
            ++samples_;
            pending_ = samples_ < goal;
            return {.render_scene = true, .use_history = true, .sample = samples_};
        }
        return {.use_history = true};
    }

    /// Keep the focused viewer awake until the last sample has been presented.
    [[nodiscard]] bool pending() const { return pending_; }

    /// Stratify each axis of the R2 low-discrepancy sequence by rank. Every
    /// sample count, including odd counts, covers the pixel with zero mean
    /// displacement. The rank search runs once per frame for at most 32 points.
    [[nodiscard]] static glm::vec2 offsetPixels(int sample, int count) {
        const auto point = [](int i) {
            return glm::fract(glm::vec2{0.5f} +
                              static_cast<float>(i) * glm::vec2{0.754877666f, 0.569840291f});
        };
        const auto p = point(sample);
        glm::vec2 rank{0.f};
        for (int i = 1; i <= count; ++i) {
            rank += glm::vec2(glm::lessThan(point(i), p));
        }
        return (rank + 0.5f) / static_cast<float>(count) - 0.5f;
    }

  private:
    View previous_{};
    bool initialized_{};
    bool pending_{};
    int samples_{};
    double last_change_{};
};

} // namespace nodehammer::viewer
