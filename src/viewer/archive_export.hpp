#pragma once

#include <viewer/zip_working_set.hpp>

#include <cstddef>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace nodehammer::viewer {

class ProjectFs;

/// Only inherit units from the folder manifest that names this exact detector.
/// Packing loose files never opts a recording into the archive.
std::optional<float> folderDetectorScale(const ProjectFs &fs, std::string_view config_key,
                                         std::string_view geometry_key, bool *events_omitted);

/// Collect a project's archivable content into a fresh in-memory `ZipWorkingSet`
/// (strategy doc §5.3, step 7). The content set depends on the backend:
///
/// - **`listingIsComplete()` backends** (bag, archive, URL): the *whole working
///   set* — a recursive `list()`/`resolve()` walk. These are bounded, app-owned,
///   user-curated stores, so everything in them is intentional (and the build
///   closure is a subset anyway).
/// - **incomplete backends** (filesystem): the *build closure* only — the root
///   config plus its transitive `include`s (kept as separate files, not merged)
///   plus the geometry blob. Walking the filesystem `list()` would sweep in an
///   unbounded, uncurated directory tree, so we follow the same include walk the
///   `BuildSession` uses instead.
///
/// `config_key` / `geometry_key` are the current build's root keys.
/// Keys that don't resolve `Ready` are appended to `skipped`
/// when it is non-null. A folder contributes its detector scale but no implicit
/// recording. Report an omitted default via `events_omitted`.
ZipWorkingSet buildArchiveWorkingSet(const ProjectFs &fs, std::string_view config_key,
                                     std::string_view geometry_key,
                                     std::vector<std::string> *skipped = nullptr,
                                     bool *events_omitted = nullptr);

/// Save a flat loose-file bag, including incomplete projects. Preserve every
/// dropped file. If both roots are selected, update the manifest or report
/// `roots_omitted` when nodehammer.toml must be kept intact (e.g. scene config).
/// Throw if a file cannot be read.
ZipWorkingSet buildLooseArchive(const ProjectFs &bag, std::string_view config_key,
                                std::string_view geometry_key, bool *roots_omitted = nullptr);

#ifndef __EMSCRIPTEN__
/// Durably write `bytes` to `target`: sibling temp file + fsync + rename over the
/// target + parent-dir fsync (POSIX). An optional staging directory on the same
/// filesystem keeps interrupted saves outside a recoverable bag's listing.
/// On failure returns false and fills `err`, leaving the destination in place.
bool writeBytesAtomic(const std::filesystem::path &target, std::span<const std::byte> bytes,
                      std::string &err, const std::filesystem::path &staging_dir = {});
#endif

} // namespace nodehammer::viewer
