#pragma once

#include <viewer/archive_project_fs.hpp>
#include <viewer/launch_hooks.hpp>
#include <viewer/web_project_persistence.hpp>
#ifndef __EMSCRIPTEN__
#include <viewer/bag_project_fs.hpp>
#include <viewer/native_bag_project_fs.hpp>
#endif

#include <cstdint>
#include <deque>
#include <optional>
#include <utility>

namespace nodehammer::viewer {

enum class ProjectChange { Close, Replace, Quit };
enum class SavePrompt { None, Save, SaveAs, Download };

/// File pickers and drops can replace a project even without a desktop
/// launcher. Finish that batch before accepting the next OS Open event.
class PendingOpens {
  public:
    void deferStartup(std::uint32_t project_id) { startup_project_ = project_id; }

    void afterInstall(LaunchHooks::Files files) { companions_.push_front(std::move(files)); }

    LaunchHooks::Files next(const LaunchHooks &launch) {
        if (companions_.empty()) {
            return launch.poll_files ? launch.poll_files() : LaunchHooks::Files{};
        }
        auto files = std::move(companions_.front());
        companions_.pop_front();
        return files;
    }

    /// Only a rejected initial Open leaves the temporary startup bag in place.
    bool needsEmptyProject(std::uint32_t project_id) {
        return std::exchange(startup_project_, std::nullopt) == project_id;
    }

  private:
    std::deque<LaunchHooks::Files> companions_;
    std::optional<std::uint32_t> startup_project_;
};

/// A publication or live session can be edited without ever writing to the
/// browser's application slot. Only that slot has a committed generation.
inline bool webProjectNeedsWarning(const ProjectFs &project, const WebProjectPersistence *slot) {
    if (slot) {
        return slot->unsaved(project.generation());
    }
    const auto *archive = dynamic_cast<const ArchiveProjectFs *>(&project);
    return archive && archive->dirty();
}

/// Closing and replacing both retire the active working set. A normal quit
/// keeps recoverable loose files. The browser handles tab closure separately.
inline SavePrompt projectSavePrompt(const ProjectFs &project, ProjectChange change, bool web,
                                    [[maybe_unused]] std::uint64_t initial_generation = 0) {
    if (web && change == ProjectChange::Quit) {
        return SavePrompt::None;
    }
    if (const auto *archive = dynamic_cast<const ArchiveProjectFs *>(&project)) {
        // Restoring an IDB blob opens a clean ZIP, even if it is the user's
        // only copy. A dirty deletion of the last entry also needs a prompt.
        const bool restored = web && archive->provenance() == ArchiveProjectFs::Provenance::Empty &&
                              !archive->list().empty();
        if (!archive->dirty() && !restored) {
            return SavePrompt::None;
        }
        if (web) {
            return SavePrompt::Download;
        }
        return archive->isBound() ? SavePrompt::Save : SavePrompt::SaveAs;
    }
#ifndef __EMSCRIPTEN__
    // The CLI can seed an in-memory bag with explicit input files. Only
    // additions since that install belong to this interactive session.
    if (dynamic_cast<const BagProjectFs *>(&project) &&
        project.generation() != initial_generation) {
        return SavePrompt::SaveAs;
    }
    if (const auto *bag = dynamic_cast<const NativeBagProjectFs *>(&project)) {
        if (!bag->progress().empty() && (change != ProjectChange::Quit || !bag->persistent())) {
            return SavePrompt::SaveAs;
        }
    }
#endif
    return SavePrompt::None;
}

} // namespace nodehammer::viewer
