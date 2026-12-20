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
    /// Only set if a numeric reference could not be mapped to a named collection.
    std::optional<std::uint32_t> unresolvedCollectionId{};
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
    if (ref.unresolvedCollectionId) {
        return nullptr;
    }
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

struct EventMCParticle;

struct EventHit {
    // An element-only hit has no synthetic position.
    std::variant<std::monostate, EventPoint, EventSegment, EventBox> shape;
    std::optional<std::string> channelId;
    std::optional<DetectorElementKey> element;
    std::optional<std::string> sourceId;
    std::optional<double> time;
    std::optional<double> energyDeposit;
    std::optional<EventRef<EventMCParticle>> particle;
    bool circular{};
    EventAttributes attributes;
};

struct EventPerigee {
    double d0{}, z0{}, phi{}, theta{}, qOverP{};
};

/// Local helical parameters. Signed curvature (1/mm) cannot be converted
/// to q/p without knowing the field. The reference point is a pivot.
struct EventTrackState {
    std::optional<std::int32_t> location;
    std::optional<EventPoint> referencePoint;
    std::optional<double> d0, z0, phi, omega, tanLambda, time;
    EventAttributes attributes;
};

struct EventTrack {
    std::vector<EventPoint> samples;
    std::optional<EventPerigee> perigee;
    std::optional<double> charge, momentum, pt;
    // Independently supplied cut variables, even if a perigee is also given.
    std::optional<double> d0, z0, dca;
    std::optional<std::vector<EventTrackState>> states;
    std::optional<std::vector<EventRef<EventHit>>> hits;
    std::optional<std::vector<EventRef<EventTrack>>> segments;
    EventAttributes attributes;
};

struct EventReconstructedParticle;

struct EventVertex {
    EventPoint position{};
    // Keep the group even when it has no members.
    struct TrackGroup {
        std::string collection;
        std::vector<std::size_t> rows;
    };
    std::optional<std::vector<TrackGroup>> tracks;
    std::optional<std::vector<EventRef<EventReconstructedParticle>>> particles;
    std::optional<EventRef<EventReconstructedParticle>> associatedParticle;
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
/// A direction is available if either eta or theta is present.
struct EventDirection {
    double phi{};
    std::optional<double> eta, theta;
};

struct EventCaloContribution {
    double energy{};
    std::optional<double> time, stepLength;
    std::optional<EventPoint> stepPosition;
    std::optional<std::int32_t> pdg;
    std::optional<EventRef<EventMCParticle>> particle;
    EventAttributes attributes;
};

struct EventCaloDeposit {
    double energy{};
    EventDirection direction;
    struct Display {
        std::optional<double> radius, z, side, length;
    } display;
    std::optional<std::string> cellId;
    std::optional<EventPoint> position;
    std::optional<double> time;
    std::optional<std::vector<EventRef<EventCaloContribution>>> contributions;
    EventAttributes attributes;
};

/// Keep the shower axis and membership off the much more numerous cells.
/// A cluster's measured energy is independent of its constituent energies.
struct EventCaloCluster : EventCaloDeposit {
    std::optional<double> intrinsicTheta, intrinsicPhi;
    std::optional<std::vector<EventRef<EventCaloDeposit>>> hits;
    std::optional<std::vector<EventRef<EventCaloCluster>>> clusters;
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
    std::optional<std::vector<EventRef<EventCaloCluster>>> clusters;
    EventAttributes attributes;
};

struct EventReconstructedParticle : EventParticle {
    std::optional<std::int32_t> pdg;
    std::optional<double> mass, charge;
    std::optional<EventPoint> momentum, referencePoint;
    std::optional<EventRef<EventVertex>> startVertex, decayVertex;
    std::optional<std::vector<EventRef<EventReconstructedParticle>>> particles;
};

struct EventMCParticle {
    std::optional<std::int32_t> pdg;
    std::optional<double> mass, charge, time;
    std::optional<EventPoint> momentum, vertex, endpoint;
    std::optional<std::vector<EventRef<EventMCParticle>>> parents, daughters;
    EventAttributes attributes;
};

/// Source collection IDs are local to one event. A subset is an ordered
/// list of references to owning collections and has no duplicate object rows.
struct EventObjectId {
    std::uint32_t collectionId{}, index{};
};

struct EventSourceCollection {
    std::string name, type;
    std::uint32_t id{};
    std::optional<std::uint32_t> schemaVersion;
    std::optional<std::vector<EventObjectId>> subset;
    /// Rows with no typed counterpart, e.g. experiment-specific associations.
    std::optional<EventValue::Array> untypedRows;
    EventAttributes attributes;
};

/// One event. Keep rows in original order. A missing association is unknown,
/// while a present, empty vector denotes a known empty membership.
struct EventScene {
    std::string key;
    std::optional<std::string> runNumber, eventNumber;
    std::optional<std::uint64_t> timeStamp; ///< Opaque source timestamp, no assumed epoch.
    EventAttributes headerAttributes;
    std::vector<EventSourceCollection> sourceCollections;
    std::vector<EventCollection<EventHit>> hits;
    std::vector<EventCollection<EventTrack>> tracks;
    std::vector<EventCollection<EventVertex>> vertices;
    std::vector<EventCollection<EventCaloCluster>> caloClusters;
    std::vector<EventCollection<EventCaloDeposit>> caloCells;
    std::vector<EventCollection<EventCaloContribution>> caloContributions;
    std::vector<EventCaloPlane> planarCaloCells;
    std::vector<EventCollection<EventIrregularCell>> irregularCaloCells;
    std::vector<EventCollection<EventJet>> jets;
    std::vector<EventCollection<EventMissingEnergy>> missingEnergy;
    std::vector<EventCollection<EventParticle>> muons, electrons, photons;
    std::vector<EventCollection<EventReconstructedParticle>> reconstructedParticles;
    std::vector<EventCollection<EventMCParticle>> mcParticles;
    EventAttributes attributes;
};

} // namespace nodehammer
