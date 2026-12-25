// Serial Geant4 transport. Only the end-of-event action waits for the viewer.
#include "../event_client.hpp"

#include <nodehammer/event_builder.hpp>
#include <nodehammer/event_recording.hpp>
#include <nodehammer/nhb.hpp>

#include <G4EmStandardPhysics.hh>
#include <G4Event.hh>
#include <G4FieldManager.hh>
#include <G4GDMLParser.hh>
#include <G4MuonMinus.hh>
#include <G4MuonPlus.hh>
#include <G4ParticleGun.hh>
#include <G4Run.hh>
#include <G4RunManager.hh>
#include <G4Step.hh>
#include <G4StepLimiterPhysics.hh>
#include <G4SystemOfUnits.hh>
#include <G4TransportationManager.hh>
#include <G4UniformMagField.hh>
#include <G4UserEventAction.hh>
#include <G4UserLimits.hh>
#include <G4UserSteppingAction.hh>
#include <G4VModularPhysicsList.hh>
#include <G4VUserDetectorConstruction.hh>
#include <G4VUserPrimaryGeneratorAction.hh>
#include <Randomize.hh>

#include <charconv>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <iostream>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace nh = nodehammer;
using nh::example::Action;
using nh::example::EventClient;
const std::filesystem::path directory{TRACKER_DIR};
constexpr char readout[] = "Silicon";

class Telescope final : public G4VUserDetectorConstruction {
  public:
    G4VPhysicalVolume *Construct() override {
        parser_.SetStripFlag(false);
        parser_.Read((directory / "tracker.gdml").string(), false);
        auto *world = parser_.GetWorldVolume();
        auto *tracker = world->GetLogicalVolume();
        tracker->SetUserLimits(&sampling_);
        sensor = parser_.GetVolume("Sensor");
#ifdef TRACKER_WITH_NHB
        // Both readers keep GDML daughter order. The sensors are leaves
        // immediately below the root, so their source ordinals start at 1.
        nh::DetectorCatalog catalog{.worldUnitsPerMillimeter = 0.1};
        for (std::size_t i = 0; i < tracker->GetNoDaughters(); ++i) {
            const auto *plane = tracker->GetDaughter(i);
            if (plane->GetLogicalVolume() != sensor || sensor->GetNoDaughters() != 0 ||
                plane->GetCopyNo() < 0) {
                throw std::runtime_error("Expected one level of numbered sensors");
            }
            catalog.elements.push_back(
                {readout, static_cast<std::uint64_t>(plane->GetCopyNo()), i + 1});
        }
        const auto bare = nh::readNhb(directory / "bare.nhb").scene;
        if (bare.nodeCount() != catalog.elements.size() + 1) {
            throw std::runtime_error("Rebuild the tracker from the current GDML");
        }
        geometry = nh::withDetectorCatalog(bare, std::move(catalog));
        revision = nh::detectorRevision(nh::toNhb(geometry));
#endif
        return world;
    }

    G4LogicalVolume *sensor{};
    nh::SemanticScene geometry;
    std::optional<std::string> revision;

  private:
    G4GDMLParser parser_;
    G4UserLimits sampling_{4 * mm};
};

class Beam final : public G4VUserPrimaryGeneratorAction {
  public:
    void GeneratePrimaries(G4Event *event) override {
        const bool positive = event->GetEventID() % 2 == 0;
        G4ParticleGun gun(1);
        if (positive) {
            gun.SetParticleDefinition(G4MuonPlus::Definition());
        } else {
            gun.SetParticleDefinition(G4MuonMinus::Definition());
        }
        gun.SetParticleEnergy((250 + 100 * event->GetEventID()) * MeV);
        gun.SetParticlePosition({-130 * mm, 0, 0});
        gun.SetParticleMomentumDirection({1, positive ? 0.16 : -0.16, 0.06});
        gun.GeneratePrimaryVertex(event);
    }
};

nh::Vec3 components(const G4ThreeVector &v, double unit) {
    return {v.x() / unit, v.y() / unit, v.z() / unit};
}

