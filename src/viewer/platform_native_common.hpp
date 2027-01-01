#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>

namespace nodehammer::viewer {
class App;
}

namespace nodehammer::viewer::platform {

class NativePickerState {
  public:
    void openFilePicker();
    void openEventPicker();
    void openFolderPicker();
    void openArchivePicker();
    void saveArchivePicker();
    void pickPngPath(std::string filename, std::function<void(std::string, std::string)> callback);
    void pickPublishPath(bool folder, std::function<void(std::filesystem::path)> callback);
    void drainPickers(App &app);

  private:
    bool pending_file_picker_{false};
    bool pending_event_picker_{false};
    bool pending_folder_picker_{false};
    bool pending_archive_picker_{false};
    bool pending_save_archive_picker_{false};
    std::function<void()> pending_path_picker_;

    static void runFilePickerModal(App &app);
    static void runEventPickerModal(App &app);
    static void runFolderPickerModal(App &app);
    static void runArchivePickerModal(App &app);
    static void runSaveArchivePickerModal(App &app);
};

void dispatchNativeDroppedFiles(App &app);
[[nodiscard]] std::optional<std::string> loadNativePersistentText(const std::string &key);
void saveNativePersistentText(const std::string &key, const std::string &bytes);

/// Write an exported image to the current working directory. Returns the
/// absolute path on success, or nullopt on failure.
[[nodiscard]] std::optional<std::string> saveNativeExportedImage(const std::string &filename,
                                                                 std::span<const std::byte> bytes);

} // namespace nodehammer::viewer::platform
