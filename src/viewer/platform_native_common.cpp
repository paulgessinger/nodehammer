#include "platform_native_common.hpp"

#include <detail/file_io.hpp>
#include <viewer/app.hpp>
#include <viewer/archive_project_fs.hpp>
#include <viewer/event_file.hpp>
#include <viewer/filesystem_project_fs.hpp>
#include <viewer/native_bag_project_fs.hpp>
#include <viewer/platform.hpp>
#include <viewer/project_fs.hpp>
#include <viewer/watched_filesystem_project_fs.hpp>

#ifdef NH_VIEWER_NATIVE_DIALOG
#include <nfd.hpp>
#endif
#include <sago/platform_folders.h>
#include <sokol_app.h>

#include <exception>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nodehammer::viewer::platform {
namespace {

std::filesystem::path persistentTextPath(const std::string &key) {
    return std::filesystem::path{sago::getConfigHome()} / "nodehammer" / key;
}

} // namespace

// Native trackpad gestures arrive separately through takeGestureEvents().
TouchFrame Platform::takeTouchInput() { return {}; }
bool Platform::touchNavigating() const { return false; }
void Platform::cancelTouch() {}

void openNativeFiles(App &app, std::span<std::filesystem::path> files) {
    // Folder drops replace the project and take priority over sibling files.
    for (const auto &path : files) {
        std::error_code ec;
        if (std::filesystem::is_directory(path, ec)) {
            app.setProject(std::make_unique<WatchedFilesystemProjectFs>(
                std::make_unique<FilesystemProjectFs>(path)));
            return;
        }
    }
    app.addProjectPaths(files);
}

std::unique_ptr<ProjectFs> makeEmptyBag() { return std::make_unique<NativeBagProjectFs>(); }

std::filesystem::path nativeRecoverySlot() {
    try {
        const std::filesystem::path home{sago::getDataHome()};
        if (home.is_absolute()) {
            return home / "nodehammer" / "loose-files";
        }
    } catch (const std::exception &e) {
        std::println(stderr, "viewer: no project recovery directory: {}", e.what());
    }
    return {};
}

void NativePickerState::openFilePicker() { pending_file_picker_ = true; }
void NativePickerState::openEventPicker() { pending_event_picker_ = true; }
void NativePickerState::openFolderPicker() { pending_folder_picker_ = true; }
void NativePickerState::openArchivePicker() { pending_archive_picker_ = true; }
void NativePickerState::saveArchivePicker() { pending_save_archive_picker_ = true; }

void NativePickerState::pickPngPath(std::string filename,
                                    std::function<void(std::string, std::string)> callback) {
#ifdef NH_VIEWER_NATIVE_DIALOG
    pending_path_picker_ = [filename = std::move(filename), callback = std::move(callback)] {
        NFD::Guard nfd;
        NFD::UniquePathU8 picked;
        const nfdu8filteritem_t filter{"PNG image", "png"};
        const auto result = NFD::SaveDialog(picked, &filter, 1, nullptr, filename.c_str());
        if (result == NFD_ERROR) {
            const auto *error = NFD::GetError();
            callback({}, error ? error : "Cannot open the PNG save dialog");
        } else if (result == NFD_OKAY) {
            // Some dialogs allow a different extension despite the filter.
            // Only write the exact path the user confirmed for replacement.
            if (!eventFileExtension(picked.get(), ".png")) {
                callback({}, "Choose a filename ending in .png");
                return;
            }
            callback(picked.get(), {});
        }
    };
#else
    (void)filename;
    callback({}, "This build has no native save dialog.");
#endif
}

void NativePickerState::pickPublishPath(bool folder,
                                        std::function<void(std::filesystem::path)> callback) {
#ifdef NH_VIEWER_NATIVE_DIALOG
    pending_path_picker_ = [folder, callback = std::move(callback)] {
        NFD::Guard nfd;
        NFD::UniquePathU8 picked;
        const nfdu8filteritem_t filter{"Event recordings", "nhe,json"};
        const auto result = folder ? NFD::PickFolder(picked) : NFD::OpenDialog(picked, &filter, 1);
        if (result == NFD_OKAY) {
            const std::string_view selected{picked.get()};
            callback(std::u8string(selected.begin(), selected.end()));
        }
    };
#else
    (void)folder;
    (void)callback;
#endif
}

