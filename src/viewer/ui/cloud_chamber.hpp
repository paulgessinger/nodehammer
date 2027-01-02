#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <random>
#include <span>
#include <vector>

namespace nodehammer::viewer::ui {

/// The Explore and Present background, in viewport-local logical pixels. Construction produces
/// a still frame, so reduced motion needs no timer or special drawing code.
class CloudChamber {
  public:
    enum class Kind { Alpha, Beta, Gamma };
    struct Droplet {
        float x, y, radius, opacity;
        std::uint8_t color; // 0 pale blue, 1 mint, 2 amber
    };

    CloudChamber(float width, float height);
    void advance(float dt_seconds);
    Kind click(float x, float y);
    [[nodiscard]] bool matches(float width, float height) const {
        return width_ == width && height_ == height;
    }
    [[nodiscard]] std::span<const Droplet> droplets() const { return visible_; }

  private:
    struct Track {
        float x, y, angle, curvature, speed, remaining;
        std::uint8_t color{};
        float width{1.f};
        float kick{}, next_kick{};
        float scatter{}, delay{};
        bool clicked{};
    };
    struct Mist {
        float x, y, vx, vy, radius;
        std::uint32_t born;
        std::uint8_t color;
        bool clicked;
    };

    float random(float low, float high);
    void spawn();
    void tick();
    void project();

    float width_, height_, interval_;
    float spawn_in_{}, pending_ticks_{};
    std::uint32_t tick_{};
    std::minstd_rand rng_;
    std::array<Kind, 3> kinds_{Kind::Alpha, Kind::Beta, Kind::Gamma};
    std::size_t next_kind_{};
    std::vector<Track> tracks_;
    std::vector<Mist> mist_;
    std::vector<Droplet> visible_;
};

} // namespace nodehammer::viewer::ui
