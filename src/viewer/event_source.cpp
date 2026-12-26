#include <viewer/event_outlines.hpp>
#include <viewer/event_source.hpp>

#include "detail/file_io.hpp"
#include "event/event_json.hpp"
#include <fstream>

#include <nodehammer/event_builder.hpp>
#include <nodehammer/event_io.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>

namespace nodehammer::viewer {

std::size_t EventSource::size() const {
    if (browser) {
        return browser->index.size();
    }
    return recording ? recording->index().size() : events.size();
}

std::string EventSource::key(std::size_t i) const {
    if (browser) {
        return browser->index.at(i).key;
    }
    return recording ? recording->index().at(i).key : events.at(i).key();
}

std::size_t EventSource::find(std::string_view wanted, std::optional<std::size_t> position) const {
    if (position) {
        if (*position >= size() || (!wanted.empty() && key(*position) != wanted)) {
            throw Error(codes::kFatalCliUsage, "No matching event ordinal",
                        std::to_string(*position));
        }
        return *position;
    }
    if (wanted.empty() && size()) {
        return 0;
    }
    std::optional<std::size_t> found;
    for (std::size_t i = 0; i < size(); ++i) {
        if (key(i) == wanted) {
            if (found) {
                throw Error(codes::kFatalCliUsage, "Ambiguous event key, select an ordinal",
                            wanted);
            }
            found = i;
        }
    }
    if (!found) {
        throw Error(codes::kFatalCliUsage, "No matching event", wanted);
    }
    return *found;
}

EventScene EventSource::read(std::size_t i) const {
    if (browser) {
        if (ordinal != i) {
            throw Error(codes::kFatalEventRecording, "Event has not arrived");
        }
        return events.at(0);
    }
    return recording ? recording->read(i) : events.at(i);
}

void EventView::select(std::optional<EventSelection> picked) {
    fields = picked ? inspectEvent(current, *picked) : EventFields{};
    current.selection = picked;
    reset_inspector_scroll = true;
    track_state = picked ? inspectTrackState(current, *picked, 0) : std::nullopt;
}

void EventView::selectState(std::size_t state_index) {
    if (current.selection && track_state && state_index < track_state->count &&
        state_index != track_state->index) {
        track_state = inspectTrackState(current, *current.selection, state_index);
    }
}

void EventView::clearHiddenSelection() {
    if (current.selection && !eventRowVisible(current, *current.selection)) {
        select(std::nullopt);
    }
}

EventRenderData EventView::prepare(std::size_t next, const EventDisplayOptions &options) {
    return prepare(source, next, options);
}

EventRenderData EventView::prepare(const EventSource &candidate, std::size_t next,
                                   const EventDisplayOptions &options) {
    auto result = prepareEvent(candidate.read(next), options);
    applyStyles(result);
    return result;
}

void EventView::applyStyles(EventRenderData &result) {
    result.style = current.style;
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
}

EventSource openEventPath(const std::filesystem::path &path, std::string_view format,
                          std::optional<double> energy_scale) {
    if (format == "auto" || format == "nhe") {
        std::ifstream file(path, std::ios::binary | std::ios::ate);
        const auto size = file.tellg();
        std::array<char, 4> tag{};
        file.seekg(0);
        const bool binary =
            format == "nhe" || path.extension() == ".nhe" ||
            (file.read(tag.data(), tag.size()) && (std::string_view{tag.data(), 4} == "NHE1" ||
                                                   std::string_view{tag.data(), 4} == "NHI1"));
        if (binary && size >= std::streamoff(eventFooterSize)) {
            file.seekg(-std::streamoff(eventFooterSize), std::ios::end);
            if (file.read(tag.data(), tag.size()) &&
                std::string_view{tag.data(), tag.size()} == "NHT1") {
                if (energy_scale) {
                    throw Error(codes::kFatalCliUsage, "NHE energies are already in GeV");
                }
                EventSource source;
                source.recording = std::make_shared<EventRecording>(path);
                return source;
            }
        }
        // Never load an interrupted multi-event recording as one raw record.
        std::array<char, eventRecordHeaderSize> header{};
        file.seekg(0);
        if (file.read(header.data(), header.size()) && binary) {
            if (std::streamoff(eventRecordSize(std::as_bytes(std::span{header}))) != size) {
                throw Error(codes::kFatalEventRecording, "Missing NHE footer or truncated event");
            }
        }
    }
    std::vector<std::byte> bytes;
    try {
        bytes = nodehammer::detail::file_io::readFile(path);
    } catch (const std::runtime_error &error) {
        throw Error(codes::kFatalCliFileOpen, error.what(), path.string());
    }
    return loadEvents({reinterpret_cast<const char *>(bytes.data()), bytes.size()}, format,
                      energy_scale);
}

EventSource loadEvents(std::string_view json, std::string_view format,
                       std::optional<double> energy_scale) {
    EventSource source;
    const bool indexed =
        json.size() >= eventFooterSize && json.substr(json.size() - eventFooterSize, 4) == "NHT1";
    if (format == "nhe" ||
        (format == "auto" && (json.starts_with("NHE1") || json.starts_with("NHI1")))) {
        if (energy_scale) {
            throw Error(codes::kFatalCliUsage, "NHE energies are already in GeV");
        }
        const auto bytes = std::as_bytes(std::span{json});
        if (!indexed) {
            source.events.push_back(decodeEventRecord(bytes));
        } else {
            // An archive member already lives in memory. Keep an immutable
            // copy because ProjectFs may replace its backing storage.
            auto buffer = std::make_shared<std::vector<std::byte>>(bytes.begin(), bytes.end());
            source.recording = std::make_shared<EventRecording>(
                buffer->size(), [buffer](std::uint64_t offset, std::size_t n) {
                    if (offset > buffer->size() || n > buffer->size() - offset) {
                        throw Error(codes::kFatalEventRecording, "Invalid NHE slice");
                    }
                    auto slice = std::span{*buffer}.subspan(static_cast<std::size_t>(offset), n);
                    return std::vector<std::byte>(slice.begin(), slice.end());
                });
        }
        return source;
    }
    if (format == "auto") {
        const auto start =
            json.find_first_not_of(" \r\n\t", json.starts_with("\xef\xbb\xbf") ? 3 : 0);
        if (start != std::string_view::npos && json[start] == '<') {
            format = "jivexml";
        }
    }
    if (format == "auto") {
        event_json::readEventFile(json, format, energy_scale, source.events, source.diags,
                                  event_json::EventCount::Map);
    } else {
        if (energy_scale && format != "phoenix") {
            throw Error(codes::kFatalCliUsage, "Only Phoenix accepts an energy scale");
        }
        auto decoded = fromEventData(json, format, {.energyToGeV = energy_scale.value_or(1.)});
        source.events = std::move(decoded.events);
        source.diags = std::move(decoded.diags);
    }
    return source;
}

EventSource loadSingleEvent(std::string_view json, std::string_view format,
                            std::optional<double> energy_scale) {
    EventSource source;
    if (format == "nhe") {
        source.events.push_back(decodeEventRecord(std::as_bytes(std::span{json})));
        return source;
    }
    event_json::readEventFile(json, format, energy_scale, source.events, source.diags,
                              event_json::EventCount::Single);
    return source;
}

namespace {

// Nominal barrel radii in odd.nhb.zst, converted from cm to mm. Synthetic
// points represent layer crossings without claiming a particular sensor ID.
constexpr std::array kPixels{34., 70., 116., 172.};
constexpr std::array kStrips{260., 360., 500., 660., 820., 1020.};
constexpr double kEcal = 1250.;

// This producer supplies samples and directions. Explicit samples take
// precedence over the viewer's fitted-state and initial-parameter paths.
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

// Synthetic readout IDs for the checked-in ODD fixture. The positions are
// in mm. The two barrel measurements share a sensor, not a channel.
EventScene sensorExample() {
    EventBuilder event{"demo/sensors", {.runNumber = "1", .eventNumber = "3"}};
    const auto barrel = event.hits("Barrel pixels");
    const auto endcap = event.hits("Endcap pixels");
    const Vec3 first{32.51222, -2.69750, -482.25};
    const Vec3 last{76., 0., -615.6};
    const auto hit = barrel.add({.position = first,
                                 .element = DetectorElementKey{"demo.pixel", 42},
                                 .channelId = "9007199254740993"});
    barrel.add({.position = Vec3{31.97352, 1.77014, -460.75},
                .element = DetectorElementKey{"demo.pixel", 42},
                .channelId = "9007199254740994"});
    barrel.add({.element = DetectorElementKey{"demo.pixel", 43}});
    const auto disk =
        endcap.add({.position = last, .element = DetectorElementKey{"demo.endcap", 7}});
    endcap.add({.position = Vec3{73.41036, 19.67025, -616.8},
                .element = DetectorElementKey{"demo.endcap", 8}});
    endcap.add({.element = DetectorElementKey{"demo.endcap", 6}});
    const auto track = event.tracks("Linked track").add();
    track.addState({.parameters = TrackParameters{.position = first},
                    .flags = {.measurement = true},
                    .hit = hit});
    track.addHit(disk);
    track.setTrajectory(std::array{first, last});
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
    // Fingerprint the exact compressed fixture. No external event file or
    // detector name can opt into these synthetic source ordinals.
    auto detector = std::make_shared<EventDetector>(EventDetector{0x1dc9407b4584e87aULL,
                                                                  0.1f,
                                                                  {{{"demo.pixel", 42}, 5255},
                                                                   {{"demo.pixel", 43}, 5259},
                                                                   {{"demo.endcap", 6}, 100},
                                                                   {{"demo.endcap", 7}, 8},
                                                                   {{"demo.endcap", 8}, 12}}});
    return {{collision("1", first, 0.34), collision("2", second, 1.04), sensorExample()},
            {},
            std::move(detector)};
}

} // namespace nodehammer::viewer
