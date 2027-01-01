#pragma once

#include <viewer/archive_project_fs.hpp>
#include <viewer/web_project_persistence.hpp>
#ifndef __EMSCRIPTEN__
#include <viewer/bag_project_fs.hpp>
#include <viewer/event_file.hpp>
#include <viewer/native_bag_project_fs.hpp>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <utility>
#endif

namespace nodehammer::viewer {

enum class ProjectChange { Close, Replace, Quit };
enum class SavePrompt { None, Save, SaveAs, Download };

#ifndef __EMSCRIPTEN__
/// An explicit archive can replace the startup bag without touching recovery.
/// If that first Open batch fails, the bag still needs normal loose-file setup.
class DesktopProjectLaunch {
  public:
    bool deferForArchive(std::span<const std::filesystem::path> files, std::uint32_t project_id) {
        if (std::ranges::any_of(files, [](const auto &path) {
                return isProjectArchive(path.filename().string());
            })) {
            startup_project_ = project_id;
        }
        return startup_project_.has_value();
    }

    bool needsEmptyProject(std::uint32_t project_id) {
        return std::exchange(startup_project_, std::nullopt) == project_id;
    }

  private:
    std::optional<std::uint32_t> startup_project_;
};
#endif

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
