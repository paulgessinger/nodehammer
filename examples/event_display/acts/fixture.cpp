// Small, deterministic ACTS job for testing the writer without a detector or input files.
#include "writer.hpp"

#include <Acts/Definitions/TrackParametrization.hpp>
#include <Acts/Definitions/Units.hpp>
#include <Acts/EventData/SourceLink.hpp>
#include <Acts/EventData/TrackStatePropMask.hpp>
#include <Acts/Geometry/GeometryIdentifier.hpp>
#include <Acts/Surfaces/DiscSurface.hpp>
#include <Acts/Surfaces/PlaneSurface.hpp>
#include <Acts/Utilities/TrackHelpers.hpp>
#include <ActsExamples/EventData/IndexSourceLink.hpp>
#include <ActsExamples/EventData/Measurement.hpp>
#include <ActsExamples/EventData/MeasurementCalibration.hpp>
#include <ActsExamples/EventData/Track.hpp>
#include <ActsExamples/Framework/DataHandle.hpp>
#include <ActsExamples/Framework/IAlgorithm.hpp>
#include <ActsExamples/Framework/Sequencer.hpp>

#include <array>
#include <charconv>
#include <cmath>
#include <exception>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace {
using namespace ActsExamples;

void appendState(const AlgorithmContext &ctx, TrackProxy track, MeasurementContainer &measurements,
                 unsigned layer) {
    // The local axes are global Y and Z. Low bits in the ID catch lossy conversion via double.
    Acts::Transform3 frame = Acts::Transform3::Identity();
    frame.linear().col(0) = Acts::Vector3::UnitY();
    frame.linear().col(1) = Acts::Vector3::UnitZ();
    frame.linear().col(2) = Acts::Vector3::UnitX();
    frame.translation() = Acts::Vector3(40. * layer, 10., -4.);
    auto plane = Acts::Surface::makeShared<Acts::PlaneSurface>(frame);
    const auto layerId = Acts::GeometryIdentifier{}.withVolume(17).withLayer(2 * layer);
    const auto id = layerId.withSensitive(123).withExtra(7);
    plane->assignGeometryId(id);

    const double event = static_cast<double>(ctx.eventNumber);
    Acts::BoundVector params;
    params << 3. * layer * layer + 8. * event, 4. * layer, std::atan2(6. * layer, 40.),
        std::atan2(std::hypot(40., 6. * layer), 4.), 0.5,
        (10. * event + layer) * Acts::UnitConstants::ns;
    if (layer == 1) {
        track.setReferenceSurface(plane);
        track.parameters() = params;
        track.covariance().setIdentity();
    }

    const bool outlier = layer == 3;
    const bool hole = layer == 4;
    using Mask = Acts::TrackStatePropMask;
    const auto estimate = outlier ? Mask::Filtered : Mask::Smoothed;
    auto state = track.appendTrackState(hole ? Mask::Predicted : estimate | Mask::Calibrated);
    state.setReferenceSurface(plane);
    state.pathLength() = 40. * layer;
    state.typeFlags().setHasParameters();
    if (hole) {
        state.typeFlags().setIsHole();
        state.predicted() = params;
        state.predictedCovariance().setIdentity();
        return;
    }
    if (outlier) {
        state.typeFlags().setIsOutlier();
        state.filtered() = params;
        state.filteredCovariance().setIdentity();
    } else {
        state.typeFlags().setIsMeasurement().setHasMaterial(layer == 2);
        if (ctx.eventNumber == 2) {
            state.typeFlags().setIsSharedHit(layer == 1).setIsSplitHit(layer == 2);
        }
        state.smoothed() = params;
        state.smoothedCovariance().setIdentity();
    }
    state.chi2() = outlier ? 125.f : 0.5f;

    const bool strip = layer == 5;
    auto hit = measurements.makeMeasurement(strip ? 1 : 2, id);
    if (strip) {
        hit.setSubspaceIndices(std::array{Acts::eBoundLoc0});
    } else {
        hit.setSubspaceIndices(std::array{Acts::eBoundLoc0, Acts::eBoundLoc1});
        hit.parameters()[1] = params[Acts::eBoundLoc1] - (outlier ? 10. : 0.5);
    }
    hit.parameters()[0] = params[Acts::eBoundLoc0] + (outlier ? 5. : 0.25);
    hit.covariance().setIdentity();
    Acts::SourceLink link{IndexSourceLink{id, static_cast<Index>(hit.index())}};
    PassThroughCalibrator{}.calibrate(measurements, nullptr, ctx.recoGeoContext, ctx.calibContext,
                                      link, state);
}

