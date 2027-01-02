#pragma once

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace nodehammer::viewer {

namespace platform {
class Platform;
}

/// Optional launcher behavior, owned by the App for the lifetime of its event
/// loop. An ordinary CLI or web viewer supplies no hooks.
struct LaunchHooks {
    using Files = std::vector<std::filesystem::path>;
    using PathSelected = std::function<void(std::string path, std::string error)>;

    /// Called once after the native window attaches. Restore opens a previous
    /// session if available. Empty starts fresh. OpenFiles waits for the first
    /// batch and falls back to Empty if it cannot replace the startup project.
    /// Omitting this hook keeps the project supplied by the caller.
    enum class InitialProject { Restore, Empty, OpenFiles };
    std::function<InitialProject()> on_ready{};

    /// Main-thread delivery can precede on_ready or reenter during a dialog.
    /// Poll only when the viewer can process a whole batch. Empty means idle.
    std::function<void(Files)> queue_files{};
    std::function<Files()> poll_files{};

    /// Interactive export only. Cancel leaves the continuation uncalled.
    std::function<void(platform::Platform &, std::string, PathSelected)> choose_export_path{};
    /// Optional web runtime shipped with the launcher for offline publication.
    std::filesystem::path bundled_runtime{};
};

} // namespace nodehammer::viewer
