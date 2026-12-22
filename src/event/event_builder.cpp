#include <nodehammer/event_builder.hpp>

#include "diagnostic_codes.hpp"
#include "event_data.hpp"

#include <algorithm>
#include <cmath>

namespace nodehammer {

namespace detail {

namespace {
[[noreturn]] void invalid(std::string_view message) {
    throw Error(codes::kFatalEventBuilder, message, "EventBuilder");
}

EventData &active(const std::shared_ptr<EventData> &data) {
    if (!data) {
        invalid("The event builder is no longer active");
    }
    return *data;
}

template <class T> void append(std::optional<std::vector<T>> &items, T item) {
    if (!items) {
        items.emplace();
    }
    items->push_back(std::move(item));
}

template <class... Columns> void checkLengths(std::size_t count, const Columns &...columns) {
    if (((!columns.empty() && columns.size() != count) || ...)) {
        invalid("Column lengths must match the number of rows");
    }
}

bool finiteValue(double value) { return std::isfinite(value); }

template <class T, std::size_t N> bool finiteValue(const std::array<T, N> &values) {
    return std::all_of(values.begin(), values.end(), [](const auto &v) { return finiteValue(v); });
}

template <class T> bool finiteValue(const std::optional<T> &value) {
    return !value || finiteValue(*value);
}

template <class T> bool finiteValue(std::span<const T> values) {
    return std::all_of(values.begin(), values.end(), [](const auto &v) { return finiteValue(v); });
}

template <class... T> void checkNumbers(const T &...values) {
    if (!(finiteValue(values) && ...)) {
        invalid("Expected finite event data");
    }
}

void checkParameters(const TrackParameters &parameters) {
    checkNumbers(parameters.position, parameters.momentum, parameters.time);
}

template <class T> void checkTower(const T &input) {
    const auto &d = input.direction;
    const auto &display = input.display;
    checkNumbers(input.energy, input.position, input.time, d.phi, d.eta, d.theta, display.radius,
                 display.z, display.side, display.length);
}

auto particles(ParticleKind kind) {
    switch (kind) {
    case ParticleKind::Muon:
        return &EventData::muons;
    case ParticleKind::Electron:
        return &EventData::electrons;
    case ParticleKind::Photon:
        return &EventData::photons;
    }
    invalid("Unknown particle kind");
}
} // namespace

// Only the builder owns mutable data. Handles carry indices and a weak
// identity. No address into a growable collection escapes an operation.
struct BuilderAccess {
    template <class Handle, class Collection>
    static Handle open(const std::shared_ptr<EventData> &data,
                       std::vector<Collection> EventData::*member, std::string_view name) {
        auto &list = active(data).*member;
        const auto found =
            std::find_if(list.begin(), list.end(), [&](const auto &c) { return c.name == name; });
        Handle handle;
        handle.owner_ = data;
        handle.collection_ = static_cast<std::size_t>(found - list.begin());
        if (found == list.end()) {
            auto &collection = list.emplace_back();
            collection.name = name;
        }
        return handle;
    }

    template <class Collection>
    static Collection &collection(const BuilderHandle &handle,
                                  std::vector<Collection> EventData::*member) {
        return (active(handle.owner_.lock()).*member).at(handle.collection_);
    }

    template <class T> using Collections = std::vector<EventCollection<T>> EventData::*;

    template <class T> static T &row(const BuilderHandle &handle, Collections<T> member) {
        return collection(handle, member).rows.at(handle.row_);
    }

    template <class Ref, class T>
    static Ref refAt(const BuilderHandle &handle, const std::vector<T> &rows, std::size_t index) {
        if (index >= rows.size()) {
            invalid("Row index out of range");
        }
        Ref ref;
        ref.owner_ = handle.owner_;
        ref.collection_ = handle.collection_;
        ref.row_ = index;
        return ref;
    }

    template <class Ref, class T, class Input>
    static Ref add(const BuilderHandle &handle, Collections<T> member, Input &&input) {
        auto &rows = collection(handle, member).rows;
        static_cast<Input &>(rows.emplace_back()) = std::move(input);
        return refAt<Ref>(handle, rows, rows.size() - 1);
    }

