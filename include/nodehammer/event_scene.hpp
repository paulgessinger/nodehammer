#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace nodehammer {

// Event coordinates are detector-world mm, energies and momenta GeV and GeV/c,
// times ns and angles radians. No dependency on a geometry or rendering backend.
using EventPoint = std::array<double, 3>;

/// Source decorations, including nested metadata. No JSON library in the SDK.
struct EventValue {
    using Array = std::vector<EventValue>;
    using Object = std::vector<std::pair<std::string, EventValue>>;
    std::variant<std::nullptr_t, bool, std::int64_t, std::uint64_t, double, std::string, Array,
                 Object>
        value;
};

using EventAttributes = EventValue::Object;

/// A name is unique within its kind in one event. Links survive vector growth
/// and can describe a target omitted from a partial event.
template <class T> struct EventRef {
    std::string collection;
    std::size_t row{};
};

template <class T> struct EventCollection {
    std::string name;
    std::vector<T> rows;

    EventRef<T> append(T object) {
        rows.push_back(std::move(object));
        return {name, rows.size() - 1};
    }
};

template <class T>
[[nodiscard]] const T *resolve(const std::vector<EventCollection<T>> &collections,
                               const EventRef<T> &ref) {
    for (const auto &collection : collections) {
        if (collection.name == ref.collection && ref.row < collection.rows.size()) {
            return &collection.rows.at(ref.row);
        }
    }
    return nullptr;
}

struct DetectorElementKey {
    std::string readout;
    std::uint64_t id{};
};

struct EventSegment {
    EventPoint start, end;
};

struct EventBox {
    EventPoint center, dimensions;
};

struct EventHit {
    // An element-only hit has no synthetic position.
    std::variant<std::monostate, EventPoint, EventSegment, EventBox> shape;
    std::optional<std::string> channelId;
    std::optional<DetectorElementKey> element;
    std::optional<std::string> sourceId;
    std::optional<double> time;
    bool circular{};
    EventAttributes attributes;
};

struct EventPerigee {
    double d0{}, z0{}, phi{}, theta{}, qOverP{};
};

struct EventTrack {
    std::vector<EventPoint> samples;
    std::optional<EventPerigee> perigee;
    std::optional<double> charge, momentum, pt;
    // Independently supplied cut variables, even if a perigee is also given.
    std::optional<double> d0, z0, dca;
    EventAttributes attributes;
};

struct EventVertex {
    EventPoint position{};
    // Keep the group even when it has no members.
    struct TrackGroup {
        std::string collection;
        std::vector<std::size_t> rows;
    };
    std::optional<std::vector<TrackGroup>> tracks;
    EventAttributes attributes;

    void addTrack(const EventRef<EventTrack> &track) {
        if (!tracks) {
            tracks.emplace();
        }
        if (tracks->empty() || tracks->back().collection != track.collection) {
            tracks->push_back({track.collection, {}});
        }
        tracks->back().rows.push_back(track.row);
    }
};

/// Direction from the origin, independent of a measured centroid.
struct EventDirection {
    double phi{};
    std::optional<double> eta, theta;
};

struct EventCaloDeposit {
    double energy{};
    EventDirection direction;
    struct Display {
        std::optional<double> radius, z, side, length;
    } display;
    std::optional<std::string> cellId;
    EventAttributes attributes;
};

struct EventPlanarCell {
    std::array<double, 2> position{};
    double cellSize{}, energy{};
    std::optional<std::string> cellId;
    EventAttributes attributes;
};

struct EventCaloPlane {
    std::string name;
    EventPoint normal{};
    double distance{};
    std::vector<EventPlanarCell> cells;
    EventAttributes attributes;
};

struct EventIrregularCell {
    std::array<EventPoint, 8> corners{};
    std::optional<double> energy;
    std::optional<std::string> cellId;
    EventAttributes attributes;
};

struct EventJet {
    EventDirection direction;
    std::optional<double> energy, et, pt;
    std::optional<double> originX, originY, originZ;
    EventAttributes attributes;
};

struct EventMissingEnergy {
    double etx{}, ety{};
    EventAttributes attributes;
};

struct EventParticle {
    std::optional<double> energy, eta, phi, pt;
    std::optional<std::vector<EventRef<EventTrack>>> tracks;
    std::optional<std::vector<EventRef<EventCaloDeposit>>> clusters;
    EventAttributes attributes;
};

/// One event. Keep rows in original order. A missing association is unknown,
/// while a present, empty vector denotes a known empty membership.
struct EventScene {
    std::string key;
    std::optional<std::string> runNumber, eventNumber;
    std::vector<EventCollection<EventHit>> hits;
    std::vector<EventCollection<EventTrack>> tracks;
    std::vector<EventCollection<EventVertex>> vertices;
    std::vector<EventCollection<EventCaloDeposit>> caloClusters, caloCells;
    std::vector<EventCaloPlane> planarCaloCells;
    std::vector<EventCollection<EventIrregularCell>> irregularCaloCells;
    std::vector<EventCollection<EventJet>> jets;
    std::vector<EventCollection<EventMissingEnergy>> missingEnergy;
    std::vector<EventCollection<EventParticle>> muons, electrons, photons;
    EventAttributes attributes;
};

} // namespace nodehammer
