#pragma once

#include <nodehammer/diagnostics.hpp>
#include <nodehammer/event_scene.hpp>

#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace nodehammer {

// All inputs use detector-world mm, GeV, GeV/c, ns and radians.
using Vec3 = std::array<double, 3>;

/// Source decorations, including nested metadata. Exact 64-bit identifiers
/// need never pass through a floating-point number.
struct EventValue {
    using Array = std::vector<EventValue>;
    using Object = std::vector<std::pair<std::string, EventValue>>;
    std::variant<std::nullptr_t, bool, std::int64_t, std::uint64_t, double, std::string, Array,
                 Object>
        value;
};
using EventAttributes = EventValue::Object;

struct EventHeader {
    std::optional<std::string> runNumber{}, eventNumber{};
    std::optional<std::uint64_t> timeStamp{}; ///< Raw source timestamp, no assumed epoch.
    EventAttributes attributes{};
};

struct DetectorElementKey {
    std::string readout;
    std::uint64_t id{};
};

/// A source cell or channel ID. Ordinary IDs stay numeric. Keep the original
/// text only when conversion would lose information, such as a leading zero.
/// A default-constructed ID is absent. Zero is a valid ID.
class CellId {
  public:
    CellId() = default;
    template <std::integral T>
        requires(!std::same_as<T, bool> && sizeof(T) <= sizeof(std::uint64_t))
    CellId(T number) {
        if constexpr (std::signed_integral<T>) {
            if (number < 0) {
                rejectNegative();
            }
        }
        value_ = static_cast<std::uint64_t>(number);
    }
    CellId(std::nullptr_t) = delete;
    NH_API CellId(std::string_view text);
    template <std::convertible_to<std::string_view> T>
    CellId(const T &text) : CellId(std::string_view{text}) {}

    [[nodiscard]] explicit operator bool() const {
        return !std::holds_alternative<std::monostate>(value_);
    }
    [[nodiscard]] std::optional<std::uint64_t> number() const {
        if (const auto *n = std::get_if<std::uint64_t>(&value_)) {
            return *n;
        }
        return {};
    }
    [[nodiscard]] const std::string *text() const { return std::get_if<std::string>(&value_); }
    [[nodiscard]] std::string toString() const {
        if (const auto n = number()) {
            return std::to_string(*n);
        }
        return text() ? *text() : std::string{};
    }
    bool operator==(const CellId &) const = default;

  private:
    [[noreturn]] static NH_API void rejectNegative();
    std::variant<std::monostate, std::uint64_t, std::string> value_;
};

namespace detail {
struct BuilderAccess;

// References and collection handles never keep a builder alive. Indices
// survive growth of both the collection list and its rows.
class BuilderHandle {
  protected:
    BuilderHandle() = default;
    BuilderHandle(const BuilderHandle &) = default;
    BuilderHandle &operator=(const BuilderHandle &) = default;

  private:
    friend struct BuilderAccess;
    std::weak_ptr<EventData> owner_;
    std::size_t collection_{}, row_{};
};

enum class ParticleKind { Muon, Electron, Photon };
} // namespace detail

struct EventSegment {
    Vec3 start, end;
};

/// Drift radius in mm, measured in the plane normal to the wire.
/// The axis need not be normalized. A zero radius represents a wire hit.
struct EventDriftCircle {
    Vec3 center;
    double radius;
    Vec3 axis{0, 0, 1};
};

struct EventBox {
    Vec3 center, dimensions; ///< Full extents along the global axes.
};

/// Supply one shape, an element alone, or a shape and an element together.
struct HitInput {
    std::optional<Vec3> position{};
    std::optional<EventSegment> segment{};
    std::optional<EventBox> box{};
    std::optional<DetectorElementKey> element{};
    CellId channelId{};
    std::optional<std::string> sourceId{};
    std::optional<double> time{}, energyDeposit{};
    bool circular{};
    EventAttributes attributes{};
};

