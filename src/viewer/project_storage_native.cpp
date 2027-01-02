#include <viewer/project_storage.hpp>

#include <viewer/archive_export.hpp>
#include <viewer/archive_project_fs.hpp>
#include <viewer/native_bag_project_fs.hpp>
#include <viewer/platform.hpp>
#include <viewer/project_change.hpp>
#include <viewer/ui/notifications.hpp>

#include <exception>
#include <format>
#include <optional>
#include <utility>

namespace nodehammer::viewer {

struct ProjectStorage::Impl {
    std::filesystem::path slot;
    PendingOpens opens;
    std::unique_ptr<ProjectFs> promoted;

    NativeBagProjectFs *recovery(ProjectFs &current) const {
        return dynamic_cast<NativeBagProjectFs *>(promoted ? promoted.get() : &current);
    }
};

ProjectStorage::ProjectStorage() : impl_(std::make_unique<Impl>()) {}
ProjectStorage::~ProjectStorage() = default;

PendingOpens &ProjectStorage::opens() { return impl_->opens; }

void ProjectStorage::enableRecovery() { impl_->slot = platform::nativeRecoverySlot(); }

std::unique_ptr<ProjectFs> ProjectStorage::restore(ProjectManifest &roots, LogSink &log) {
    enableRecovery();
    std::string warning;
    auto bag = NativeBagProjectFs::openSession(impl_->slot, true, &warning);
    if (bag) {
        roots = bag->roots();
    } else if (!warning.empty()) {
        log.warning(warning);
    }
    return bag;
}

std::unique_ptr<ProjectFs> ProjectStorage::empty(LogSink &log) {
    if (auto bag = NativeBagProjectFs::openSession(impl_->slot, false)) {
        return bag;
    }
    log.warning("Loose files are temporary. Save an archive before quitting.");
    return platform::makeEmptyBag();
}

void ProjectStorage::rememberRoots(ProjectFs &project, const std::string &config,
                                   const std::string &geometry) {
    if (auto *bag = dynamic_cast<NativeBagProjectFs *>(&project)) {
        bag->rememberRoots({config, geometry});
    }
}

void ProjectStorage::promote(std::unique_ptr<ProjectFs> previous) {
    if (auto *bag = dynamic_cast<NativeBagProjectFs *>(previous.get()); bag && bag->persistent()) {
        impl_->promoted = std::move(previous);
    }
}

bool ProjectStorage::discard(ProjectFs &project, LogSink &log) {
    auto *bag = impl_->recovery(project);
    if (bag && !bag->discardSession()) {
        log.error("Could not clear the recovery session. The project is still open.");
        return false;
    }
    impl_->promoted.reset();
    return true;
}

void ProjectStorage::saveArchive(ArchiveProjectFs &archive, platform::Platform &platform,
                                 ui::Notifications &log) {
    if (!archive.isBound()) {
        platform.saveArchivePicker();
    } else if (archive.save()) {
        log.info("Archive saved");
    }
}

bool ProjectStorage::saveTo(ProjectFs &current, const std::filesystem::path &path,
                            std::string_view config, std::string_view geometry,
                            std::unique_ptr<ProjectFs> *replacement, ui::Notifications &log) try {
    if (path.empty()) {
        return false; // Cancelled or unavailable picker.
    }
    auto *bag = impl_->recovery(current);
    if (bag && path.has_parent_path() &&
        (std::filesystem::equivalent(path.parent_path(), bag->storageDir()) ||
         (bag->persistent() &&
          std::filesystem::equivalent(path.parent_path(), bag->storageDir().parent_path())))) {
        log.error("Choose a save location outside the loose project storage.");
        return false;
    }
    bool roots_omitted = false;
    std::optional<ArchiveProjectFs> exported;
    auto *archive = dynamic_cast<ArchiveProjectFs *>(&current);
    if (!archive) {
        // A loose project can be incomplete. Leave it intact if the write fails.
        exported.emplace(buildLooseArchive(current, config, geometry, &roots_omitted));
        exported->setLogSink(&log);
        archive = &*exported;
    }
    if (!archive->saveTo(path)) {
        return false;
    }
    log.info("Saved archive to " + path.filename().string());
    if (roots_omitted) {
        log.warning(kRootsOmittedWarning);
    }
    if (replacement) {
        auto *incoming = dynamic_cast<ArchiveProjectFs *>(replacement->get());
        std::error_code ec;
        if (incoming && incoming->isBound() &&
            std::filesystem::equivalent(incoming->path(), path, ec)) {
            auto reopened = std::make_unique<ArchiveProjectFs>(path);
            if (reopened->status() == ProjectFsStatus::Error) {
                reopened->setLogSink(&log);
                log.error("Could not reopen the saved archive");
                return false;
            }
            *replacement = std::move(reopened);
        }
    } else if (impl_->promoted) {
        if (bag->discardSession()) {
            impl_->promoted.reset();
        } else {
            log.warning("Saved the archive but could not clear loose-file recovery");
        }
    }
    return true;
} catch (const std::exception &error) {
    log.error(std::format("Could not save archive: {}", error.what()));
    return false;
}

} // namespace nodehammer::viewer
