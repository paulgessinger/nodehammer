#include "web/stage.hpp"

#include "diagnostic_codes.hpp"
#include "diagnostics.hpp"
#include "event/event_crc.hpp"
#include "event/event_json.hpp"
#include "project/pack.hpp"

#include <nlohmann/json.hpp>
#include <nodehammer/diagnostics.hpp>
#include <nodehammer/event_recording.hpp>

#include <algorithm>
#include <cmath>
#include <format>
#include <fstream>
#include <limits>
#include <random>
#include <vector>

namespace nodehammer::web {
namespace {

namespace fs = std::filesystem;

constexpr std::string_view kSidecar = "nh_manifest.json";

std::filesystem::path requireExisting(const std::filesystem::path &p, std::string_view what) {
    std::error_code ec;
    const std::filesystem::path abs = std::filesystem::canonical(p, ec);
    if (ec) {
        throw Error{codes::kFatalWebStage, std::format("{} not found: {}", what, p.string()),
                    p.string()};
    }
    return abs;
}

void writeBytes(const std::filesystem::path &target, std::span<const std::byte> bytes) {
    std::ofstream out(target, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char *>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
    out.close();
    if (!out) {
        throw Error{codes::kFatalWebStage, "cannot write into the staged root", target.string()};
    }
}

// Use the same selection semantics for indexed recordings and JSON maps.
template <typename Entries, typename Key>
std::size_t initialOrdinal(const StageOptions &options, const Entries &entries, Key key) {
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

std::string checkRecording(const StageOptions &options, const fs::path &path, std::uintmax_t size) {
    const EventRecording recording(path);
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
    std::ifstream input(path, std::ios::binary);
    input.seekg(static_cast<std::streamoff>(offset));
    std::vector<std::byte> tail(static_cast<std::size_t>(size - offset));
    if (!input.read(reinterpret_cast<char *>(tail.data()),
                    static_cast<std::streamsize>(tail.size()))) {
        throw Error{codes::kFatalWebStage, "Cannot read event index"};
    }
    return std::format("events-{:08x}.nhe", detail::eventCrc32(tail));
}

void checkJson(const StageOptions &options, const fs::path &path, std::uintmax_t size) {
    std::ifstream input(path, std::ios::binary);
    std::string text(static_cast<std::size_t>(size), '\0');
    if (!input.read(text.data(), static_cast<std::streamsize>(text.size()))) {
        throw Error{codes::kFatalWebStage, "Cannot read JSON event source"};
    }
    std::vector<EventScene> scenes;
    DiagnosticList diags;
    event_json::readEventFile(text, options.event_format, options.event_energy_scale, scenes, diags,
                              event_json::EventCount::Map);
    diagnostics::throwIfErrors(diags, "stage JSON events");
    initialOrdinal(options, scenes, &EventScene::key);
}

// Validate the copy, so a producer changing the input cannot replace a checked
// index with different bytes between validation and publication.
std::string stageEventFile(const StageOptions &options, const std::string &archive) {
    const auto source = requireExisting(options.events, "event source");
    const bool nhe = source.extension() == ".nhe";
    const auto size = fs::file_size(source);
    if (!nhe && (source.extension() != ".json" || size > (64u << 20))) {
        throw Error{codes::kFatalWebStage,
                    "Expected an indexed .nhe recording or JSON up to 64 MiB"};
    }
    if (nhe && (options.event_energy_scale ||
                (options.event_format != "auto" && options.event_format != "nhe"))) {
        throw Error{codes::kFatalWebStage, "NHE recordings require auto or nhe format and use GeV"};
    }
    const auto directory =
        options.target / (".nh-events-" + std::to_string(std::random_device{}()));
    const auto snapshot = directory / "source";
    if (!fs::create_directory(directory)) {
        throw Error{codes::kFatalWebStage, "Cannot stage event source"};
    }
    struct Cleanup {
        const fs::path &directory;
        ~Cleanup() {
            std::error_code ignored;
            fs::remove_all(directory, ignored);
        }
    } cleanup{directory};
    fs::copy_file(source, snapshot);
    if (fs::file_size(snapshot) != size) {
        throw Error{codes::kFatalWebStage, "Event source changed while staging"};
    }
    std::string file = "events.json";
    if (nhe) {
        file = checkRecording(options, snapshot, size);
    } else {
        checkJson(options, snapshot, size);
    }
    if (file == archive) {
        throw Error{codes::kFatalWebStage, "Event source name conflicts with the archive"};
    }
    fs::rename(snapshot, options.target / file);
    return file;
}

nlohmann::json stageEvents(const StageOptions &options, const std::string &archive) {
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
    if (options.events.empty() && !events.empty()) {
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
    if (!options.events.empty()) {
        events["source"] = stageEventFile(options, archive);
    }
    return events;
}

} // namespace

StagedRoot stageRoot(const StageOptions &options) try {
    std::error_code ec;
    if (!std::filesystem::is_directory(options.runtime, ec)) {
        throw Error{codes::kFatalWebStage, "no runtime directory to stage from",
                    options.runtime.string()};
    }
    // create_directories, not create_directory: harmless when the caller already
    // made the directory (the CLI does, with mkdtemp, so that it is 0700 rather
    // than 0755 in a shared /tmp) and correct when it did not.
    std::filesystem::create_directories(options.target, ec);
    if (ec) {
        throw Error{codes::kFatalWebStage, "cannot create the staged root",
                    options.target.string()};
    }

    // The runtime, verbatim. Copied rather than linked: the staged root outlives
    // nothing and may be served after the runtime it came from is gone (a
    // rebuild, an unmounted share), and a dangling symlink serves a 404 that
    // names the wrong problem.
    for (const auto &entry : std::filesystem::directory_iterator(options.runtime)) {
        if (!entry.is_regular_file()) {
            continue;
        }
        std::filesystem::copy_file(entry.path(), options.target / entry.path().filename(),
                                   std::filesystem::copy_options::overwrite_existing, ec);
        if (ec) {
            throw Error{
                codes::kFatalWebStage,
                std::format("cannot stage {}: {}", entry.path().filename().string(), ec.message()),
                entry.path().string()};
        }
    }

    StagedRoot staged{options.target, Posture::Application, {}};

    if (!options.project.empty()) {
        const std::filesystem::path archive = requireExisting(options.project, "project archive");
        staged.archive = archive.filename().string();
        std::filesystem::copy_file(archive, options.target / staged.archive,
                                   std::filesystem::copy_options::overwrite_existing, ec);
        if (ec) {
            throw Error{codes::kFatalWebStage,
                        std::format("cannot stage the archive: {}", ec.message()),
                        archive.string()};
        }
        staged.posture = Posture::Viewer;
    } else if (!options.config.empty() || !options.geometry.empty()) {
        if (options.config.empty() || options.geometry.empty()) {
            throw Error{codes::kFatalWebStage,
                        "--config and --input go together: an archive needs both an entry "
                        "config and the geometry it names"};
        }
        // The same packer `nodehammer project pack` uses, so a root staged on
        // the way to a browser and an archive written to a path are the same
        // bytes rather than two implementations that agree today.
        const project::PackResult packed = project::pack({.importers = options.importers,
                                                          .config = options.config,
                                                          .geometry = options.geometry});
        staged.archive = "project.nhproj";
        writeBytes(options.target / staged.archive, packed.bytes);
        staged.posture = Posture::Viewer;
    }

    nlohmann::json manifest = nlohmann::json::object();
    if (auto events = stageEvents(options, staged.archive); !events.empty()) {
        manifest["events"] = std::move(events);
        staged.posture = Posture::Viewer;
    }

    // The sidecar is the posture. Written last, so a root that fails halfway
    // through never claims to be a publication it does not contain.
    const std::filesystem::path sidecar = options.target / kSidecar;
    if (staged.posture == Posture::Viewer) {
        std::string title = options.title;
        if (title.empty()) {
            title = std::format("nodehammer — {}", staged.archive);
        }
        manifest["title"] =
            staged.archive.empty() && options.title.empty() ? "nodehammer events" : title;
        if (!staged.archive.empty()) {
            manifest["archive"] = staged.archive;
            manifest["lock"] = true;
        }
        std::ofstream out(sidecar, std::ios::trunc);
        out << manifest.dump(2) << '\n';
        out.close();
        if (!out) {
            throw Error{codes::kFatalWebStage, "cannot write the sidecar", sidecar.string()};
        }
    } else {
        // Application mode is the *absence* of a sidecar, so a stale one from a
        // previous stage into this directory would silently change the posture.
        std::filesystem::remove(sidecar, ec);
    }

    return staged;
} catch (const fs::filesystem_error &e) {
    throw Error{codes::kFatalWebStage, e.what(), e.path1().string()};
} catch (const nlohmann::json::exception &e) {
    throw Error{codes::kFatalWebStage, e.what(), "web manifest"};
}

} // namespace nodehammer::web
