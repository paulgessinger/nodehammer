#pragma once

#include <nodehammer/event_scene.hpp>

#include <cstddef>
#include <glm/glm.hpp>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace nodehammer::viewer {

class CaloProjection;

// Canonical solids occupy [-0.5, 0.5] along each local axis. The cylinder
// and cone run along +Z, with the cone tip at the negative end.
enum class EventShape { Box, Sphere, Cylinder, Cone, Ring, Count };
inline constexpr double kRingInnerRadius = 0.42;
enum class EventVisibility { All, Selected, Hidden };
enum class TrackColor { Collection, Charge, Momentum };
enum class TrackPathKind;

// Changing tower dimensions requires rebuilding the event instances.
enum class CaloQuantity { Energy, TransverseEnergy };
enum class CaloScale { Linear, SquareRoot, Logarithmic, Asinh };
enum class CaloDirection { Outward, Centered };

struct CaloStyle {
    CaloQuantity quantity{CaloQuantity::Energy};
    CaloScale scale{CaloScale::Asinh};
    CaloDirection direction{CaloDirection::Outward};
    float length_per_gev{30.f};
    float max_length{1800.f}; // mm
    bool use_detector{true};
    bool operator==(const CaloStyle &) const = default;
};

// Live controls. These require neither a new event nor a GPU re-upload.
struct EventStyle {
    EventVisibility hits{EventVisibility::All};
    EventVisibility states{EventVisibility::Selected};
    bool isolate_track{};
    float hit_scale{1.f}, track_scale{1.f};
    float hit_opacity{1.f}, track_opacity{1.f};
    float min_hit_pixels{3.f}, min_track_pixels{1.5f};
    TrackColor track_color{TrackColor::Collection};
};

struct EventBatchStyle {
    EventVisibility visibility{EventVisibility::All};
    float scale{1.f}, min_pixels{}, opacity{1.f};
};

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
    bool state_markers{};
};

struct TrackDisplay {
    TrackPathKind path{};
    float charge_sign{};
    float log_momentum{}; // log10(p / GeV) clamped to [-1, 2], or -2 when unknown
};

struct EventBounds {
    glm::vec3 min{}, max{};
};

struct EventLayer {
    EventKind kind{};
    std::string name;
    std::size_t collection{}; // index within this kind in the source event
    std::size_t rows{};
    std::size_t drawable_rows{};
    bool inspect_only{};  // source-only collection or arrow collection with no drawable rows
    EventBounds bounds{}; // valid once the layer has at least one instance
    bool visible{true};
    glm::vec3 color{1.f};
    bool has_energy{};
    float energy_cut{}; // minimum absolute energy in GeV
    std::vector<EventBatch> batches;
    std::vector<TrackDisplay> tracks; // one entry per track row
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
    bool has_scaled_towers{};
    bool has_projected_towers{};
    EventStyle style{};
    float world_scale{1.f};
    float field_z{2.f};
    bool all_states{};
    CaloStyle calo{};
    std::shared_ptr<const CaloProjection> projection;
    std::size_t surface_towers{}, fallback_towers{};
    bool projection_mismatch{};

    [[nodiscard]] EventBatchStyle batchStyle(std::size_t layer, const EventBatch &batch) const;
    [[nodiscard]] EventVisibility rowVisibility(std::size_t layer) const;
    // Frame enabled layers. Keep the full event bounds for depth clipping.
    [[nodiscard]] std::optional<EventBounds> visibleLayerBounds() const;
};

// Display policy only. Distances in detector-world mm, energies in GeV.
struct EventDisplayOptions {
    float world_scale{1.f}; // detector world units per mm (0.1 for DD4hep/TGeo)
    float barrel_radius{1800.f};
    float endcap_z{3600.f};
    float hit_diameter{2.5f};
    float track_diameter{1.f};
    float vertex_diameter{39.6f};
    float cell_side{40.f};
    float cluster_side{95.f};
    float cell_cut{};
    float field_z{2.f}; // uniform axial field in tesla, initial-only display paths
    bool all_states{};
    CaloStyle calo{};
    std::shared_ptr<const CaloProjection> projection{};
    bool operator==(const EventDisplayOptions &) const = default;
};

[[nodiscard]] EventRenderData prepareEvent(const EventScene &event,
                                           const EventDisplayOptions &options = {});
[[nodiscard]] const char *eventKindName(EventKind kind);

} // namespace nodehammer::viewer
