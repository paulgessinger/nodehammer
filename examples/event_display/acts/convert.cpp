#include "convert.hpp"

#include <Acts/Definitions/Units.hpp>
#include <Acts/EventData/TransformationHelpers.hpp>
#include <Acts/Surfaces/Surface.hpp>
#include <ActsExamples/EventData/IndexSourceLink.hpp>
#include <ActsExamples/EventData/Measurement.hpp>
#include <ActsExamples/Framework/AlgorithmContext.hpp>

#include <cmath>
#include <optional>
#include <utility>
#include <vector>

namespace nodehammer::acts_example {
namespace {

using Acts::UnitConstants::GeV;
using Acts::UnitConstants::mm;
using Acts::UnitConstants::ns;

Vec3 xyz(const Acts::Vector3 &v) { return {v.x(), v.y(), v.z()}; }

// Eigen 3 can implement allFinite() via x - x, raising FE_INVALID for
// infinities under the ACTS sequencer's floating-point exception monitor.
bool finiteVector(const auto &v) {
    for (Eigen::Index i = 0; i < v.size(); ++i) {
        if (!std::isfinite(v[i])) {
            return false;
        }
    }
    return true;
}

EventValue surfaceType(const Acts::Surface &surface) {
    return {std::string(Acts::Surface::s_surfaceTypeNames.at(surface.type()))};
}

std::optional<TrackParameters> globalEstimate(const Acts::GeometryContext &gctx,
                                              const Acts::Surface &surface,
                                              const Acts::BoundVector &bound,
                                              const Acts::ParticleHypothesis &particle) {
    // A failed fit can leave an allocated estimate with non-finite parameters.
    if (!finiteVector(bound)) {
        return std::nullopt;
    }
    const auto free = Acts::transformBoundToFreeParameters(surface, gctx, bound);
    if (!finiteVector(free)) {
        return std::nullopt;
    }
    TrackParameters estimate;
    estimate.position = xyz(free.segment<3>(Acts::eFreePos0) / mm);
    estimate.time = free[Acts::eFreeTime] / ns;
    const Acts::Vector3 direction = free.segment<3>(Acts::eFreeDir0);
    const double qOverP = free[Acts::eFreeQOverP];
    if (qOverP != 0 || particle.hasMomentumHypothesis()) {
        const double p = particle.extractMomentum(qOverP) / GeV;
        if (std::isfinite(p) && p > 0) {
            estimate.momentum = xyz(direction * p);
            return estimate;
        }
    }
    estimate.direction = xyz(direction);
    return estimate;
}

TrackRef addTrack(const TrackCollection &collection, const Acts::GeometryContext &gctx,
                  const ActsExamples::ConstTrackProxy &track) {
    TrackInput input;
    input.attributes = {{"trackIndex", {std::uint64_t{track.index()}}},
                        {"nMeasurements", {std::uint64_t{track.nMeasurements()}}},
                        {"nSharedHits", {std::uint64_t{track.nSharedHits()}}},
                        {"nSplitHits", {std::uint64_t{track.nSplitHits()}}},
                        {"nHoles", {std::uint64_t{track.nHoles()}}},
                        {"nOutliers", {std::uint64_t{track.nOutliers()}}}};
    if (std::isfinite(track.chi2())) {
        input.chi2 = track.chi2();
    }
    input.ndof = track.nDoF();

    std::optional<TrackParameters> reference;
    if (track.hasReferenceSurface()) {
        const auto &surface = track.referenceSurface();
        const auto bound = track.parameters();
        const auto particle = track.particleHypothesis();
        reference = globalEstimate(gctx, surface, bound, particle);
        if (reference) {
            if (bound[Acts::eBoundQOverP] != 0 || particle.absoluteCharge() == 0) {
                input.charge = particle.extractCharge(bound[Acts::eBoundQOverP]);
            }
            if (reference->momentum) {
                const auto &[px, py, pz] = *reference->momentum;
                input.momentum = std::hypot(px, py, pz);
                input.pt = std::hypot(px, py);
            }
            if (surface.type() == Acts::Surface::Perigee) {
                input.d0 = bound[Acts::eBoundLoc0] / mm;
                input.z0 = bound[Acts::eBoundLoc1] / mm;
            }
        }
    }
    auto result = collection.add(std::move(input));
    if (reference) {
        result.setReference(*reference);
    }
    return result;
}

// A hit shared by several candidates must have one track-independent position.
// Only transform complete local measurements on direction-independent surfaces.
bool positionFromLocal(const Acts::Surface &surface) {
    const auto type = surface.type();
    return type == Acts::Surface::Plane || type == Acts::Surface::Disc ||
           type == Acts::Surface::Cylinder || type == Acts::Surface::Cone;
}

struct Conversion {
    const Acts::GeometryContext &gctx;
    const ActsExamples::MeasurementContainer *measurements;
    const DetectorMapping *detector;
    EventBuilder &event;
    std::unordered_map<ActsExamples::Index, HitRef> hits{};