void NativePickerState::drainPickers(App &app) {
    if (auto pick = std::exchange(pending_path_picker_, {})) {
        pick();
    }
    if (pending_file_picker_) {
        pending_file_picker_ = false;
        runFilePickerModal(app);
    }
    if (std::exchange(pending_event_picker_, false)) {
        runEventPickerModal(app);
    }
    if (pending_folder_picker_) {
        pending_folder_picker_ = false;
        runFolderPickerModal(app);
    }
    if (pending_archive_picker_) {
        pending_archive_picker_ = false;
        runArchivePickerModal(app);
    }
    if (pending_save_archive_picker_) {
        pending_save_archive_picker_ = false;
        runSaveArchivePickerModal(app);
    }
}

#ifdef NH_VIEWER_NATIVE_DIALOG

void NativePickerState::runFilePickerModal(App &app) {
    NFD::Guard nfd;
    NFD::UniquePathSet picked;
    nfdu8filteritem_t filters[] = {
        {"Nodehammer scene", "nhproj,toml,lua,nhb,zst,gltf,glb,gdml,root,fb,json,xml,nhe"},
    };
    if (NFD::OpenDialogMultiple(picked, filters, 1) != NFD_OKAY) {
        return;
    }
    if (app.project() == nullptr) {
        return;
    }
    nfdpathsetsize_t count = 0;
    NFD::PathSet::Count(picked, count);
    std::vector<std::filesystem::path> files;
    for (nfdpathsetsize_t i = 0; i < count; ++i) {
        NFD::UniquePathSetPathU8 path;
        if (NFD::PathSet::GetPath(picked, i, path) == NFD_OKAY) {
            files.emplace_back(path.get());
        }
    }
    openNativeFiles(app, files);
}

void NativePickerState::runEventPickerModal(App &app) {
    try {
        NFD::Guard nfd;
        NFD::UniquePathU8 picked;
        const nfdu8filteritem_t filter{"Event files", "nhe,json,xml"};
        const auto result = NFD::OpenDialog(picked, &filter, 1);
        if (result == NFD_ERROR) {
            const auto *error = NFD::GetError();
            app.onEventPickerError(error ? error : "Cannot open the event file picker");
        } else if (result == NFD_OKAY) {
            const std::string_view path{picked.get()};
            app.onEventPath(std::u8string(path.begin(), path.end()));
        }
    } catch (const std::exception &error) {
        app.onEventPickerError(error.what());
    }
}

void NativePickerState::runFolderPickerModal(App &app) {
    NFD::Guard nfd;
    NFD::UniquePath picked;
    if (NFD::PickFolder(picked) != NFD_OKAY) {
        return;
    }
    app.setProject(std::make_unique<WatchedFilesystemProjectFs>(
        std::make_unique<FilesystemProjectFs>(std::filesystem::path{picked.get()})));
}

void NativePickerState::runArchivePickerModal(App &app) {
    NFD::Guard nfd;
    NFD::UniquePath picked;
    nfdu8filteritem_t filters[] = {{"Nodehammer project", "nhproj"}};
    if (NFD::OpenDialog(picked, filters, 1) != NFD_OKAY) {
        return;
    }
    app.setProject(std::make_unique<ArchiveProjectFs>(std::filesystem::path{picked.get()}));
}