/// Borrowed for one extend() call. Supply positions, element IDs or both.
/// All non-empty columns have the same length. Pair elementId with one
/// readout per batch, independently of channelId.
struct HitColumns {
    std::span<const Vec3> position{};
    std::span<const std::uint64_t> channelId{};
    std::span<const double> time{}, energyDeposit{};
    std::string_view readout{};
    std::span<const std::uint64_t> elementId{};
};

class MCParticleRef;
class HitRef final : public detail::BuilderHandle {
  public:
    NH_API void setParticle(const MCParticleRef &particle) const;
};

/// A global estimate. Supply a momentum vector in GeV/c, a nonzero direction
/// when the magnitude is unknown, or neither. The builder normalizes direction.
struct TrackParameters {
    Vec3 position{};
    std::optional<Vec3> momentum{}, direction{};
    std::optional<double> time{};
};

/// A measurement or a hole can also be a material crossing.
struct StateFlags {
    bool measurement{}, outlier{}, hole{}, material{};
};

enum class StateLocation {
    Unspecified,
    Perigee,
    InteractionPoint,
    FirstHit,
    LastHit,
    Calorimeter,
    Vertex
};

struct TrackState {
    std::optional<TrackParameters> parameters{};
    StateFlags flags{};
    StateLocation location{StateLocation::Unspecified};
    std::optional<HitRef> hit{};
    std::optional<DetectorElementKey> element{};
    EventAttributes attributes{};
};

/// Source-defined scalar summaries for inspection and cuts. These do not
/// define a position, direction or trajectory.
struct TrackInput {
    std::optional<double> charge{}, chi2{}, ndof{};
    std::optional<double> momentum{}, pt{}, d0{}, z0{}, dca{};
    EventAttributes attributes{};
};

class TrackRef final : public detail::BuilderHandle {
  public:
    /// Replace the single track-level estimate in global coordinates.
    NH_API void setReference(TrackParameters parameters) const;
    /// Copy a producer-supplied trajectory, independent of the fit and measurements.
    NH_API void setTrajectory(std::span<const Vec3> positions) const;
    NH_API void addState(TrackState state) const;
    NH_API void setStates(std::span<const TrackState> states) const;
    /// Use for independent track-to-hit relations. State links need no duplicate here.
    NH_API void addHit(const HitRef &hit) const;
    NH_API void setHits(std::span<const HitRef> hits) const;
    NH_API void setAttribute(std::string_view name, EventValue value) const;
    NH_API void addSegment(const TrackRef &segment) const;
};

struct VertexInput {
    Vec3 position{};
    EventAttributes attributes{};
};

class ReconstructedParticleRef;
class VertexRef final : public detail::BuilderHandle {
  public:
    NH_API void addTrack(const TrackRef &track) const;
    NH_API void setTracks(std::span<const TrackRef> tracks) const;
    NH_API void addParticle(const ReconstructedParticleRef &particle) const;
    NH_API void setAssociatedParticle(const ReconstructedParticleRef &particle) const;
};

/// Direction from the origin. Supply eta or theta along with phi.
struct EventDirection {
    std::optional<double> phi{}, eta{}, theta{};
};

struct CaloDisplay {
    std::optional<double> radius{}, z{}, side{}, length{};
};

struct CaloContributionInput {
    double energy{};
    std::optional<double> time{}, stepLength{};
    std::optional<Vec3> stepPosition{};
    std::optional<std::int32_t> pdg{};
    EventAttributes attributes{};
};

class CaloContributionRef final : public detail::BuilderHandle {
  public:
    NH_API void setParticle(const MCParticleRef &particle) const;
};

struct CaloCellInput {
    double energy{};
    EventDirection direction{};
    CaloDisplay display{};
    CellId cellId{};
    std::optional<Vec3> position{};
    std::optional<double> time{};
    std::optional<DetectorElementKey> element{};
    EventAttributes attributes{};
};

/// Borrowed for one extend() call. Energy sets the row count. Supply eta
/// and phi together, global positions, cell IDs, element keys or a combination.
/// Pair elementId with one readout per batch, independently of cellId.
struct CaloCellColumns {
    std::span<const double> energy{}, eta{}, phi{};
    std::span<const std::uint64_t> cellId{};
    std::span<const Vec3> position{};
    std::span<const double> time{};
    std::string_view readout{};
    std::span<const std::uint64_t> elementId{};
};

