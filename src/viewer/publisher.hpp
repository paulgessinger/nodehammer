#pragma once

#include <viewer/ui/publish_dialog.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace nodehammer::viewer {
namespace platform {
class Platform;
}

/// One publication dialog at a time. Native jobs and browser fetches both
/// finish on the viewer thread. Closing a draft invalidates late picker replies.
class Publisher {
  public:
    Publisher();
    ~Publisher();
    Publisher(const Publisher &) = delete;
    Publisher &operator=(const Publisher &) = delete;

    std::optional<ui::PublishDialog> draft;

    void applySiteDefaults(ui::PublishDialog &target, const platform::Platform &platform,
                           bool locked) const;
    void bindPicker(ui::UiActions &actions, platform::Platform &platform);
    void start(platform::Platform &platform, std::vector<std::byte> bytes,
               web::PublicationEvents options, const std::filesystem::path &bundled_runtime);
    /// Return a completion message once, or throw the failure to the dialog.
    [[nodiscard]] std::optional<std::string> poll();
    void close(platform::Platform &platform);

#ifdef __EMSCRIPTEN__
    /// The chosen file stays in the browser until submission.
    bool onPublishFile(std::uint32_t request, std::string_view name, std::string_view error);
    void addPackageFile(std::string_view name, std::span<const std::byte> bytes);
    void finalizePackage(std::string_view error);
#endif

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    std::uint32_t picker_request_{};
};

} // namespace nodehammer::viewer