nh::TrackParameters parameters(const G4StepPoint &point) {
    return {.position = components(point.GetPosition(), mm),
            .momentum = components(point.GetMomentum(), GeV),
            .time = point.GetGlobalTime() / ns};
}

// Snapshot values while the step is alive. Geant4 owns and reuses the step.
struct Crossing {
    nh::TrackParameters entry;
    nh::HitInput hit;
};

struct Primary {
    int pdg{};
    double mass{}, charge{};
    nh::TrackParameters origin;
    std::vector<nh::Vec3> path;
    std::vector<Crossing> crossings;

    nh::EventScene scene(int run, int event, const std::optional<std::string> &revision) const {
        const auto runId = std::to_string(run);
        const auto eventId = std::to_string(event);
        nh::EventBuilder builder{runId + "/" + eventId,
                                 {.runNumber = runId, .eventNumber = eventId}};
        if (revision) {
            builder.setDetectorRevision(*revision);
        }
        const auto particle = builder.mcParticles("Beam").add({.pdg = pdg,
                                                               .mass = mass,
                                                               .charge = charge,
                                                               .time = origin.time,
                                                               .momentum = origin.momentum,
                                                               .vertex = origin.position,
                                                               .endpoint = path.back()});
        const auto track = builder.tracks("Transport").add({.charge = charge});
        track.setReference(origin);
        track.setTrajectory(path);
        builder.vertices("Primary").add({origin.position}).addTrack(track);
        const auto hits = builder.hits(readout);
        for (const auto &crossing : crossings) {
            const auto hit = hits.add(crossing.hit);
            hit.setParticle(particle);
            track.addState({.parameters = crossing.entry,
                            .flags = {.measurement = true, .material = true},
                            .hit = hit,
                            .element = crossing.hit.element});
        }
        return builder.finish();
    }
};

class Steps final : public G4UserSteppingAction {
  public:
    Steps(const Telescope &tracker, Primary &primary) : tracker_(tracker), primary_(primary) {}

    void UserSteppingAction(const G4Step *step) override {
        const auto *track = step->GetTrack();
        if (track->GetParentID() != 0) {
            return; // This example records just the primary muon.
        }
        const auto &pre = *step->GetPreStepPoint();
        const auto &post = *step->GetPostStepPoint();
        if (primary_.path.empty()) {
            primary_.pdg = track->GetDefinition()->GetPDGEncoding();
            primary_.mass = pre.GetMass() / GeV;
            primary_.charge = pre.GetCharge() / eplus;
            primary_.origin = parameters(pre);
            primary_.path.push_back(primary_.origin.position);
        }
        primary_.path.push_back(components(post.GetPosition(), mm));
        if (pre.GetPhysicalVolume()->GetLogicalVolume() == tracker_.sensor) {
            const auto copy = static_cast<std::uint64_t>(pre.GetTouchableHandle()->GetCopyNumber());
            primary_.crossings.push_back(
                {parameters(pre),
                 {.position = components((pre.GetPosition() + post.GetPosition()) * 0.5, mm),
                  .element = nh::DetectorElementKey{readout, copy},
                  .time = (pre.GetGlobalTime() + post.GetGlobalTime()) * 0.5 / ns,
                  .energyDeposit = step->GetTotalEnergyDeposit() / GeV}});
        }
    }

  private:
    const Telescope &tracker_;
    Primary &primary_;
};

class Events final : public G4UserEventAction {
  public:
    Events(const Telescope &tracker, nh::EventRecordingWriter &writer, EventClient *viewer)
        : tracker_(tracker), writer_(writer), viewer_(viewer) {}

    void BeginOfEventAction(const G4Event *) override { primary = {}; }

    void EndOfEventAction(const G4Event *event) override {
        auto *manager = G4RunManager::GetRunManager();
        try {
            std::set<std::uint64_t> sensors;
            for (const auto &crossing : primary.crossings) {
                sensors.insert(crossing.hit.element->id);
            }
            if (sensors.size() != 4 || primary.path.size() < 2) {
                throw std::runtime_error("Expected one primary traversing all four sensors");
            }
            const auto scene = primary.scene(manager->GetCurrentRun()->GetRunID(),
                                             event->GetEventID(), tracker_.revision);
            const auto record = nh::encodeEventRecord(scene);
            writer_.appendRecord(record);
            ++count;
            std::cout << "Event " << scene.key() << " crossed " << sensors.size() << " sensors in "
                      << primary.path.size() - 1 << " steps." << std::endl;
            if (viewer_ && viewer_->showRecordAndWait(record) == Action::Stop) {
                manager->AbortRun(true);
            }
        } catch (...) {
            error = std::current_exception();
            manager->AbortRun(true);
        }
    }

