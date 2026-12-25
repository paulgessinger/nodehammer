#pragma once

#include <nodehammer/event_builder.hpp>

namespace nodehammer::detail {

/// Charge the retained in-memory representation against a range budget.
/// Temporary transfer and decompression buffers are bounded separately.
[[nodiscard]] EventScene decodeBudgetedEvent(std::span<const std::byte> record,
                                             std::size_t &remaining);

using EventPoint = Vec3;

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

/// Local EDM4hep helix. The reference point is a pivot, not a fitted point.
/// Curvature cannot be converted to q/p without a magnetic field.
struct HelixParameters {
    std::optional<std::int32_t> location;
    std::optional<EventPoint> referencePoint;
    std::optional<double> d0, z0, phi, omega, tanLambda, time;
};

struct EventTrackState {
    std::variant<std::monostate, TrackParameters, HelixParameters> parameters;
    StateFlags flags{};
    StateLocation location{StateLocation::Unspecified};
    std::optional<EventRef<EventHit>> hit;
    std::optional<DetectorElementKey> element;
    EventAttributes attributes;
};

/// Source dparams have no declared origin. Preserve them for interchange
/// without inferring a global position or using a trajectory point as a pivot.
struct PhoenixTrackParameters {
    double d0{}, z0{}, phi{}, theta{}, qOverP{};
};

struct EventTrack : TrackInput {
    std::vector<EventPoint> trajectory;
    std::variant<std::monostate, TrackParameters, PhoenixTrackParameters> reference;
    std::optional<std::vector<EventTrackState>> states;
    std::optional<std::vector<EventRef<EventHit>>> hits;
    std::optional<std::vector<EventRef<EventTrack>>> segments;
};

struct EventReconstructedParticle;

struct EventVertex : VertexInput {
    // Keep the group even when it has no members.
    struct TrackGroup {
        std::string collection;
        std::vector<std::size_t> rows;
    };
    std::optional<std::vector<TrackGroup>> tracks;
    std::optional<std::vector<EventRef<EventReconstructedParticle>>> particles;
    std::optional<EventRef<EventReconstructedParticle>> associatedParticle;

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

struct EventCaloContribution : CaloContributionInput {
    std::optional<EventRef<EventMCParticle>> particle;
};

struct EventCaloDeposit : CaloCellInput {
    std::optional<std::vector<EventRef<EventCaloContribution>>> contributions;
};

struct EventCaloCluster : CaloClusterInput {
    std::optional<std::vector<EventRef<EventCaloDeposit>>> hits;
    // Absent for unweighted membership. Otherwise aligned with hits.
    std::vector<std::optional<double>> weights;
    std::optional<std::vector<EventRef<EventCaloCluster>>> clusters;
};

using EventPlanarCell = PlanarCellInput;
struct EventCaloPlane : CaloPlane {
    std::string name;
    std::vector<EventPlanarCell> cells;
};
using EventIrregularCell = IrregularCellInput;
using EventJet = JetInput;
using EventMissingEnergy = MissingEnergyInput;

struct EventParticle : ParticleInput {
    std::optional<std::vector<EventRef<EventTrack>>> tracks;
    std::optional<std::vector<EventRef<EventCaloCluster>>> clusters;
};

struct EventReconstructedParticle : ReconstructedParticleInput {
    std::optional<std::vector<EventRef<EventTrack>>> tracks;
    std::optional<std::vector<EventRef<EventCaloCluster>>> clusters;
    std::optional<EventRef<EventVertex>> startVertex, decayVertex;
    std::optional<std::vector<EventRef<EventReconstructedParticle>>> particles;
};

struct EventMCParticle : MCParticleInput {
    std::optional<std::vector<EventRef<EventMCParticle>>> parents, daughters;
};

/// Source collection IDs are local to one event. A subset is an ordered
/// list of references to owning collections and has no duplicate object rows.
struct EventObjectId {
    std::uint32_t collectionId{};
    // Preserve podio's -1/-2 markers in subset rows so later rows keep their indices.
    std::int32_t index{};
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
struct EventData {
    std::string key;
    std::optional<std::string> runNumber, eventNumber;
    std::optional<std::string> detectorRevision;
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

struct EventAccess {
    static EventScene freeze(std::shared_ptr<const EventData> data) {
        EventScene scene;
        scene.data_ = std::move(data);
        return scene;
    }

    static const EventData &get(const EventScene &scene) { return *scene.data_; }
};

} // namespace nodehammer::detail
