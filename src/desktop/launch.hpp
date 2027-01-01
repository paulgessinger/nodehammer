#pragma once

#include <filesystem>
#include <vector>

namespace nodehammer::desktop {

/// Run the native viewer without the CLI's implicit working-directory project.
/// Move launch paths into the viewer's queue for the first frame. The OS may
/// also deliver batches later through the event loop.
int run(std::vector<std::filesystem::path> files = {});

} // namespace nodehammer::desktop
