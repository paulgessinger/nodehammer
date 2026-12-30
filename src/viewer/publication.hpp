#pragma once

#include <string>
#include <vector>

namespace nodehammer::viewer {

class ArchiveProjectFs;

/// Include ordinary project files that could hold events, even when inactive.
[[nodiscard]] std::vector<std::string> archiveEventFiles(const ArchiveProjectFs &archive);

} // namespace nodehammer::viewer
