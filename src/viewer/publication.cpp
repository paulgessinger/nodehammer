#include "publication.hpp"

#include "archive_project_fs.hpp"
#include "event_file.hpp"

#include <algorithm>

namespace nodehammer::viewer {

std::vector<std::string> archiveEventFiles(const ArchiveProjectFs &archive) {
    auto keys = archive.fileKeys();
    std::erase_if(keys, [](const auto &key) { return !mayContainEvents(key); });
    return keys;
}

} // namespace nodehammer::viewer
