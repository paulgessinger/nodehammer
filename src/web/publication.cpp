#include "web/publication.hpp"

#include "diagnostic_codes.hpp"
#include "diagnostics.hpp"
#include "event/event_crc.hpp"
#include "event/event_json.hpp"

#include <nlohmann/json.hpp>
#include <nodehammer/diagnostics.hpp>

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <vector>

namespace nodehammer::web {
namespace {

// Use the same selection semantics for indexed recordings and JSON maps.
template <typename Entries, typename Key>
std::size_t initialOrdinal(const PublicationEvents &options, const Entries &entries, Key key) {
    if (entries.empty()) {
        throw Error{codes::kFatalWebStage, "Cannot publish an empty recording"};
    }
    if (!options.initialEvent.empty()) {
        const auto it = std::ranges::find(entries, options.initialEvent, key);
        if (it == entries.end()) {
            throw Error{codes::kFatalWebStage, "Event key not found", options.initialEvent};
        }
        if (std::ranges::find(it + 1, entries.end(), options.initialEvent, key) != entries.end()) {
            throw Error{codes::kFatalWebStage, "Ambiguous event key, select an ordinal",
                        options.initialEvent};
        }
        return static_cast<std::size_t>(it - entries.begin());
    }
    const auto index = options.event_index.value_or(0);
    if (index >= entries.size()) {
        throw Error{codes::kFatalWebStage, "Event index out of range"};
    }
    return index;
}

nlohmann::json eventManifest(const PublicationEvents &options) {
    nlohmann::json events = nlohmann::json::object();
    if (options.event_index && !options.initialEvent.empty()) {
        throw Error{codes::kFatalWebStage, "Choose either an event key or an event index"};
    }
    if (options.event_index) {
        events["initialIndex"] = *options.event_index;
    }
    if (!options.initialEvent.empty()) {
        events["initialEvent"] = options.initialEvent;
    }
    if (options.event_format != "auto") {
        events["format"] = options.event_format;
    }
    if (options.event_energy_scale) {
        const double scale = *options.event_energy_scale;
        if (!std::isfinite(scale) || scale <= 0.) {
            throw Error{codes::kFatalWebStage, "Event energy scale must be finite and positive"};
        }
        events["energyScale"] = scale;
    }
    if (options.source.empty() && !events.empty()) {
        throw Error{codes::kFatalWebStage,
                    "Event selection and format options require an event file"};
    }
    // A live display can specify a detector scale before it has any events.
    if (options.event_world_scale) {
        const double scale = *options.event_world_scale;
        if (!std::isfinite(scale) || scale < std::numeric_limits<float>::min() ||
            scale > std::numeric_limits<float>::max()) {
            throw Error{codes::kFatalWebStage, "Event world scale must be a positive finite float"};
        }
        events["worldScale"] = scale;
    }
    if (!options.source.empty()) {
        events["source"] = options.source;
    }
    return events;
}

} // namespace

std::string publicationManifest(std::string_view archive, bool lock,
                                const PublicationEvents &events, std::string_view title,
                                std::string_view view_defaults) {
    auto options = eventManifest(events);
    if (archive.empty() && options.empty()) {
        return {};
    }
    nlohmann::json manifest = nlohmann::json::object();
    if (!options.empty()) {
        manifest["events"] = std::move(options);
    }
    if (!archive.empty()) {
        manifest["archive"] = archive;
        manifest["lock"] = lock;
    }
    if (!title.empty()) {
        manifest["title"] = title;
    } else {
        manifest["title"] =
            archive.empty() ? "nodehammer events" : std::format("nodehammer — {}", archive);
    }
    if (!view_defaults.empty()) {
        manifest["defaults"] = nlohmann::json::parse(view_defaults);
    }
    return manifest.dump(2) + '\n';
}

std::string publicationFileName(std::uint64_t size, const EventRecording::ReadAt &read, bool nhe,
                                const PublicationEvents &options) {
    if (nhe) {
        if (options.event_energy_scale ||
            (options.event_format != "auto" && options.event_format != "nhe")) {
            throw Error{codes::kFatalWebStage,
                        "NHE recordings require auto or nhe format and use GeV"};
        }
        const EventRecording recording(size, read);
        const auto first = initialOrdinal(options, recording.index(), &EventIndexEntry::key);
        // Validate the event the browser will open. Other records are still lazy.
        (void)recording.read(first);
        // The checked index includes a checksum for each record, so a new run gets
        // a distinct URL without reading the whole recording into memory.
        const auto &last = recording.index().back();
        const auto offset = last.offset + last.length;
        if (offset > size || size - offset > maxEventIndexSize + eventFooterSize) {
            throw Error{codes::kFatalWebStage, "Event source changed while staging"};
        }
        const auto tail = read(offset, static_cast<std::size_t>(size - offset));
        return std::format("events-{:08x}.nhe", detail::eventCrc32(tail));
    }
    if (size == 0 || size > (64u << 20)) {
        throw Error{codes::kFatalWebStage, "Expected a JSON map up to 64 MiB"};
    }
    const auto bytes = read(0, static_cast<std::size_t>(size));
    const std::string_view text(reinterpret_cast<const char *>(bytes.data()), bytes.size());
    std::vector<EventScene> scenes;
    DiagnosticList diags;
    event_json::readEventFile(text, options.event_format, options.event_energy_scale, scenes, diags,
                              event_json::EventCount::Map);
    diagnostics::throwIfErrors(diags, "stage JSON events");
    initialOrdinal(options, scenes, &EventScene::key);
    return std::format("events-{:08x}.json", detail::eventCrc32(bytes));
}

std::string publicationFileName(std::span<const std::byte> bytes, bool nhe,
                                const PublicationEvents &events) {
    return publicationFileName(
        bytes.size(),
        [bytes](std::uint64_t offset, std::size_t length) {
            if (offset > bytes.size() || length > bytes.size() - offset) {
                throw Error{codes::kFatalWebStage, "Short event source"};
            }
            const auto part = bytes.subspan(static_cast<std::size_t>(offset), length);
            return std::vector<std::byte>(part.begin(), part.end());
        },
        nhe, events);
}

} // namespace nodehammer::web