    template <class T>
    static EventRef<T> link(const BuilderHandle &from, const BuilderHandle &to,
                            Collections<T> member) {
        const auto data = from.owner_.lock();
        if (!data || data != to.owner_.lock()) {
            invalid("References must belong to the same active event builder");
        }
        return {((*data).*member).at(to.collection_).name, to.row_};
    }
};

} // namespace detail

using namespace detail;

EventBuilder::EventBuilder(std::string key, EventHeader header)
    : data_(std::make_shared<EventData>()) {
    data_->key = std::move(key);
    data_->runNumber = std::move(header.runNumber);
    data_->eventNumber = std::move(header.eventNumber);
    data_->timeStamp = header.timeStamp;
    data_->headerAttributes = std::move(header.attributes);
}

void EventBuilder::setAttributes(EventAttributes attributes) {
    active(data_).attributes = std::move(attributes);
}

EventScene EventBuilder::finish() {
    // Move the vectors into a separate control block. Even while the scene
    // lives, no weak builder handle can lock the finished event.
    auto frozen = std::make_shared<const EventData>(std::move(active(data_)));
    data_.reset();
    return EventAccess::freeze(std::move(frozen));
}

HitCollection EventBuilder::hits(std::string_view name) {
    return BuilderAccess::open<HitCollection>(data_, &EventData::hits, name);
}

HitRef HitCollection::add(HitInput input) const {
    checkNumbers(input.position, input.time, input.energyDeposit);
    const auto shapes =
        input.position.has_value() + input.segment.has_value() + input.box.has_value();
    if (shapes > 1 || (shapes == 0 && !input.element) || (input.circular && !input.position)) {
        invalid("Expected a single hit shape or an element-only hit. Only points can be circular");
    }
    EventHit hit;
    if (input.position) {
        hit.shape = *input.position;
    } else if (input.segment) {
        checkNumbers(input.segment->start, input.segment->end);
        hit.shape = *input.segment;
    } else if (input.box) {
        checkNumbers(input.box->center, input.box->dimensions);
        hit.shape = *input.box;
    }
    hit.element = std::move(input.element);
    hit.channelId = std::move(input.channelId);
    hit.sourceId = std::move(input.sourceId);
    hit.time = input.time;
    hit.energyDeposit = input.energyDeposit;
    hit.circular = input.circular;
    hit.attributes = std::move(input.attributes);
    return BuilderAccess::add<HitRef>(*this, &EventData::hits, std::move(hit));
}

std::size_t HitCollection::extend(HitColumns columns) const {
    auto &rows = BuilderAccess::collection(*this, &EventData::hits).rows;
    const auto count = columns.position.size();
    checkLengths(count, columns.channelId, columns.time, columns.energyDeposit);
    checkNumbers(columns.position, columns.time, columns.energyDeposit);
    const auto first = rows.size();
    rows.reserve(first + count);
    for (std::size_t i = 0; i < count; ++i) {
        auto &hit = rows.emplace_back();
        hit.shape = columns.position[i];
        if (!columns.channelId.empty()) {
            hit.channelId = std::to_string(columns.channelId[i]);
        }
        if (!columns.time.empty()) {
            hit.time = columns.time[i];
        }
        if (!columns.energyDeposit.empty()) {
            hit.energyDeposit = columns.energyDeposit[i];
        }
    }
    return first;
}

HitRef HitCollection::ref(std::size_t index) const {
    return BuilderAccess::refAt<HitRef>(
        *this, BuilderAccess::collection(*this, &EventData::hits).rows, index);
}

TrackCollection EventBuilder::tracks(std::string_view name) {
    return BuilderAccess::open<TrackCollection>(data_, &EventData::tracks, name);
}

TrackRef TrackCollection::add(TrackInput input) const {
    checkNumbers(input.charge, input.chi2, input.ndof, input.momentum, input.pt, input.d0, input.z0,
                 input.dca);
    return BuilderAccess::add<TrackRef>(*this, &EventData::tracks, std::move(input));
}

VertexCollection EventBuilder::vertices(std::string_view name) {
    return BuilderAccess::open<VertexCollection>(data_, &EventData::vertices, name);
}

VertexRef VertexCollection::add(VertexInput input) const {
    checkNumbers(input.position);
    return BuilderAccess::add<VertexRef>(*this, &EventData::vertices, std::move(input));
}

CaloCellCollection EventBuilder::caloCells(std::string_view name) {
    return BuilderAccess::open<CaloCellCollection>(data_, &EventData::caloCells, name);
}

CaloCellRef CaloCellCollection::add(CaloCellInput input) const {
    checkTower(input);
    if (!input.position && !input.cellId && !input.direction.eta && !input.direction.theta) {
        invalid("Calorimeter cells need a direction, ID or position");
    }
    return BuilderAccess::add<CaloCellRef>(*this, &EventData::caloCells, std::move(input));
}

std::size_t CaloCellCollection::extend(CaloCellColumns columns) const {
    auto &rows = BuilderAccess::collection(*this, &EventData::caloCells).rows;
    const auto count = columns.energy.size();
    checkLengths(count, columns.eta, columns.phi, columns.cellId, columns.position, columns.time);
    if (columns.eta.empty() != columns.phi.empty()) {
        invalid("Calorimeter directions require both eta and phi");
    }
    if (count && columns.eta.empty() && columns.cellId.empty() && columns.position.empty()) {
        invalid("Calorimeter cells need directions, IDs or positions");
    }
    checkNumbers(columns.energy, columns.eta, columns.phi, columns.position, columns.time);
    const auto first = rows.size();
    rows.reserve(first + count);
    for (std::size_t i = 0; i < count; ++i) {
        auto &cell = rows.emplace_back();
        cell.energy = columns.energy[i];
        if (!columns.eta.empty()) {
            cell.direction = {.phi = columns.phi[i], .eta = columns.eta[i]};
        }
        if (!columns.cellId.empty()) {
            cell.cellId = std::to_string(columns.cellId[i]);
        }
        if (!columns.position.empty()) {
            cell.position = columns.position[i];
        }
        if (!columns.time.empty()) {
            cell.time = columns.time[i];
        }
    }
    return first;
}

CaloCellRef CaloCellCollection::ref(std::size_t index) const {
    return BuilderAccess::refAt<CaloCellRef>(
        *this, BuilderAccess::collection(*this, &EventData::caloCells).rows, index);
}

CaloClusterCollection EventBuilder::caloClusters(std::string_view name) {
    return BuilderAccess::open<CaloClusterCollection>(data_, &EventData::caloClusters, name);
}

CaloClusterRef CaloClusterCollection::add(CaloClusterInput input) const {
    checkTower(input);
    checkNumbers(input.intrinsicTheta, input.intrinsicPhi);
    return BuilderAccess::add<CaloClusterRef>(*this, &EventData::caloClusters, std::move(input));
}

CaloContributionCollection EventBuilder::caloContributions(std::string_view name) {
    return BuilderAccess::open<CaloContributionCollection>(data_, &EventData::caloContributions,
                                                           name);
}

CaloContributionRef CaloContributionCollection::add(CaloContributionInput input) const {
    checkNumbers(input.energy, input.time, input.stepLength, input.stepPosition);
    return BuilderAccess::add<CaloContributionRef>(*this, &EventData::caloContributions,
                                                   std::move(input));
}

PlanarCellCollection EventBuilder::planarCaloCells(std::string_view name, CaloPlane plane) {
    checkNumbers(plane.normal, plane.distance);
    const auto previous = active(data_).planarCaloCells.size();
    auto result =
        BuilderAccess::open<PlanarCellCollection>(data_, &EventData::planarCaloCells, name);
    auto &out = BuilderAccess::collection(result, &EventData::planarCaloCells);
    if (data_->planarCaloCells.size() == previous) {
        if (out.normal != plane.normal || out.distance != plane.distance ||
            !plane.attributes.empty()) {
            invalid("Reopening a plane requires matching geometry and no new attributes");
        }
    } else {
        static_cast<CaloPlane &>(out) = std::move(plane);
    }
    return result;
}

void PlanarCellCollection::add(PlanarCellInput input) const {
    checkNumbers(input.energy, input.cellSize, input.position);
    BuilderAccess::collection(*this, &EventData::planarCaloCells).cells.push_back(std::move(input));
}

IrregularCellCollection EventBuilder::irregularCaloCells(std::string_view name) {
    return BuilderAccess::open<IrregularCellCollection>(data_, &EventData::irregularCaloCells,
                                                        name);
}

void IrregularCellCollection::add(IrregularCellInput input) const {
    checkNumbers(input.energy, input.corners);
    BuilderAccess::collection(*this, &EventData::irregularCaloCells)
        .rows.push_back(std::move(input));
}

JetCollection EventBuilder::jets(std::string_view name) {
    return BuilderAccess::open<JetCollection>(data_, &EventData::jets, name);
}

void JetCollection::add(JetInput input) const {
    checkNumbers(input.direction.phi, input.direction.eta, input.direction.theta, input.energy,
                 input.pt, input.et, input.originX, input.originY, input.originZ);
    BuilderAccess::collection(*this, &EventData::jets).rows.push_back(std::move(input));
}

MissingEnergyCollection EventBuilder::missingEnergy(std::string_view name) {
    return BuilderAccess::open<MissingEnergyCollection>(data_, &EventData::missingEnergy, name);
}

void MissingEnergyCollection::add(MissingEnergyInput input) const {
    checkNumbers(input.etx, input.ety);
    BuilderAccess::collection(*this, &EventData::missingEnergy).rows.push_back(std::move(input));
}

ParticleCollection EventBuilder::muons(std::string_view name) {
    auto result = BuilderAccess::open<ParticleCollection>(data_, &EventData::muons, name);
    result.kind_ = ParticleKind::Muon;
    return result;
}

ParticleRef ParticleCollection::add(ParticleInput input) const {
    checkNumbers(input.energy, input.eta, input.phi, input.pt);
    auto result = BuilderAccess::add<ParticleRef>(*this, particles(kind_), std::move(input));
    result.kind_ = kind_;
    return result;
}

ParticleCollection EventBuilder::electrons(std::string_view name) {
    auto result = BuilderAccess::open<ParticleCollection>(data_, &EventData::electrons, name);
    result.kind_ = ParticleKind::Electron;
    return result;
}

ParticleCollection EventBuilder::photons(std::string_view name) {
    auto result = BuilderAccess::open<ParticleCollection>(data_, &EventData::photons, name);
    result.kind_ = ParticleKind::Photon;
    return result;
}

ReconstructedParticleCollection EventBuilder::reconstructedParticles(std::string_view name) {
    return BuilderAccess::open<ReconstructedParticleCollection>(
        data_, &EventData::reconstructedParticles, name);
}

ReconstructedParticleRef
ReconstructedParticleCollection::add(ReconstructedParticleInput input) const {
    checkNumbers(input.mass, input.charge, input.energy, input.momentum, input.referencePoint);
    return BuilderAccess::add<ReconstructedParticleRef>(*this, &EventData::reconstructedParticles,
                                                        std::move(input));
}

MCParticleCollection EventBuilder::mcParticles(std::string_view name) {
    return BuilderAccess::open<MCParticleCollection>(data_, &EventData::mcParticles, name);
}

MCParticleRef MCParticleCollection::add(MCParticleInput input) const {
    checkNumbers(input.mass, input.charge, input.time, input.momentum, input.vertex,
                 input.endpoint);
    return BuilderAccess::add<MCParticleRef>(*this, &EventData::mcParticles, std::move(input));
}

void TrackRef::setReference(TrackParameters parameters) const {
    checkParameters(parameters);
    BuilderAccess::row(*this, &EventData::tracks).reference = parameters;
}

void TrackRef::setPerigee(Perigee perigee) const {
    checkNumbers(perigee.d0, perigee.z0, perigee.phi, perigee.theta, perigee.qOverP, perigee.time);
    BuilderAccess::row(*this, &EventData::tracks).reference = perigee;
}

void TrackRef::setTrajectory(std::span<const Vec3> positions) const {
    checkNumbers(positions);
    auto &track = BuilderAccess::row(*this, &EventData::tracks);
    track.trajectory.assign(positions.begin(), positions.end());
}

namespace {
EventTrackState makeState(const TrackRef &track, TrackState state) {
    EventTrackState row;
    if (state.parameters) {
        checkParameters(*state.parameters);
        row.parameters = *state.parameters;
    }
    row.type = state.type;
    row.location = state.location;
    if (state.hit) {
        row.hit = BuilderAccess::link(track, *state.hit, &EventData::hits);
    }
    row.element = std::move(state.element);
    row.attributes = std::move(state.attributes);
    return row;
}
} // namespace

void TrackRef::addState(TrackState state) const {
    auto &row = BuilderAccess::row(*this, &EventData::tracks);
    append(row.states, makeState(*this, std::move(state)));
}

void TrackRef::setStates(std::span<const TrackState> states) const {
    auto &row = BuilderAccess::row(*this, &EventData::tracks);
    std::vector<EventTrackState> result;
    result.reserve(states.size());
    for (const auto &state : states) {
        result.push_back(makeState(*this, state));
    }
    row.states = std::move(result);
}

void TrackRef::setHits(std::span<const HitRef> hits) const {
    auto &row = BuilderAccess::row(*this, &EventData::tracks);
    std::vector<EventRef<EventHit>> result;
    result.reserve(hits.size());
    for (const auto &hit : hits) {
        result.push_back(BuilderAccess::link(*this, hit, &EventData::hits));
    }
    row.hits = std::move(result);
}

void TrackRef::setAttribute(std::string_view name, EventValue value) const {
    auto &attributes = BuilderAccess::row(*this, &EventData::tracks).attributes;
    for (auto &[key, existing] : attributes) {
        if (name == key) {
            existing = std::move(value);
            return;
        }
    }
    attributes.emplace_back(name, std::move(value));
}

void VertexRef::addTrack(const TrackRef &track) const {
    auto &vertex = BuilderAccess::row(*this, &EventData::vertices);
    vertex.addTrack(BuilderAccess::link(*this, track, &EventData::tracks));
}

void VertexRef::setTracks(std::span<const TrackRef> tracks) const {
    auto &vertex = BuilderAccess::row(*this, &EventData::vertices);
    EventVertex result;
    result.tracks.emplace();
    for (const auto &track : tracks) {
        result.addTrack(BuilderAccess::link(*this, track, &EventData::tracks));
    }
    vertex.tracks = std::move(result.tracks);
}

void CaloClusterRef::addCell(const CaloCellRef &cell, std::optional<double> weight) const {
    auto &cluster = BuilderAccess::row(*this, &EventData::caloClusters);
    auto target = BuilderAccess::link(*this, cell, &EventData::caloCells);
    checkNumbers(weight);
    if (weight || !cluster.weights.empty()) {
        if (cluster.weights.empty() && cluster.hits) {
            cluster.weights.resize(cluster.hits->size());
        }
        cluster.weights.push_back(weight);
    }
    append(cluster.hits, std::move(target));
}

void CaloClusterRef::setCells(std::span<const CaloCellRef> cells,
                              std::span<const double> weights) const {
    auto &cluster = BuilderAccess::row(*this, &EventData::caloClusters);
    checkLengths(cells.size(), weights);
    std::vector<EventRef<EventCaloDeposit>> targets;
    targets.reserve(cells.size());
    for (const auto &cell : cells) {
        targets.push_back(BuilderAccess::link(*this, cell, &EventData::caloCells));
    }
    std::vector<std::optional<double>> values;
    values.reserve(weights.size());
    for (double weight : weights) {
        checkNumbers(weight);
        values.emplace_back(weight);
    }
    cluster.hits = std::move(targets);
    cluster.weights = std::move(values);
}

void HitRef::setParticle(const MCParticleRef &particle) const {
    auto &row = BuilderAccess::row(*this, &EventData::hits);
    row.particle = BuilderAccess::link(*this, particle, &EventData::mcParticles);
}

void TrackRef::addHit(const HitRef &hit) const {
    auto &row = BuilderAccess::row(*this, &EventData::tracks);
    append(row.hits, BuilderAccess::link(*this, hit, &EventData::hits));
}

void TrackRef::addSegment(const TrackRef &segment) const {
    auto &row = BuilderAccess::row(*this, &EventData::tracks);
    append(row.segments, BuilderAccess::link(*this, segment, &EventData::tracks));
}

void VertexRef::addParticle(const ReconstructedParticleRef &particle) const {
    auto &row = BuilderAccess::row(*this, &EventData::vertices);
    append(row.particles, BuilderAccess::link(*this, particle, &EventData::reconstructedParticles));
}

void VertexRef::setAssociatedParticle(const ReconstructedParticleRef &particle) const {
    auto &row = BuilderAccess::row(*this, &EventData::vertices);
    row.associatedParticle =
        BuilderAccess::link(*this, particle, &EventData::reconstructedParticles);
}

void CaloContributionRef::setParticle(const MCParticleRef &particle) const {
    auto &row = BuilderAccess::row(*this, &EventData::caloContributions);
    row.particle = BuilderAccess::link(*this, particle, &EventData::mcParticles);
}

void CaloCellRef::addContribution(const CaloContributionRef &contribution) const {
    auto &row = BuilderAccess::row(*this, &EventData::caloCells);
    append(row.contributions,
           BuilderAccess::link(*this, contribution, &EventData::caloContributions));
}

void CaloClusterRef::addCluster(const CaloClusterRef &cluster) const {
    auto &row = BuilderAccess::row(*this, &EventData::caloClusters);
    append(row.clusters, BuilderAccess::link(*this, cluster, &EventData::caloClusters));
}

void ParticleRef::addTrack(const TrackRef &track) const {
    auto &row = BuilderAccess::row(*this, particles(kind_));
    append(row.tracks, BuilderAccess::link(*this, track, &EventData::tracks));
}

void ParticleRef::addCluster(const CaloClusterRef &cluster) const {
    auto &row = BuilderAccess::row(*this, particles(kind_));
    append(row.clusters, BuilderAccess::link(*this, cluster, &EventData::caloClusters));
}

void ReconstructedParticleRef::addTrack(const TrackRef &track) const {
    auto &row = BuilderAccess::row(*this, &EventData::reconstructedParticles);
    append(row.tracks, BuilderAccess::link(*this, track, &EventData::tracks));
}

void ReconstructedParticleRef::addCluster(const CaloClusterRef &cluster) const {
    auto &row = BuilderAccess::row(*this, &EventData::reconstructedParticles);
    append(row.clusters, BuilderAccess::link(*this, cluster, &EventData::caloClusters));
}

void ReconstructedParticleRef::addParticle(const ReconstructedParticleRef &particle) const {
    auto &row = BuilderAccess::row(*this, &EventData::reconstructedParticles);
    append(row.particles, BuilderAccess::link(*this, particle, &EventData::reconstructedParticles));
}

void ReconstructedParticleRef::setStartVertex(const VertexRef &vertex) const {
    auto &row = BuilderAccess::row(*this, &EventData::reconstructedParticles);
    row.startVertex = BuilderAccess::link(*this, vertex, &EventData::vertices);
}

void ReconstructedParticleRef::setDecayVertex(const VertexRef &vertex) const {
    auto &row = BuilderAccess::row(*this, &EventData::reconstructedParticles);
    row.decayVertex = BuilderAccess::link(*this, vertex, &EventData::vertices);
}

void MCParticleRef::addParent(const MCParticleRef &parent) const {
    auto &row = BuilderAccess::row(*this, &EventData::mcParticles);
    append(row.parents, BuilderAccess::link(*this, parent, &EventData::mcParticles));
}

void MCParticleRef::addDaughter(const MCParticleRef &daughter) const {
    auto &row = BuilderAccess::row(*this, &EventData::mcParticles);
    append(row.daughters, BuilderAccess::link(*this, daughter, &EventData::mcParticles));
}

} // namespace nodehammer