    void linkMeasurement(TrackState &state, const Acts::Surface &surface,
                         const ActsExamples::IndexSourceLink &link) {
        const auto index = link.index();
        state.attributes.emplace_back("measurementIndex", EventValue{std::uint64_t{index}});
        if (!measurements) {
            return;
        }
        if (index >= measurements->size() || link.geometryId() != surface.geometryId()) {
            state.attributes.emplace_back("invalidSourceLink", EventValue{true});
            return;
        }
        const auto measurement = measurements->at(index);
        if (measurement.geometryId() != link.geometryId()) {
            state.attributes.emplace_back("invalidSourceLink", EventValue{true});
            return;
        }
        if (const auto it = hits.find(index); it != hits.end()) {
            state.hit = it->second;
            return;
        }

        HitInput hit;
        hit.element = state.element;
        hit.sourceId = std::to_string(index);
        const auto bound = measurement.fullParameters();
        const bool loc0 = measurement.contains(Acts::eBoundLoc0);
        const bool loc1 = measurement.contains(Acts::eBoundLoc1);
        if (loc0 && loc1 && positionFromLocal(surface) && finiteVector(bound.head<2>())) {
            const auto global = surface.localToGlobal(gctx, bound.head<2>(), Acts::Vector3::Zero());
            if (finiteVector(global)) {
                hit.position = xyz(global / mm);
            }
        }
        if (measurement.contains(Acts::eBoundTime) && std::isfinite(bound[Acts::eBoundTime])) {
            hit.time = bound[Acts::eBoundTime] / ns;
        }
        // Strips retain their measured coordinate even without a detector key.
        // Do not fill the missing coordinate from a fit or with zero.
        const bool canLink = hit.position || hit.element;
        auto &attributes = canLink ? hit.attributes : state.attributes;
        attributes.emplace_back("measurementDimension",
                                EventValue{std::uint64_t{measurement.size()}});
        // Keep the native ACTS coordinates. A disc uses (r, phi), while a
        // cylinder or cone uses (r*phi, z). Custom surfaces define their own.
        const auto lengthUnit = surface.type() == Acts::Surface::Other ? "unspecified" : "mm";
        if (loc0 && std::isfinite(bound[Acts::eBoundLoc0])) {
            attributes.emplace_back("measurementLoc0", EventValue{bound[Acts::eBoundLoc0]});
            attributes.emplace_back("measurementLoc0Unit", EventValue{std::string(lengthUnit)});
        }
        if (loc1 && std::isfinite(bound[Acts::eBoundLoc1])) {
            attributes.emplace_back("measurementLoc1", EventValue{bound[Acts::eBoundLoc1]});
            const auto unit = surface.type() == Acts::Surface::Disc ? "rad" : lengthUnit;
            attributes.emplace_back("measurementLoc1Unit", EventValue{std::string(unit)});
        }
        if (!canLink) {
            if (hit.time) {
                attributes.emplace_back("measurementTimeNs", EventValue{*hit.time});
            }
            return;
        }
        hit.attributes.emplace_back("geometryId", EventValue{surface.geometryId().value()});
        hit.attributes.emplace_back("surfaceType", surfaceType(surface));
        state.hit = event.hits("Measurements").add(std::move(hit));
        hits.emplace(index, *state.hit);
    }