class CaloCellRef final : public detail::BuilderHandle {
  public:
    NH_API void addContribution(const CaloContributionRef &contribution) const;
};

/// Calibrated energy, centroid, direction from the origin and shower axis
/// are independent of each other and of the constituent cells.
struct CaloClusterInput {
    double energy{};
    EventDirection direction{};
    CaloDisplay display{};
    CellId cellId{};
    std::optional<Vec3> position{};
    std::optional<double> time{}, intrinsicTheta{}, intrinsicPhi{};
    EventAttributes attributes{};
};

class CaloClusterRef final : public detail::BuilderHandle {
  public:
    /// Weight multiplies the signed cell energy. Omitted means unspecified.
    /// Membership never changes the calibrated cluster energy.
    NH_API void addCell(const CaloCellRef &cell, std::optional<double> weight = {}) const;
    NH_API void setCells(std::span<const CaloCellRef> cells,
                         std::span<const double> weights = {}) const;
    NH_API void addCluster(const CaloClusterRef &cluster) const;
};

/// Let n be the unit vector along the nonzero normal. The plane origin is
/// distance * n. Rotate global X/Y by the shortest rotation from +Z to n.
/// For -Z use a half turn about Y, giving local axes -X and +Y.
struct CaloPlane {
    Vec3 normal{};
    double distance{};
    EventAttributes attributes{};
};

struct PlanarCellInput {
    std::array<double, 2> position{};
    double cellSize{}, energy{};
    CellId cellId{};
    EventAttributes attributes{};
};

struct IrregularCellInput {
    std::array<Vec3, 8> corners{};
    std::optional<double> energy{};
    CellId cellId{};
    EventAttributes attributes{};
};

struct JetInput {
    EventDirection direction{};
    std::optional<double> energy{}, et{}, pt{};
    std::optional<double> originX{}, originY{}, originZ{};
    EventAttributes attributes{};
};

struct MissingEnergyInput {
    double etx{}, ety{};
    EventAttributes attributes{};
};

struct ParticleInput {
    std::optional<double> energy{}, eta{}, phi{}, pt{};
    EventAttributes attributes{};
};

class ParticleRef final : public detail::BuilderHandle {
  public:
    NH_API void addTrack(const TrackRef &track) const;
    NH_API void addCluster(const CaloClusterRef &cluster) const;

  private:
    friend class ParticleCollection;
    detail::ParticleKind kind_{};
};

struct ReconstructedParticleInput {
    std::optional<std::int32_t> pdg{};
    std::optional<double> mass{}, charge{}, energy{};
    std::optional<Vec3> momentum{}, referencePoint{};
    EventAttributes attributes{};
};

class ReconstructedParticleRef final : public detail::BuilderHandle {
  public:
    NH_API void addTrack(const TrackRef &track) const;
    NH_API void addCluster(const CaloClusterRef &cluster) const;
    NH_API void addParticle(const ReconstructedParticleRef &particle) const;
    NH_API void setStartVertex(const VertexRef &vertex) const;
    NH_API void setDecayVertex(const VertexRef &vertex) const;
};

struct MCParticleInput {
    std::optional<std::int32_t> pdg{};
    std::optional<double> mass{}, charge{}, time{};
    std::optional<Vec3> momentum{}, vertex{}, endpoint{};
    EventAttributes attributes{};
};

class MCParticleRef final : public detail::BuilderHandle {
  public:
    NH_API void addParent(const MCParticleRef &parent) const;
    NH_API void addDaughter(const MCParticleRef &daughter) const;
};

class HitCollection final : public detail::BuilderHandle {
  public:
    NH_API HitRef add(HitInput input) const;
    /// Supply metadata only in input. The circle provides the shape.
    NH_API HitRef addDriftCircle(EventDriftCircle circle, HitInput input = {}) const;
    /// Copy columns, returning the first appended index. Obtain only the
    /// references you need with ref(first + offset).
    NH_API std::size_t extend(HitColumns columns) const;
    [[nodiscard]] NH_API HitRef ref(std::size_t index) const;
};