    Primary primary;
    std::exception_ptr error;
    std::size_t count{};

  private:
    const Telescope &tracker_;
    nh::EventRecordingWriter &writer_;
    EventClient *viewer_;
};

void simulate(const std::filesystem::path &output, EventClient *viewer) {
    G4Random::setTheSeed(407);
    G4UniformMagField field(G4ThreeVector{0, 0, 1.5 * tesla});
    G4RunManager run;
    auto *tracker = new Telescope;
    auto *physics = new G4VModularPhysicsList;
    physics->SetVerboseLevel(0);
    physics->RegisterPhysics(new G4EmStandardPhysics(0));
    physics->RegisterPhysics(new G4StepLimiterPhysics);
    run.SetUserInitialization(tracker);
    run.SetUserInitialization(physics);
    run.SetUserAction(new Beam);
    nh::EventRecordingWriter writer(output);
    auto *events = new Events(*tracker, writer, viewer);
    run.SetUserAction(events);
    run.SetUserAction(new Steps(*tracker, events->primary));
    run.Initialize();
    auto *fields = G4TransportationManager::GetTransportationManager()->GetFieldManager();
    fields->SetDetectorField(&field);
    fields->CreateChordFinder(&field);
    run.BeamOn(3);

    if (events->error) {
        // A viewer failure may occur after appending the last event.
        // Keep completed records readable without masking the original error.
        if (events->count != 0) {
            try {
                writer.finish();
            } catch (...) {
                // The caller can still try to recover a complete prefix.
            }
        }
        std::rethrow_exception(events->error);
    }
    writer.finish();
    const nh::EventRecording recording(output);
    if (recording.index().size() != events->count || (!viewer && events->count != 3)) {
        throw std::runtime_error("Unexpected event count");
    }
    for (std::size_t i = 0; i < events->count; ++i) {
        const auto scene = recording.read(i);
        if (scene.key() != "0/" + std::to_string(i) ||
            scene.detectorRevision() != tracker->revision ||
            nh::encodeEventRecord(scene) != recording.record(i)) {
            throw std::runtime_error("Different event after replay");
        }
    }
    std::cout << "Verified " << events->count << " events" << std::endl;
}

} // namespace

int main(int argc, char **argv) {
    try {
#ifdef TRACKER_WITH_NHB
        if (argc == 2 && std::string_view(argv[1]) == "--prepare") {
            Telescope tracker;
            tracker.Construct();
            nh::writeNhb(tracker.geometry, directory / "tracker.nhb");
            return 0;
        }
#endif
        std::optional<EventClient> viewer;
        if (argc == 3) {
            const std::string_view input = argv[2];
            int port{};
            const auto end = input.data() + input.size();
            const auto [ptr, error] = std::from_chars(input.data(), end, port);
            if (error != std::errc{} || ptr != end || port < 1 || port > 65535) {
                throw std::invalid_argument("Expected viewer port 1-65535");
            }
            viewer.emplace(port);
        }
        if ((argc != 2 && argc != 3) || std::filesystem::path(argv[1]).extension() != ".nhe") {
            throw std::invalid_argument("Usage: nodehammer_geant4 OUTPUT.nhe [PORT]");
        }
        try {
            simulate(argv[1], viewer ? &*viewer : nullptr);
        } catch (...) {
            if (viewer) {
                try {
                    viewer->finish();
                } catch (...) {
                    // Preserve the simulation or transport failure.
                }
            }
            throw;
        }
        if (viewer) {
            viewer->finish();
        }
    } catch (const std::exception &e) {
        std::cerr << "Geant4 example failed. " << e.what() << '\n';
        return 1;
    }
}
