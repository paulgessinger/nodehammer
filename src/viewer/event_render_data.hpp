#pragma once

#include <nodehammer/event_scene.hpp>

#include <cstddef>
#include <glm/glm.hpp>
#include <optional>
#include <string>
#include <vector>

namespace nodehammer::viewer {

// Canonical solids occupy [-0.5, 0.5] along each local axis. The cylinder
// and cone run along +Z, with the cone tip at the negative end.
enum class EventShape { Box, Sphere, Cylinder, Cone };
enum class EventKind {
    Hit,
    Track,
    Vertex,
    Cell,
    Cluster,
    PlanarCell,
    IrregularCell,
    Jet,
    CaloContribution,
    MissingEnergy,
    Muon,
    Electron,
    Photon,
    ReconstructedParticle,
    MCParticle
};

struct EventInstance {
    glm::mat4 transform{1.f};
    std::size_t row{};
    float energy{}; // signed GeV
};

struct EventBatch {
    EventShape shape{};
    std::vector<EventInstance> instances;
};

struct EventLayer {
    EventKind kind{};
    std::string name;
    std::size_t collection{}; // index within this kind in the source event
    std::size_t rows{};
    std::size_t drawable_rows{};
    bool inspect_only{}; // typed collection without a drawing layer
    bool visible{true};
    glm::vec3 color{1.f};
    bool has_energy{};
    float energy_cut{}; // minimum absolute energy in GeV
    std::vector<EventBatch> batches;
};

struct EventSelection {
    std::size_t layer{}, row{};
    bool operator==(const EventSelection &) const = default;
};

struct EventRenderData {
    EventScene source;
    std::vector<EventLayer> layers;
    std::optional<EventSelection> selection;
    glm::vec3 min{}, max{};
    std::size_t instance_count{};
    bool has_elements{};
};

// Display policy only. Distances in detector-world mm, energies in GeV.
struct EventDisplayOptions {
    float world_scale{1.f}; // detector world units per mm (0.1 for DD4hep/TGeo)
    float barrel_radius{1800.f};
    float endcap_z{3600.f};
    float hit_diameter{22.f};
    float track_diameter{9.f};
    float cell_side{40.f};
    float cluster_side{95.f};
    float length_per_gev{30.f};
    float cell_cut{};
    bool operator==(const EventDisplayOptions &) const = default;
};

[[nodiscard]] EventRenderData prepareEvent(const EventScene &event,
                                           const EventDisplayOptions &options = {});
[[nodiscard]] const char *eventKindName(EventKind kind);

} // namespace nodehammer::viewer