// A competing candidate on the last event keeps the same measurement but a
// different fit. A failed smoothing pass must leave the filtered state usable.
void addCandidate(const AlgorithmContext &ctx, TrackContainer &tracks, const TrackProxy &primary,
                  const MeasurementContainer &measurements) {
    auto candidate = tracks.makeTrack();
    const auto plane = primary.referenceSurface().getSharedPtr();
    candidate.setReferenceSurface(plane);
    candidate.parameters() = primary.parameters();
    candidate.parameters()[Acts::eBoundQOverP] = -0.5;
    candidate.parameters()[Acts::eBoundLoc0] += 1.;
    candidate.covariance().setIdentity();

    using Mask = Acts::TrackStatePropMask;
    auto shared = candidate.appendTrackState(Mask::Smoothed | Mask::Filtered | Mask::Calibrated);
    shared.setReferenceSurface(plane);
    shared.pathLength() = 40.;
    shared.typeFlags().setHasParameters().setIsSharedHit();
    shared.filtered() = candidate.parameters();
    shared.filteredCovariance().setIdentity();
    shared.smoothed() = candidate.parameters();
    shared.smoothed()[Acts::eBoundTime] = std::numeric_limits<double>::infinity();
    shared.smoothedCovariance().setIdentity();
    shared.chi2() = 1.5f;
    Acts::SourceLink link{IndexSourceLink{plane->geometryId(), 0}};
    PassThroughCalibrator{}.calibrate(measurements, nullptr, ctx.recoGeoContext, ctx.calibContext,
                                      link, shared);

    // A material disc can have a smoothed position farther from the previous
    // state than the propagation step. Keep both estimates distinct.
    auto frame = Acts::Transform3::Identity();
    frame.translation() = Acts::Vector3(125., 90., 20.);
    auto disc = Acts::Surface::makeShared<Acts::DiscSurface>(frame, 0., 150.);
    disc->assignGeometryId(Acts::GeometryIdentifier{}.withVolume(17).withLayer(3));
    auto material = candidate.appendTrackState(Mask::Smoothed | Mask::Filtered);
    material.setReferenceSurface(disc);
    material.pathLength() = 61.;
    material.typeFlags().setHasParameters().setHasMaterial();
    material.filtered() = candidate.parameters();
    material.filtered()[Acts::eBoundLoc0] = 100.;
    material.filtered()[Acts::eBoundLoc1] = std::atan2(-3., -4.);
    material.filteredCovariance().setIdentity();
    material.smoothed() = material.filtered();
    material.smoothed()[Acts::eBoundLoc1] = std::atan2(-4., -3.);
    material.smoothedCovariance().setIdentity();

    auto inactive = candidate.appendTrackState(Mask::None);
    inactive.setReferenceSurface(primary.outermostTrackState().referenceSurface().getSharedPtr());
    inactive.pathLength() = 240.;
    inactive.typeFlags().setHasNoExpectedHit();
    Acts::calculateTrackQuantities(candidate);
}

class Fixture final : public IAlgorithm {
  public:
    explicit Fixture(bool fail) : IAlgorithm("Fixture"), fail_(fail) {
        tracks_.initialize("ckf_tracks");
        measurements_.initialize("measurements");
    }

    ProcessCode execute(const AlgorithmContext &ctx) const override {
        if (fail_ && ctx.eventNumber == 1) {
            throw std::runtime_error("Simulated reconstruction failure");
        }
        auto rows = std::make_shared<Acts::VectorTrackContainer>();
        auto states = std::make_shared<Acts::VectorMultiTrajectory>();
        TrackContainer tracks{rows, states};
        auto track = tracks.makeTrack();
        MeasurementContainer measurements;
        for (unsigned layer = 1; layer <= 6; ++layer) {
            appendState(ctx, track, measurements, layer);
        }
        Acts::calculateTrackQuantities(track);
        if (ctx.eventNumber == 2) {
            addCandidate(ctx, tracks, track, measurements);
        }
        tracks_(ctx, ConstTrackContainer{
                         std::make_shared<Acts::ConstVectorTrackContainer>(std::move(*rows)),
                         std::make_shared<Acts::ConstVectorMultiTrajectory>(std::move(*states))});
        measurements_(ctx, std::move(measurements));
        return ProcessCode::SUCCESS;
    }

  private:
    bool fail_;
    WriteDataHandle<ConstTrackContainer> tracks_{this, "OutputTracks"};
    WriteDataHandle<MeasurementContainer> measurements_{this, "OutputMeasurements"};
};
} // namespace

int main(int argc, char **argv) try {
    const bool fail = argc == 4 && std::string_view(argv[3]) == "--fail-after-next";
    if (argc != 2 && argc != 3 && !fail) {
        std::cerr << "Usage: " << argv[0] << " recording.nhe [port [--fail-after-next]]\n";
        return 2;
    }
    int port = 0;
    if (argc >= 3) {
        const std::string_view arg{argv[2]};
        const auto [end, error] = std::from_chars(arg.data(), arg.data() + arg.size(), port);
        if (error != std::errc{} || end != arg.data() + arg.size() || port < 0 || port > 65535) {
            std::cerr << "Expected a port in 0..65535\n";
            return 2;
        }
    }
    ActsExamples::Sequencer::Config config;
    config.events = 3;
    config.numThreads = 1;
    ActsExamples::Sequencer sequencer{config};
    sequencer.addAlgorithm(std::make_shared<Fixture>(fail));
    using nodehammer::acts_example::EventWriter;
    auto writer = EventWriter::attach(sequencer, {.inputTracks = "ckf_tracks",
                                                  .inputMeasurements = "measurements",
                                                  .stage = "ckf",
                                                  .recording = argv[1],
                                                  .port = port});
    try {
        return sequencer.run();
    } catch (...) {
        writer->closeViewer();
        throw;
    }
} catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
}
