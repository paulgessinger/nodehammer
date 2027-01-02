#pragma once

#include <filesystem>
#include <memory>
#include <string>
#include <string_view>

namespace nodehammer::viewer {

class ArchiveProjectFs;
class LogSink;
class PendingOpens;
class ProjectFs;
struct ProjectManifest;
namespace platform {
class Platform;
}
namespace ui {
class Notifications;
}

inline constexpr std::string_view kRootsOmittedWarning =
    "Kept nodehammer.toml unchanged. You may need to select the config and geometry again "
    "when reopening the archive.";

/// Own the storage that survives a change of project representation. The
/// viewer decides when to change projects and when to ask for confirmation.
class ProjectStorage {
  public:
    ProjectStorage();
    ~ProjectStorage();
    ProjectStorage(const ProjectStorage &) = delete;
    ProjectStorage &operator=(const ProjectStorage &) = delete;

    [[nodiscard]] std::unique_ptr<ProjectFs> empty(LogSink &log);
    void rememberRoots(ProjectFs &project, const std::string &config, const std::string &geometry);
    /// Retain recovery until a promoted archive is saved or explicitly discarded.
    void promote(std::unique_ptr<ProjectFs> previous);
    [[nodiscard]] bool discard(ProjectFs &project, LogSink &log);
    void saveArchive(ArchiveProjectFs &archive, platform::Platform &platform,
                     ui::Notifications &log);

#ifndef __EMSCRIPTEN__
    PendingOpens &opens();
    void enableRecovery();
    [[nodiscard]] std::unique_ptr<ProjectFs> restore(ProjectManifest &roots, LogSink &log);
    /// A pending replacement may have read the same path before this save.
    /// Refresh it only after the new archive has been written successfully.
    [[nodiscard]] bool saveTo(ProjectFs &current, const std::filesystem::path &path,
                              std::string_view config, std::string_view geometry,
                              std::unique_ptr<ProjectFs> *replacement, ui::Notifications &log);
#endif

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace nodehammer::viewer
