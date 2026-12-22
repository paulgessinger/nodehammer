#include <viewer/event_source.hpp>

#include "diagnostic_codes.hpp"

#include <nodehammer/edm4hep_json.hpp>
#include <nodehammer/event_builder.hpp>
#include <nodehammer/phoenix_json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <span>
#include <string>
#include <utility>

namespace nodehammer::viewer {

void EventView::select(std::optional<EventSelection> picked) {
    fields = picked ? inspectEvent(current, *picked) : EventFields{};
    current.selection = picked;
}

void EventView::clearHiddenSelection() {
    if (!current.selection) {
        return;
    }
    const auto [index_in_view, row] = *current.selection;
    const auto &layer = current.layers.at(index_in_view);
    if (layer.visible) {
        if (!layer.has_energy) {
            return;
        }
        // Instances retain source order, even when some rows were skipped.
        // Avoid scanning a full calorimeter on every threshold change.
        for (const auto &batch : layer.batches) {
            const auto it = std::ranges::lower_bound(batch.instances, row, {}, &EventInstance::row);
            if (it != batch.instances.end() && it->row == row &&
                std::abs(it->energy) >= layer.energy_cut) {
                return;
            }
        }
    }
    select(std::nullopt);
}

EventRenderData EventView::prepare(std::size_t next, const EventDisplayOptions &options) {
    auto result = prepareEvent(source.events.at(next), options);
    // Keep only presentation settings across gaps in collection coverage.
    for (const auto &layer : current.layers) {
        styles_.insert_or_assign({layer.kind, layer.name},
                                 LayerStyle{layer.visible, layer.color, layer.energy_cut});
    }
    for (auto &layer : result.layers) {
        const auto it = styles_.find({layer.kind, layer.name});
        if (it != styles_.end()) {
            layer.visible = it->second.visible;
            layer.color = it->second.color;
            layer.energy_cut = it->second.energy_cut;
        }
    }
    return result;
}

EventSource loadEvents(std::string_view json, std::string_view format, double energy_scale) {
    if (format == "phoenix") {
        auto result = fromPhoenixJson(json, {.energyToGeV = energy_scale});
        if (result.events.empty()) {
            throw Error(codes::kFatalPhoenixJson, "No events in Phoenix JSON");
        }
        return {std::move(result.events), std::move(result.diags)};
    }
    if (format == "edm4hep") {
        if (energy_scale != 1.0) {
            throw Error(codes::kFatalEdm4hepJson, "EDM4hep energies are already in GeV");
        }
        auto result = fromEdm4hepJson(json);
        if (result.events.empty()) {
            throw Error(codes::kFatalEdm4hepJson, "No events in EDM4hep JSON");
        }
        return {std::move(result.events), std::move(result.diags)};
    }
    throw Error(codes::kFatalImportFormatUnknown, "Unknown event format", format);
}

namespace {

// Nominal barrel radii in odd.nhb.zst, converted from cm to mm. Synthetic
// points represent layer crossings without claiming a particular sensor ID.
constexpr std::array kPixels{34., 70., 116., 172.};
constexpr std::array kStrips{260., 360., 500., 660., 820., 1020.};
constexpr double kEcal = 1250.;

// This example producer owns the samples and directions. The viewer itself
// never assumes a magnetic field or fits a curve to the hit positions.
struct DemoTrack {
    double phi, dz_ds, signed_radius, shower_energy;

    TrackParameters at(double radius) const {
        const double bend = std::asin(radius / (2. * signed_radius));
        const double arc = 2. * signed_radius * bend;
        const double tangent = phi + 2. * bend;
        return {
            .position = {radius * std::cos(phi + bend), radius * std::sin(phi + bend), dz_ds * arc},
            .direction = Vec3{std::cos(tangent), std::sin(tangent), dz_ds}};
    }
};

void addShower(EventBuilder &event, const Vec3 &impact, double energy) {
    const double phi = std::atan2(impact[1], impact[0]);
    auto cells = event.caloCells("ECal deposits");
    auto cluster = event.caloClusters("Showers").add({
        .energy = energy,
        .display = {.side = 88., .length = 60. + 4. * energy},
        .position = Vec3{1450. * std::cos(phi), 1450. * std::sin(phi), impact[2]},
    });
    // A compact core and a less certain fringe. A small negative pedestal
    // leaves signed cells at the corners for exercising the absolute cut.
    for (int i = -2; i <= 2; ++i) {
        for (int j = -2; j <= 2; ++j) {
            const double angle = phi + 0.04 * i;
            const double d2 = i * i + j * j;
            const auto cell = cells.add({
                .energy = 0.22 * energy * std::exp(-0.7 * d2) - 0.025,
                .position =
                    Vec3{1300. * std::cos(angle), 1300. * std::sin(angle), impact[2] + 52. * j},
            });
            cluster.addCell(cell, d2 <= 2. ? 1. : 0.5);
        }
    }
}

EventScene collision(const std::string &number, std::span<const DemoTrack> seeds, double jet_phi) {
    EventBuilder event{"demo/" + number, {.runNumber = "1", .eventNumber = number}};
    const auto origin = event.vertices("Interaction point").add({});
    const auto tracks = event.tracks("Barrel tracks");
    const auto pixels = event.hits("Pixel hits");
    const auto strips = event.hits("Strip hits");
    for (const auto &seed : seeds) {
        const auto track = tracks.add({.charge = seed.signed_radius > 0. ? -1. : 1.});
        origin.addTrack(track);
        track.setReference(seed.at(0.));
        const auto crossing = [&](const HitCollection &hits, double radius) {
            const auto state = seed.at(radius);
            const auto hit = hits.add({.position = state.position});
            track.addState({.parameters = state,
                            .flags = {.measurement = true, .material = true},
                            .hit = hit});
        };
        for (const auto r : kPixels) {
            crossing(pixels, r);
        }
        for (const auto r : kStrips) {
            crossing(strips, r);
        }
        std::array<Vec3, 49> path;
        for (std::size_t i = 0; i < path.size(); ++i) {
            const double fraction = static_cast<double>(i) / static_cast<double>(path.size() - 1);
            path[i] = seed.at(kEcal * fraction).position;
        }
        track.setTrajectory(path);
        if (seed.shower_energy > 0.) {
            addShower(event, path.back(), seed.shower_energy);
        }
    }
    event.jets("Jets").add({.direction = {.phi = jet_phi, .eta = 0.3}, .energy = 45.});
    return event.finish();
}

} // namespace

EventSource demoEvents() {
    constexpr DemoTrack first[]{
        {0.12, 0.18, 1050., 16.},  {0.31, 0.30, -1600., 10.}, {0.48, -0.25, 850., 0.},
        {0.62, -0.43, -830., 0.},  {1.52, 0.55, 1160., 8.},   {2.47, -0.32, -1450., 18.},
        {2.82, -0.34, 950., 11.},  {3.02, 0.12, -850., 0.},   {3.22, -0.09, -2100., 9.},
        {3.62, 0.44, 1450., 0.},   {4.45, -0.16, 910., 14.},  {4.81, 0.38, 780., 0.},
        {5.02, -0.60, -960., 12.}, {5.41, 0.11, -880., 0.},
    };
    constexpr DemoTrack second[]{
        {0.84, 0.36, 1850., 21.},   {1.02, -0.41, -1020., 0.}, {1.36, 0.61, 770., 13.},
        {3.86, -0.52, -1900., 19.}, {4.10, 0.25, 1100., 0.},   {4.35, -0.21, 840., 15.},
    };
    return {{collision("1", first, 0.34), collision("2", second, 1.04)}, {}};
}

} // namespace nodehammer::viewer
