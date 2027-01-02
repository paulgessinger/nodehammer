#pragma once

#include <viewer/launch_hooks.hpp>

#include <filesystem>
#include <vector>

namespace nodehammer::desktop {

/// The launcher keeps OS Open events in delivery order, including events
/// arriving before the window is ready. Each launch gets its own queue.
viewer::LaunchHooks makeLaunchHooks(std::vector<std::filesystem::path> files = {});

/// Run the native viewer without the CLI's implicit working-directory project.
/// Move launch paths into the desktop queue for the first frame. The OS may
/// also deliver batches later through the event loop.
int run(std::vector<std::filesystem::path> files = {});

} // namespace nodehammer::desktop
