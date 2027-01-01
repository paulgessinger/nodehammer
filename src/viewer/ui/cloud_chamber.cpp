#include "cloud_chamber.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <numbers>
#include <utility>

namespace nodehammer::viewer::ui {
namespace {

constexpr float turn = 2.f * std::numbers::pi_v<float>;
constexpr unsigned fps = 30, lifetime = 6 * fps;
constexpr std::size_t max_tracks = 400, ambient_limit = 9000, total_limit = 11000;

} // namespace

CloudChamber::CloudChamber(float width, float height)
    : width_(std::max(1.f, width)), height_(std::max(1.f, height)),
      rng_(static_cast<std::minstd_rand::result_type>(
          std::chrono::steady_clock::now().time_since_epoch().count())) {
    // 3x occupancy at 1.2 megapixels. Sublinear scaling keeps phones populated.
    const float area = std::min(16.f, width_ * height_ / 1.2e6f);
    interval_ = 1.f / (3.f * std::pow(area, .6f));
    tracks_.reserve(max_tracks);
    mist_.reserve(total_limit);
    visible_.reserve(total_limit);
    // Only evolve tracks here. Droplet drift and evaporation are evaluated
    // analytically once, even though the first frame has six seconds of history.
    for (unsigned i = 0; i < lifetime; ++i) {
        tick();
    }
    project();
}

float CloudChamber::random(float low, float high) {
    return std::uniform_real_distribution<float>(low, high)(rng_);
}

void CloudChamber::spawn() {
    const float x = random(0, width_), y = random(0, height_), a = random(0, turn);
    const float sign = random(0, 1) < .5f ? -1.f : 1.f;
    const float u = random(0, 1);
    if (u < .22f) {
        // Wide incoming arcs shed one or two tighter curls along the way.
        const float d = std::min(std::hypot(width_, height_) * .5f, 760.f) * .9f;
        const float from = a + random(-.55f, .55f);
        Track arc{width_ * .5f - d * std::cos(from),
                  height_ * .5f - d * std::sin(from),
                  a,
                  sign * random(.0009f, .0022f),
                  random(300, 380),
                  5,
                  0,
                  1.15f};
        if (random(0, 1) < .35f) {
            arc.kick = random(.7f, 1.7f);
            arc.next_kick = random(2, 3.2f) - arc.kick;
        } else {
            arc.kick = random(.8f, 2.6f);
        }
        tracks_.push_back(arc);
    } else if (u < .5f) {
        tracks_.push_back({x, y, a, sign * random(-.3f, .7f) * .0022f, random(230, 400), 3.4f});
    } else if (u < .8f) {
        const float r = random(0, 1);
        tracks_.push_back(
            {x, y, a, sign * (.007f + r * r * .034f), random(90, 150), random(2.2f, 4.2f), 1});
    } else if (u < .91f) {
        const float k = random(.006f, .022f), speed = random(100, 160);
        tracks_.push_back({x, y, a, k, speed, 2.8f, 1});
        tracks_.push_back({x, y, a + .12f, -k * random(.7f, 1.3f), speed, 2.8f, 1});
    } else {
        tracks_.push_back({x, y, a, 0, 120, random(.3f, .6f), 0, 1.7f});
    }
}

CloudChamber::Kind CloudChamber::click(float x, float y) {
    if (next_kind_ == 0) {
        std::shuffle(kinds_.begin(), kinds_.end(), rng_);
    }
    const Kind kind = kinds_[next_kind_];
    next_kind_ = (next_kind_ + 1) % kinds_.size();
    if (tracks_.size() + 2 > max_tracks) {
        return kind;
    }
    for (int i = 0; i < 7 && mist_.size() < total_limit; ++i) {
        mist_.push_back({x + random(-3, 3), y + random(-3, 3), random(-7, 7), random(-7, 7),
                         random(.8f, 1.8f), tick_, 0, true});
    }
    const float a = random(0, turn);
    const auto first = tracks_.size();
    float delay = 0.f;
    if (kind == Kind::Alpha) {
        tracks_.push_back({x, y, a, 0, 130, random(.75f, 1), 2, 2.1f});
    } else if (kind == Kind::Beta) {
        tracks_.push_back({x, y, a, random(-.003f, .003f), 210, random(2.6f, 3.6f), 1, .9f});
        tracks_.back().scatter = .34f;
    } else {
        // A gamma leaves no trail. Aim its delayed conversion into the viewport.
        delay = random(.3f, .55f);
        const float dx = width_ * random(.1f, .9f) - x, dy = height_ * random(.1f, .9f) - y;
        const float scale = std::min(1.f, 420.f * delay / std::max(1.f, std::hypot(dx, dy)));
        x += scale * dx;
        y += scale * dy;
        const float direction = std::atan2(dy, dx), k = random(.008f, .02f);
        if (random(0, 1) < .65f) {
            tracks_.push_back({x, y, direction + .1f, k, 135, 3, 1});
            tracks_.push_back({x, y, direction - .1f, -k * random(.75f, 1.25f), 135, 3, 1});
        } else {
            tracks_.push_back({x, y, direction + random(-.5f, .5f), k * .7f, 160, 2.6f, 1});
            tracks_.back().scatter = .2f;
        }
    }
    for (auto &track : std::span{tracks_}.subspan(first)) {
        track.clicked = true;
        track.delay = delay;
    }
    return kind;
}

void CloudChamber::tick() {
    constexpr float dt = 1.f / fps;
    ++tick_;
    spawn_in_ -= dt;
    while (spawn_in_ < 0.f) {
        if (tracks_.size() + 2 <= max_tracks) {
            spawn();
        }
        spawn_in_ += random(.3f, 1.f) * interval_;
    }
    // Process secondaries on the next tick, even when the parent expires.
    const auto count = tracks_.size();
    for (std::size_t i = 0; i < count; ++i) {
        auto &t = tracks_[i];
        if (t.delay > 0.f) {
            t.delay -= dt;
            continue;
        }
        t.remaining -= dt;
        const int steps = static_cast<int>(std::ceil(t.speed * dt / 4.5f));
        const float step = t.speed * dt / static_cast<float>(steps);
        for (int j = 0; j < steps; ++j) {
            t.x += step * std::cos(t.angle);
            t.y += step * std::sin(t.angle);
            t.angle += t.curvature * step;
            if (t.scatter > 0.f) {
                t.angle += t.scatter * random(-.5f, .5f);
            }
            if (t.color == 1) {
                t.curvature *= 1.007f;
            }
            if (mist_.size() < (t.clicked ? total_limit : ambient_limit)) {
                mist_.push_back({t.x + t.width * random(-1.5f, 1.5f),
                                 t.y + t.width * random(-1.5f, 1.5f), random(-1.5f, 1.5f),
                                 random(-.3f, 2.7f), t.width * random(.7f, 1.8f), tick_, t.color,
                                 t.clicked});
            }
        }
        if (t.kick > 0.f) {
            t.kick -= dt;
            if (t.kick <= 0.f && tracks_.size() < max_tracks) {
                t.kick = std::exchange(t.next_kick, 0.f);
                const float sign = random(0, 1) < .5f ? -1.f : 1.f;
                tracks_.push_back({t.x, t.y, t.angle + sign * random(.25f, .75f),
                                   sign * random(.008f, .022f), random(120, 170),
                                   random(2.6f, 3.6f), 1, .9f});
            }
        }
    }
    std::erase_if(tracks_, [&](const Track &t) {
        const bool outside = t.x < -60 || t.y < -60 || t.x > width_ + 60 || t.y > height_ + 60;
        return t.remaining <= 0 || (outside && t.remaining < 3.5f);
    });
}

void CloudChamber::project() {
    std::erase_if(mist_, [&](const Mist &m) { return tick_ - m.born >= lifetime; });
    visible_.clear();
    for (const auto &m : mist_) {
        const float age = static_cast<float>(tick_ - m.born) / fps;
        const float x = m.x + age * m.vx, y = m.y + age * m.vy;
        if (x < 0 || y < 0 || x >= width_ || y >= height_) {
            continue;
        }
        // Quiet ellipse behind the status text. Clicks stay visible inside it.
        const float dx = (x - width_ * .5f) / 250.f, dy = (y - height_ * .5f) / 135.f;
        const float t = std::clamp((std::sqrt(dx * dx + dy * dy) - .75f) / 1.5f, 0.f, 1.f);
        const float quiet = .04f + .96f * t * t * (3.f - 2.f * t);
        const float fade = std::min(1.f, age * 5.f) * (1.f - age / 6.f);
        const float opacity = .55f * fade * (m.clicked ? std::max(.6f, quiet) : quiet);
        if (opacity >= .01f) {
            visible_.push_back({x, y, m.radius * (1.f + age * .12f), opacity, m.color});
        }
    }
}

void CloudChamber::advance(float dt_seconds) {
    // Cap catch-up after stalls so the loader never steals time from scene building.
    pending_ticks_ += fps * std::clamp(dt_seconds, 0.f, .1f);
    if (pending_ticks_ < 1.f) {
        return;
    }
    while (pending_ticks_ >= 1.f) {
        tick();
        pending_ticks_ -= 1.f;
    }
    project();
}

} // namespace nodehammer::viewer::ui
