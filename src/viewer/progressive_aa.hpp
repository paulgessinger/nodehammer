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
        bool cut_preview{};

        bool operator==(const View &) const = default;
    };

    struct Frame {
        bool render_scene{};
        bool use_history{};
        int sample{}; // 1..N blends a fresh sample, 0 leaves history untouched
    };

    [[nodiscard]] Frame update(const View &view, double now, bool busy, bool scene_resized,
                               bool motion_preview = false) {
        const bool changed = !initialized_ || view != previous_;
        if (busy || changed) {
            last_change_ = now;
        }
        if (changed) {
            previous_ = view;
            initialized_ = true;
        }
        // Restoring the render scale, full tubes or AO needs a new scene
        // sample. The camera has already waited out the settle delay.
        const bool reset = busy || changed || scene_resized || motion_preview != motion_preview_;
        motion_preview_ = motion_preview;
        if (reset) {
            samples_ = 0;
        }
        const auto &q = view.quality;
        // Keep the first unjittered preview until the cut arrives. Refining a
        // temporary view competes with the cooperative build for frame time.
        if (view.cut_preview) {
            pending_ = false;
            return {.render_scene = reset || !q.pause_when_static};
        }
        const int goal =
            std::clamp(q.progressive_aa_samples, 1, RenderQualitySettings::kMaxProgressiveSamples);
        const bool enabled = view.allow_aa && q.debug_view == DebugView::Off && goal > 1;
        const double quiet = now - last_change_;
        if (!enabled || motion_preview || quiet < DynamicRenderScale::kSettleDelaySeconds) {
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

    /// A motion preview needs a settled redraw even with progressive AA off.
    [[nodiscard]] bool motionPreview() const { return motion_preview_; }

    /// Visit a centered run of the R2 sequence in opposite pairs. Odd counts
    /// start at the center (0, -1, +1, ...), even counts straddle it (+1/2,
    /// -1/2, +3/2, -3/2, ...). Every completed pair restores zero mean.
    /// Ranking each axis preserves that symmetry and fills every stratum.
    [[nodiscard]] static glm::vec2 offsetPixels(int sample, int count) {
        const auto point = [count](int i) {
            const float radius =
                count % 2 ? static_cast<float>(i / 2) : static_cast<float>((i - 1) / 2) + 0.5f;
            const float t = i % 2 ? radius : -radius;
            // Use the short (negative) R2 step to start near the pixel center.
            return glm::fract(glm::vec2{0.5f} + t * glm::vec2{0.245122334f, 0.430159709f});
        };
        const auto p = point(sample);
        glm::vec2 rank{0.f};
        for (int i = 1; i <= count; ++i) {
            rank += glm::vec2(glm::lessThan(point(i), p));
        }
        return (rank - 0.5f * static_cast<float>(count - 1)) / static_cast<float>(count);
    }

    /// Span one scene pixel when upscaling, one output pixel otherwise.
    /// Use the actual target dimensions since each axis rounds separately.
    [[nodiscard]] static glm::vec2 offsetNdc(int sample, int count, glm::uvec2 scene_size,
                                             glm::uvec2 output_size) {
        if (sample == 0) {
            return {};
        }
        return 2.f * offsetPixels(sample, count) / glm::vec2(glm::min(scene_size, output_size));
    }

  private:
    View previous_{};
    bool motion_preview_{};
    bool initialized_{};
    bool pending_{};
    int samples_{};
    double last_change_{};
};

} // namespace nodehammer::viewer
