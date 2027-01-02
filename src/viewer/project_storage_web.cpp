#include <viewer/project_storage.hpp>

#include <viewer/archive_project_fs.hpp>
#include <viewer/platform.hpp>
#include <viewer/ui/notifications.hpp>

#include <exception>
#include <format>

namespace nodehammer::viewer {

// Browser recovery uses the IndexedDB slot managed by WebProjectPersistence.
// No separate directory or recovery lock survives an archive promotion.
struct ProjectStorage::Impl {};
ProjectStorage::ProjectStorage() = default;
ProjectStorage::~ProjectStorage() = default;

std::unique_ptr<ProjectFs> ProjectStorage::empty(LogSink &) { return platform::makeEmptyBag(); }
void ProjectStorage::rememberRoots(ProjectFs &, const std::string &, const std::string &) {}
void ProjectStorage::promote(std::unique_ptr<ProjectFs>) {}
bool ProjectStorage::discard(ProjectFs &, LogSink &) { return true; }

void ProjectStorage::saveArchive(ArchiveProjectFs &archive, platform::Platform &platform,
                                 ui::Notifications &log) try {
    platform.downloadArchive("project.nhproj", archive.serialize());
} catch (const std::exception &error) {
    log.error(std::format("Could not download archive: {}", error.what()));
}

} // namespace nodehammer::viewer
