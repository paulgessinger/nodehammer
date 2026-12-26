// Verify the recorded payload independently of ACTS, the converter and the viewer.
#include "event/event_data.hpp"
#include <nodehammer/event_recording.hpp>
#include <nodehammer/nhb.hpp>
#include <unordered_set>

#include <cmath>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>

namespace {
using namespace nodehammer;

void check(bool condition, const char *description) {
    if (!condition) {
        throw std::runtime_error(description);
    }
}

const EventValue *find(const EventAttributes &attributes, std::string_view key) {
    for (const auto &[name, value] : attributes) {
        if (name == key) {
            return &value;
        }
    }
    return nullptr;
}

template <class T> const T &attribute(const EventAttributes &attributes, std::string_view key) {
    if (const auto *value = find(attributes, key)) {
        if (const auto *typed = std::get_if<T>(&value->value)) {
            return *typed;
        }
    }
    throw std::runtime_error("Missing or mistyped attribute " + std::string(key));
}

bool near(double actual, double expected) { return std::abs(actual - expected) < 1e-10; }

void checkState(const detail::EventData &data, const detail::EventTrackState &state, unsigned event,
                unsigned layer) {
    const auto &attrs = state.attributes;
    const auto id = (17ull << 56) | ((2ull * layer) << 36) | (123ull << 8) | 7ull;
    check(attribute<std::uint64_t>(attrs, "geometryId") == id, "Wrong 64-bit ACTS geometry ID");
    check(attribute<std::string>(attrs, "surfaceType") == "Plane", "Wrong ACTS surface type");
    check(attribute<std::uint64_t>(attrs, "stateIndex") == layer - 1, "Wrong state order");
    check(attribute<double>(attrs, "pathLengthMm") == 40. * layer, "Wrong path length");
    check(!state.element, "Unexpected detector key on a state");
    const bool outlier = layer == 3;
    const bool hole = layer == 4;
    check(state.flags.measurement == !hole && state.flags.outlier == outlier &&
              state.flags.hole == hole && state.flags.material == (layer == 2),
          "Wrong state flags");
    if (event == 2 && layer == 1) {
        check(attribute<bool>(attrs, "sharedHit") && !find(attrs, "splitHit"),
              "Expected shared hit");
    } else if (event == 2 && layer == 2) {
        check(attribute<bool>(attrs, "splitHit") && !find(attrs, "sharedHit"),
              "Expected split hit");
    } else {
        check(!find(attrs, "sharedHit") && !find(attrs, "splitHit"), "Unexpected hit flag");
    }
    const auto *estimate = outlier ? "filtered" : hole ? "predicted" : "smoothed";
    check(attribute<std::string>(attrs, "estimate") == estimate, "Wrong estimate label");
    const auto &fit = std::get<TrackParameters>(state.parameters);
    const double x = 40. * layer, y = 10. + 3. * layer * layer + 8. * event, z = -4. + 4. * layer;
    check(fit.position == Vec3{x, y, z}, "Wrong global state position in mm");
    check(fit.time && near(*fit.time, 10. * event + layer), "Wrong state time in ns");
    const double scale = 2. / std::hypot(40., 6. * layer, 4.);
    check(fit.momentum && near(fit.momentum->at(0), 40. * scale) &&
              near(fit.momentum->at(1), 6. * layer * scale) &&
              near(fit.momentum->at(2), 4. * scale),
          "Wrong global state momentum in GeV/c");
    if (hole) {
        check(!state.hit && !find(attrs, "measurementIndex"), "Hole has a measurement");
        return;
    }
    check(attribute<double>(attrs, "chi2") == (outlier ? 125. : 0.5), "Wrong state chi2");
    const unsigned index = layer < 4 ? layer - 1 : layer - 2;
    check(attribute<std::uint64_t>(attrs, "measurementIndex") == index, "Wrong source link");
    if (layer == 5) {
        check(!state.hit && attribute<std::uint64_t>(attrs, "measurementDimension") == 1 &&
                  attribute<double>(attrs, "measurementLoc0") == y - 10. + .25 &&
                  attribute<std::string>(attrs, "measurementLoc0Unit") == "mm" &&
                  !find(attrs, "measurementLoc1") && !find(attrs, "measurementLoc1Unit"),
              "Strip lost its measured coordinate or acquired a synthetic point");
        return;
    }
    const auto *hit = state.hit ? detail::resolve(data.hits, *state.hit) : nullptr;
    check(hit && hit->sourceId == std::to_string(index), "Hit link does not resolve to source");
    check(!hit->element && !hit->time, "Unexpected element or time on a measurement");
    check(attribute<std::uint64_t>(hit->attributes, "geometryId") == id, "Wrong hit surface");
    check(attribute<std::string>(hit->attributes, "surfaceType") == "Plane" &&
              attribute<std::string>(hit->attributes, "measurementLoc0Unit") == "mm" &&
              attribute<std::string>(hit->attributes, "measurementLoc1Unit") == "mm",
          "Wrong local measurement frame or units");
    const Vec3 point{x, y + (outlier ? 5. : .25), z - (outlier ? 10. : .5)};
    check(std::get<Vec3>(hit->shape) == point, "Measurement is misplaced or replaced by fit");
}

void checkCandidate(const detail::EventData &data) {
    const auto &tracks = data.tracks.front().rows;
    const auto &candidate = tracks.back();
    check(candidate.charge == -1. && candidate.chi2 == 1.5 && candidate.ndof == 2. &&
              attribute<std::uint64_t>(candidate.attributes, "trackIndex") == 1 &&
              attribute<std::uint64_t>(candidate.attributes, "nSharedHits") == 1,
          "Wrong competing candidate summary");
    check(candidate.states && candidate.states->size() == 3, "Expected three candidate states");
    const auto &shared = candidate.states->front();
    const auto &first = tracks.front().states->front();
    check(attribute<bool>(shared.attributes, "sharedHit") && shared.hit && first.hit &&
              detail::resolve(data.hits, *shared.hit) == detail::resolve(data.hits, *first.hit),
          "Shared measurement did not reuse the original hit");
    const auto &fit = std::get<TrackParameters>(shared.parameters);
    check(attribute<std::string>(shared.attributes, "estimate") == "filtered" &&
              fit.position == Vec3{40., 30., 0.} && fit.time && near(*fit.time, 21.),
          "Invalid smoothed estimate did not fall back to the filtered fit");
    const auto &disc = candidate.states->at(1);
    const auto &position = std::get<TrackParameters>(disc.parameters).position;
    // The local (r, phi) maps to (-60, -80) mm before the disc translation.
    check(disc.flags.material && !disc.flags.measurement && !disc.hit &&
              attribute<std::string>(disc.attributes, "surfaceType") == "Disc" &&
              attribute<std::string>(disc.attributes, "estimate") == "smoothed" &&
              attribute<double>(disc.attributes, "pathLengthMm") == 61. &&
              near(position.at(0), 65.) && near(position.at(1), 10.) && near(position.at(2), 20.),
          "Material disc lost its smoothed position or propagation path length");
    const auto &inactive = candidate.states->back();
    check(attribute<bool>(inactive.attributes, "noExpectedHit") && !inactive.hit &&
              !inactive.flags.hole && !inactive.flags.measurement &&
              std::holds_alternative<std::monostate>(inactive.parameters),
          "Inactive sensor treated as a hole or given synthetic parameters");
}

void checkEvent(const EventScene &scene, unsigned event) {
    const auto &data = detail::EventAccess::get(scene);
    const auto number = std::to_string(event);
    check(data.key == "event/" + number && data.eventNumber == number, "Wrong event identity");
    check(!data.detectorRevision, "Unexpected detector binding");
    check(attribute<std::string>(data.attributes, "stage") == "ckf", "Wrong stage");
    check(data.tracks.size() == 1 && data.tracks.front().name == "ckf" &&
              data.tracks.front().rows.size() == (event == 2 ? 2u : 1u),
          "Wrong number of CKF tracks");
    check(data.hits.size() == 1 && data.hits.front().name == "Measurements" &&
              data.hits.front().rows.size() == 4,
          "Expected four two-dimensional measurements");
    const auto &track = data.tracks.front().rows.front();
    check(track.trajectory.empty() && !track.hits, "Unexpected trajectory or duplicate hit links");
    check(track.chi2 == 2. && track.ndof == 7. && track.charge == 1., "Wrong fit summary");
    check(attribute<std::uint64_t>(track.attributes, "trackIndex") == 0 &&
              attribute<std::uint64_t>(track.attributes, "nMeasurements") == 4 &&
              attribute<std::uint64_t>(track.attributes, "nSharedHits") == (event == 2 ? 1u : 0u) &&
              attribute<std::uint64_t>(track.attributes, "nSplitHits") == (event == 2 ? 1u : 0u) &&
              attribute<std::uint64_t>(track.attributes, "nHoles") == 1 &&
              attribute<std::uint64_t>(track.attributes, "nOutliers") == 1,
          "Wrong track identity or state counts");
    check(track.momentum && near(*track.momentum, 2.) && !track.d0 && !track.z0,
          "Wrong momentum or perigee values inferred from a plane");
    const auto &reference = std::get<TrackParameters>(track.reference);
    check(reference.position == Vec3{40., 13. + 8. * event, 0.}, "Wrong track reference");
    check(track.states && track.states->size() == 6, "Expected six states");
    unsigned layer = 0;
    for (const auto &state : *track.states) {
        ++layer;
        try {
            checkState(data, state, event, layer);
        } catch (const std::exception &error) {
            throw std::runtime_error("layer " + std::to_string(layer) + ": " + error.what());
        }
    }
    if (event == 2) {
        checkCandidate(data);
    }
}

void checkJob(const EventRecording &recording, std::string_view stage, const char *path) {
    std::optional<std::string> revision;
    std::unordered_set<std::uint64_t> sensors;
    if (path) {
        const auto detector = readNhb(path).scene;
        revision = detectorRevision(toNhb(detector));
        const auto catalog = detectorCatalog(detector);
        check(catalog.worldUnitsPerMillimeter == 1., "Expected detector in mm");
        check(catalog.idSpecs.contains("ACTS") &&
                  catalog.idSpecs.at("ACTS") ==
                      "extra:8,sensitive:20,approach:8,layer:12,boundary:8,volume:8",
              "Missing or incorrect ACTS geometry ID layout");
        for (const auto &binding : catalog.elements) {
            check(binding.readout == "ACTS" && binding.ordinal == sensors.size() + 1,
                  "Wrong sensitive placement order");
            sensors.insert(binding.id);
        }
        check(!sensors.empty() && sensors.size() + 1 == detector.nodeCount(), "Missing sensors");
    }
    std::size_t tracks = 0, states = 0, linked = 0;
    // Seek backwards, including the last record after Stop.
    for (auto i = recording.index().size(); i > 0; --i) {
        const auto scene = recording.read(i - 1);
        const auto &data = detail::EventAccess::get(scene);
        check(data.eventNumber == std::to_string(i - 1), "Incorrect event number");
        check(data.detectorRevision == revision, "Mismatched sensor revision");
        check(attribute<std::string>(data.attributes, "stage") == stage, "Wrong stage");
        check(data.tracks.size() == 1 && data.tracks.front().name == stage,
              "Expected the selected reconstruction stage");
        for (const auto &track : data.tracks.front().rows) {
            ++tracks;
            check(track.pt && *track.pt > 0 && track.states && !track.states->empty(),
                  "Missing fitted track data");
            for (const auto &state : *track.states) {
                ++states;
                check(!find(state.attributes, "invalidSourceLink"), "Invalid source link");
                if (!state.hit) {
                    check(!path || !state.flags.measurement, "Unbound sensor measurement");
                    continue;
                }
                const auto *hit = detail::resolve(data.hits, *state.hit);
                check(hit && hit->sourceId == std::to_string(attribute<std::uint64_t>(
                                                  state.attributes, "measurementIndex")),
                      "Wrong measurement index");
                if (path) {
                    const auto id = attribute<std::uint64_t>(state.attributes, "geometryId");
                    check(hit->element && state.element && hit->element->id == id &&
                              state.element->id == id && sensors.contains(id) &&
                              hit->element->readout == "ACTS" && state.element->readout == "ACTS",
                          "Measurement not linked to the fitted sensor");
                }
                ++linked;
            }
        }
    }
    check(tracks && linked, "No fitted tracks with measurements");
    std::cout << recording.index().size() << " events, " << tracks << ' ' << stage << " tracks, "
              << states << " states, " << linked << " hit links, " << sensors.size()
              << " sensors\n";
}
} // namespace

int main(int argc, char **argv) try {
    if (argc < 2 || argc > 4) {
        std::cerr << "Usage: " << argv[0] << " recording.nhe [stage [detector.nhb]]\n";
        return 2;
    }
    const nodehammer::EventRecording recording(argv[1]);
    if (argc > 2) {
        checkJob(recording, argv[2], argc == 4 ? argv[3] : nullptr);
    } else {
        check(recording.index().size() == 3, "Expected three recorded events");
        for (unsigned event = 0; event < 3; ++event) {
            checkEvent(recording.read(event), event);
        }
    }
    return 0;
} catch (const std::exception &error) {
    std::cerr << "ACTS recording check failed: " << error.what() << '\n';
    return 1;
}
