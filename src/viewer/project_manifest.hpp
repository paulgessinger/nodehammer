#pragma once

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace nodehammer::viewer {

/// The archive key the manifest occupies. Reserved: an archive carries exactly
/// one, at its root, and whatever writes it supersedes anything already there —
/// so a packer copying a file to this key has to say so rather than let the
/// stamp overwrite it.
inline constexpr std::string_view kProjectManifestKey = "nodehammer.toml";

/// The archive-internal project manifest (`nodehammer.toml` at the archive root)
/// that makes a `.nhproj` self-describing: opening it "just builds" on any
/// platform without extension-based recognition. The steer cascade applies [view].
struct ProjectManifest {
    std::string config_key;             ///< [project].config — the entry TOML config key
    std::string geometry_key;           ///< [project].geometry — the entry geometry key
    std::optional<float> world_scale{}; ///< Detector units per mm, independent of the event.
    std::string event_source{};         ///< Exact archive member name. Empty for detector only.
    std::size_t initial_index{};
    std::string event_error{}; ///< Invalid event settings never invalidate the detector.
};

/// A canonical archive key, never a URL, drive, absolute path or parent reference.
bool validEventMember(std::string_view key);

/// Refresh the two build roots of a loose project without reformatting the manifest.
bool editProjectRoots(std::string &text, std::string_view config, std::string_view geometry);

enum class ProjectSetting { DetectorScale, EventSource };

/// Amend only the requested settings in an existing manifest. Preserve [view] and
/// extension fields, including any unrecognised keys in [project] or [events].
std::string editProjectManifest(std::span<const std::byte> bytes, const ProjectManifest &settings,
                                ProjectSetting field);

/// Parse a project's root `nodehammer.toml`. Returns the `[project]` entry keys
/// only when *both* config and geometry are present; returns `nullopt` on a parse
/// error or when the section/keys are absent, so the caller falls back to
/// extension-based recognition.
std::optional<ProjectManifest> parseProjectManifest(std::span<const std::byte> toml_bytes);

/// Serialize a `[project]` manifest to the TOML text that belongs at an archive's
/// root as `nodehammer.toml` — the inverse of `parseProjectManifest`. An archive
/// written with this opens with its roots already set instead of coming up blank
/// and waiting for the user to pick them out of the tree.
std::string serializeProjectManifest(const ProjectManifest &manifest);

} // namespace nodehammer::viewer
