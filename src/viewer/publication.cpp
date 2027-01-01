#include "publication.hpp"

#include "app_state.hpp"
#include "archive_project_fs.hpp"
#include "event_file.hpp"

#ifndef __EMSCRIPTEN__
#include "web/runtime_locator.hpp"
#include "web/stage.hpp"

#include <random>
#include <stdexcept>
#endif

#include <algorithm>

namespace nodehammer::viewer {

bool canDownloadPublishedCopy(const ArchiveProjectFs &archive, bool fetch_pending) {
    return !fetch_pending && archive.provenance() == ArchiveProjectFs::Provenance::Remote &&
           !archive.isBound() && archive.status() == ProjectFsStatus::Ready;
}

std::vector<std::string> archiveEventFiles(const ArchiveProjectFs &archive) {
    auto keys = archive.fileKeys();
    std::erase_if(keys, [](const auto &key) { return !mayContainEvents(key); });
    return keys;
}

#ifndef __EMSCRIPTEN__
void publishNative(std::span<const std::byte> archive, const std::filesystem::path &target,
                   const std::filesystem::path &recording, const web::PublicationEvents &events,
                   bool lock, const std::filesystem::path &runtime) {
    namespace fs = std::filesystem;
    if ((archive.empty() && recording.empty()) || target.empty()) {
        throw std::runtime_error("Choose a project or recording and an output folder.");
    }
    const auto candidates = web::walkLadder({.explicitDir = runtime});
    if (candidates.empty() || !candidates.back().rejection.empty()) {
        const auto reason =
            candidates.empty() ? std::string{"Runtime unavailable"} : candidates.back().rejection;
        throw std::runtime_error(reason + ". Choose a matching build in Web runtime folder.");
    }
    fs::create_directories(target);
    if (!fs::is_empty(target)) {
        throw std::runtime_error("Choose a new or empty output folder.");
    }

    // Stage under the destination so even a multi-GB recording moves without a
    // second copy. Failed validation leaves an empty folder ready for retry.
    const auto scratch = target / (".nh-publish-" + std::to_string(std::random_device{}()));
    if (!fs::create_directory(scratch)) {
        throw std::runtime_error("Could not create a temporary publication folder.");
    }
    struct Cleanup {
        const fs::path &path;
        ~Cleanup() {
            std::error_code ignored;
            fs::remove_all(path, ignored);
        }
    } cleanup{scratch};

    const auto staged = web::stageRoot({.runtime = candidates.back().path,
                                        .target = scratch,
                                        .events = recording,
                                        .initialEvent = events.initialEvent,
                                        .event_index = events.event_index,
                                        .event_world_scale = events.event_world_scale,
                                        .event_energy_scale = events.event_energy_scale,
                                        .event_format = events.event_format,
                                        .archive_bytes = archive,
                                        .archive_name = publishedArchiveName(archive),
                                        .lock = lock});
    // Make the sidecar visible last. Never merge with a different publication.
    std::vector<fs::path> files;
    for (const auto &entry : fs::directory_iterator(staged.dir)) {
        if (entry.path().filename() != "nh_manifest.json") {
            files.push_back(entry.path().filename());
        }
    }
    files.emplace_back("nh_manifest.json");
    for (const auto &name : files) {
        if (fs::exists(target / name)) {
            throw std::runtime_error("Output folder changed while publishing.");
        }
        fs::rename(staged.dir / name, target / name);
    }
}
#endif

} // namespace nodehammer::viewer