class TrackCollection final : public detail::BuilderHandle {
  public:
    NH_API TrackRef add(TrackInput input = {}) const;
};

class VertexCollection final : public detail::BuilderHandle {
  public:
    NH_API VertexRef add(VertexInput input) const;
};

class CaloCellCollection final : public detail::BuilderHandle {
  public:
    NH_API CaloCellRef add(CaloCellInput input) const;
    /// Copy columns, returning the first appended index. Obtain only the
    /// references you need with ref(first + offset).
    NH_API std::size_t extend(CaloCellColumns columns) const;
    [[nodiscard]] NH_API CaloCellRef ref(std::size_t index) const;
};

class CaloClusterCollection final : public detail::BuilderHandle {
  public:
    NH_API CaloClusterRef add(CaloClusterInput input) const;
};

class CaloContributionCollection final : public detail::BuilderHandle {
  public:
    NH_API CaloContributionRef add(CaloContributionInput input) const;
};

class PlanarCellCollection final : public detail::BuilderHandle {
  public:
    NH_API void add(PlanarCellInput input) const;
};

class IrregularCellCollection final : public detail::BuilderHandle {
  public:
    NH_API void add(IrregularCellInput input) const;
};

class JetCollection final : public detail::BuilderHandle {
  public:
    NH_API void add(JetInput input) const;
};

class MissingEnergyCollection final : public detail::BuilderHandle {
  public:
    NH_API void add(MissingEnergyInput input) const;
};

class ParticleCollection final : public detail::BuilderHandle {
  public:
    NH_API ParticleRef add(ParticleInput input = {}) const;

  private:
    friend class EventBuilder;
    detail::ParticleKind kind_{};
};

class ReconstructedParticleCollection final : public detail::BuilderHandle {
  public:
    NH_API ReconstructedParticleRef add(ReconstructedParticleInput input) const;
};

class MCParticleCollection final : public detail::BuilderHandle {
  public:
    NH_API MCParticleRef add(MCParticleInput input) const;
};

/// Create one event. Reopening a collection by kind and name appends to it.
/// Use a builder and its handles from one thread at a time. Bulk setters
/// replace their relation. An empty span denotes known empty membership.
/// Handles are valid across builder moves, until finish() or destruction.
/// Stale handles and cross-event links throw Error (NH1406).
class EventBuilder {
  public:
    NH_API explicit EventBuilder(std::string key, EventHeader header = {});
    EventBuilder(EventBuilder &&) noexcept = default;
    EventBuilder &operator=(EventBuilder &&) noexcept = default;

    NH_API void setAttributes(EventAttributes attributes);
    /// Bind detector element keys to an exact annotated geometry revision.
    NH_API void setDetectorRevision(std::string revision);
    NH_API HitCollection hits(std::string_view name);
    NH_API TrackCollection tracks(std::string_view name);
    NH_API VertexCollection vertices(std::string_view name);
    NH_API CaloCellCollection caloCells(std::string_view name);
    NH_API CaloClusterCollection caloClusters(std::string_view name);
    NH_API CaloContributionCollection caloContributions(std::string_view name);
    NH_API PlanarCellCollection planarCaloCells(std::string_view name, CaloPlane plane);
    NH_API IrregularCellCollection irregularCaloCells(std::string_view name);
    NH_API JetCollection jets(std::string_view name);
    NH_API MissingEnergyCollection missingEnergy(std::string_view name);
    NH_API ParticleCollection muons(std::string_view name);
    NH_API ParticleCollection electrons(std::string_view name);
    NH_API ParticleCollection photons(std::string_view name);
    NH_API ReconstructedParticleCollection reconstructedParticles(std::string_view name);
    NH_API MCParticleCollection mcParticles(std::string_view name);

    [[nodiscard]] NH_API EventScene finish();

  private:
    std::shared_ptr<detail::EventData> data_;
};

} // namespace nodehammer
