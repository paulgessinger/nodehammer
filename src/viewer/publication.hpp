#pragma once

#include <web/publication.hpp>
#include <web/runtime_locator.hpp>

#include <filesystem>
#include <string>
#include <vector>

namespace nodehammer::viewer {

class ArchiveProjectFs;

/// Only a completed remote publication can supply a read-only package copy.
[[nodiscard]] bool canDownloadPublishedCopy(const ArchiveProjectFs &archive, bool fetch_pending);

/// Include ordinary project files that could hold events, even when inactive.
[[nodiscard]] std::vector<std::string> archiveEventFiles(const ArchiveProjectFs &archive);

#ifndef __EMSCRIPTEN__
/// Publish the working copy without changing the open document or its save path.
void publishNative(std::span<const std::byte> archive, const std::filesystem::path &target,
                   const std::filesystem::path &recording, const web::PublicationEvents &events,
                   bool lock, const web::LadderInputs &runtime = {});
#endif

} // namespace nodehammer::viewer
