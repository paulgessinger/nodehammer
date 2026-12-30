#include "web/stage.hpp"

#include "diagnostic_codes.hpp"
#include "project/pack.hpp"
#include "viewer/archive_project_fs.hpp"
#include "web/publication.hpp"
#include "web/runtime_locator.hpp"

#include <nlohmann/json.hpp>
#include <nodehammer/diagnostics.hpp>
#include <nodehammer/event_recording.hpp>

#include <algorithm>
#include <cctype>
#include <format>
#include <fstream>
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

// Validate the copy, so a producer changing the input cannot replace a checked
// index with different bytes between validation and publication.
std::string stageRecordingAndManifest(const StageOptions &options, const std::string &archive,
                                      PublicationEvents events) {
    const auto source = requireExisting(options.events, "event source");
    auto ext = source.extension().string();
    std::ranges::transform(ext, ext.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    const bool nhe = ext == ".nhe";
    const auto size = fs::file_size(source);
    if (!nhe && (ext != ".json" || size > (64u << 20))) {
        throw Error{codes::kFatalWebStage,
                    "Expected an indexed .nhe recording or JSON up to 64 MiB"};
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
    std::ifstream input(snapshot, std::ios::binary);
    const auto file = publicationFileName(
        size,
        [&input](std::uint64_t offset, std::size_t length) {
            std::vector<std::byte> bytes(length);
            input.seekg(static_cast<std::streamoff>(offset));
            if (!input.read(reinterpret_cast<char *>(bytes.data()),
                            static_cast<std::streamsize>(length))) {
                throw Error{codes::kFatalWebStage, "Cannot read event source"};
            }
            return bytes;
        },
        nhe, events);
    input.close();
    if (file == archive) {
        throw Error{codes::kFatalWebStage, "Event source name conflicts with the archive"};
    }
    // Validate all sidecar settings before exposing even the new recording.
    events.source = file;
    const auto manifest = publicationManifest(archive, options.lock, events, options.title);
    fs::rename(snapshot, options.target / file);
    return manifest;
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
        if (!entry.is_regular_file() ||
            !std::ranges::contains(kRuntimeFiles, entry.path().filename().string())) {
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

    PublicationEvents events{.initialEvent = options.initialEvent,
                             .event_index = options.event_index,
                             .event_world_scale = options.event_world_scale,
                             .event_energy_scale = options.event_energy_scale,
                             .event_format = options.event_format};
    if (!options.archive_bytes.empty()) {
        staged.archive = options.archive_name;
        if (!staged.archive.ends_with(".nhproj") ||
            std::filesystem::path(staged.archive).filename() != staged.archive) {
            throw Error{codes::kFatalWebStage, "Invalid project name"};
        }
        writeBytes(options.target / staged.archive, options.archive_bytes);
    } else if (!options.project.empty()) {
        const std::filesystem::path archive = requireExisting(options.project, "project archive");
        staged.archive = archive.filename().string();
        std::filesystem::copy_file(archive, options.target / staged.archive,
                                   std::filesystem::copy_options::overwrite_existing, ec);
        if (ec) {
            throw Error{codes::kFatalWebStage,
                        std::format("cannot stage the archive: {}", ec.message()),
                        archive.string()};
        }
        if (!events.event_world_scale) {
            const viewer::ArchiveProjectFs project(options.target / staged.archive);
            events.event_world_scale = project.manifest().world_scale;
        }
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
        if (!events.event_world_scale) {
            events.event_world_scale = packed.world_scale;
        }
    }

    const auto manifest =
        options.events.empty()
            ? publicationManifest(staged.archive, options.lock, events, options.title)
            : stageRecordingAndManifest(options, staged.archive, events);
    const std::filesystem::path sidecar = options.target / kSidecar;
    if (!manifest.empty()) {
        staged.posture = Posture::Viewer;
        std::ofstream out(sidecar, std::ios::trunc);
        out << manifest;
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