    TrackState convertState(const ActsExamples::ConstTrackStateProxy &source,
                            const Acts::ParticleHypothesis &particle) {
        TrackState state;
        const auto flags = source.typeFlags();
        state.flags = {.measurement = flags.hasMeasurement(),
                       .outlier = flags.isOutlier(),
                       .hole = flags.isHole(),
                       .material = flags.hasMaterial()};
        state.attributes = {{"stateIndex", {std::uint64_t{source.index()}}},
                            {"typeFlags", {flags.raw()}}};
        if (flags.isSharedHit()) {
            state.attributes.emplace_back("sharedHit", EventValue{true});
        }
        if (flags.isSplitHit()) {
            state.attributes.emplace_back("splitHit", EventValue{true});
        }
        if (flags.hasNoExpectedHit()) {
            state.attributes.emplace_back("noExpectedHit", EventValue{true});
        }
        if (std::isfinite(source.pathLength())) {
            state.attributes.emplace_back("pathLengthMm", EventValue{source.pathLength() / mm});
        }
        if (flags.hasMeasurement() && std::isfinite(source.chi2())) {
            state.attributes.emplace_back("chi2", EventValue{double{source.chi2()}});
        }
        if (!source.hasReferenceSurface()) {
            return state;
        }
        const auto &surface = source.referenceSurface();
        const auto id = surface.geometryId().value();
        state.attributes.emplace_back("geometryId", EventValue{id});
        state.attributes.emplace_back("surfaceType", surfaceType(surface));
        if (detector) {
            if (const auto it = detector->elements.find(id); it != detector->elements.end()) {
                state.element = it->second;
            }
        }
        if (surface.type() == Acts::Surface::Perigee) {
            state.location = StateLocation::Perigee;
        }
        auto estimate = [&](const Acts::BoundVector &bound, const char *label) {
            state.parameters = globalEstimate(gctx, surface, bound, particle);
            if (state.parameters) {
                state.attributes.emplace_back("estimate", EventValue{std::string(label)});
            }
        };
        if (source.hasSmoothed()) {
            estimate(source.smoothed(), "smoothed");
        }
        if (!state.parameters && source.hasFiltered()) {
            estimate(source.filtered(), "filtered");
        }
        if (!state.parameters && source.hasPredicted()) {
            estimate(source.predicted(), "predicted");
        }
        if (!flags.isHole() && source.hasUncalibratedSourceLink()) {
            const auto link = source.getUncalibratedSourceLink();
            if (const auto *index = link.getPtr<ActsExamples::IndexSourceLink>()) {
                linkMeasurement(state, surface, *index);
            }
        }
        return state;
    }
};

} // namespace

EventScene convert(const ActsExamples::AlgorithmContext &ctx,
                   const ActsExamples::ConstTrackContainer &tracks,
                   const ActsExamples::MeasurementContainer *measurements, std::string_view stage,
                   const DetectorMapping *detector) {
    const auto number = std::to_string(ctx.eventNumber);
    EventBuilder event{"event/" + number, {.eventNumber = number}};
    event.setAttributes({{"stage", {std::string(stage)}}});
    if (detector) {
        event.setDetectorRevision(detector->revision);
    }
    Conversion conversion{ctx.recoGeoContext, measurements, detector, event};
    const auto collection = event.tracks(stage);
    std::vector<ActsExamples::ConstTrackStateProxy> states;
    for (const auto &track : tracks) {
        auto result = addTrack(collection, ctx.recoGeoContext, track);
        // Only the outside-in links are guaranteed to exist after CKF.
        states.clear();
        for (const auto &state : track.trackStatesReversed()) {
            states.push_back(state);
        }
        for (auto it = states.rbegin(); it != states.rend(); ++it) {
            result.addState(conversion.convertState(*it, track.particleHypothesis()));
        }
    }
    return event.finish();
}

} // namespace nodehammer::acts_example