void NativePickerState::runSaveArchivePickerModal(App &app) try {
    NFD::Guard nfd;
    NFD::UniquePathU8 picked;
    nfdu8filteritem_t filters[] = {{"Nodehammer project", "nhproj"}};
    const auto result = NFD::SaveDialog(picked, filters, 1, nullptr, "project.nhproj");
    if (result != NFD_OKAY) {
        const auto *error = result == NFD_ERROR ? NFD::GetError() : nullptr;
        app.saveActiveArchiveTo({}, error ? error : "");
        return;
    }
    const std::string_view selected{picked.get()};
    std::filesystem::path path{std::u8string(selected.begin(), selected.end())};
    if (!isProjectArchive(path.filename().string())) {
        path += ".nhproj";
        // The picker only confirmed overwriting the literal selection.
        if (std::filesystem::exists(path)) {
            app.saveActiveArchiveTo({}, "Select the existing .nhproj file to replace it.");
            return;
        }
    }
    app.saveActiveArchiveTo(path);
} catch (const std::exception &error) {
    app.saveActiveArchiveTo({}, error.what());
}

#else // NH_VIEWER_NATIVE_DIALOG

// Built without NFD (NODEHAMMER_VIEWER_NATIVE_DIALOG=OFF): no GTK/DBus
// dependency, so the picker is a no-op. Drag-and-drop and the CLI --input
// flag remain the ways to load geometry.
void NativePickerState::runFilePickerModal(App &) {
    std::println(stderr, "viewer: built without a native file dialog; "
                         "drag files onto the window or pass --input on the CLI.");
}

void NativePickerState::runEventPickerModal(App &app) {
    app.onEventPickerError("Built without a native file dialog. Use --event-file instead.");
}

void NativePickerState::runFolderPickerModal(App &) {
    std::println(stderr, "viewer: built without a native folder dialog; "
                         "drag a folder onto the window instead.");
}

void NativePickerState::runArchivePickerModal(App &) {
    std::println(stderr, "viewer: built without a native file dialog; "
                         "drag a .nhproj archive onto the window instead.");
}

void NativePickerState::runSaveArchivePickerModal(App &app) {
    app.saveActiveArchiveTo({}, "This build has no native save dialog.");
}

#endif // NH_VIEWER_NATIVE_DIALOG

void dispatchNativeDroppedFiles(App &app) {
    const int n = sapp_get_num_dropped_files();
    if (n == 0) {
        return;
    }
    if (app.project() == nullptr) {
        return;
    }
    std::vector<std::filesystem::path> files;
    for (int i = 0; i < n; ++i) {
        files.emplace_back(sapp_get_dropped_file_path(i));
    }
    openNativeFiles(app, files);
}

std::optional<std::string> loadNativePersistentText(const std::string &key) {
    const auto path = persistentTextPath(key);
    std::ifstream in{path, std::ios::binary | std::ios::ate};
    if (!in) {
        return std::nullopt;
    }
    const auto size = in.tellg();
    if (size < 0) {
        return std::nullopt;
    }
    std::string bytes(static_cast<std::size_t>(size), '\0');
    in.seekg(0, std::ios::beg);
    if (!bytes.empty() && !in.read(bytes.data(), size)) {
        return std::nullopt;
    }
    return bytes;
}

void saveNativePersistentText(const std::string &key, const std::string &bytes) {
    const auto path = persistentTextPath(key);
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) {
        std::println(stderr, "viewer: persistent state mkdir failed ({}): {}",
                     path.parent_path().string(), ec.message());
        return;
    }
    std::ofstream out{path, std::ios::binary | std::ios::trunc};
    if (!out) {
        std::println(stderr, "viewer: persistent state open-for-write failed: {}", path.string());
        return;
    }
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

std::optional<std::string> saveNativeExportedImage(const std::string &filename,
                                                   std::span<const std::byte> bytes) {
    std::error_code ec;
    const auto path = std::filesystem::current_path(ec) / filename;
    if (ec) {
        std::println(stderr, "viewer: export image cwd lookup failed: {}", ec.message());
        return std::nullopt;
    }
    std::ofstream out{path, std::ios::binary | std::ios::trunc};
    if (!out) {
        std::println(stderr, "viewer: export image open-for-write failed: {}", path.string());
        return std::nullopt;
    }
    out.write(reinterpret_cast<const char *>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
    if (!out) {
        std::println(stderr, "viewer: export image write failed: {}", path.string());
        return std::nullopt;
    }
    return path.string();
}

} // namespace nodehammer::viewer::platform
