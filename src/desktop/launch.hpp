#pragma once

#include <filesystem>
#include <vector>

namespace nodehammer::desktop {

/// Run the native viewer without the CLI's implicit working-directory project.
/// Desktop launchers can supply paths here or deliver them via the OS event loop.
int run(std::vector<std::filesystem::path> files = {});

} // namespace nodehammer::desktop
