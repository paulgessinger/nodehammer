#pragma once

// Assembling the directory the server will serve.
//
// A sidecar can select a locked detector, a published event source,
// or both. Without it, the application restores the local project.
// See docs/viewer-project-strategy.md and docs/event-viewer.md.
//
// This is `scripts/stage_wasm_viewer.sh` promoted out of shell, which leaves
// that script as the dev-loop tool it actually is rather than the definition of
// the payload.

#include <cstddef>
#include <filesystem>
#include <optional>
#include <span>
#include <string>

namespace nodehammer::ir {
class ImporterRegistry;
}

namespace nodehammer::web {

/// Which of the viewer's two postures a staged root selects.
enum class Posture {
    /// No sidecar: the viewer comes up empty, restores from IndexedDB and
    /// accepts dropped files.
    Application,
    /// A sidecar with an optional locked archive and event defaults.
    Viewer,
};

struct StageOptions {
    /// Optional invocation-owned importer registry; must outlive this operation.
    const ir::ImporterRegistry *importers = nullptr;
    /// A validated runtime directory — what `locateRuntime` returned.
    std::filesystem::path runtime;

    /// Where to assemble. Created if absent; existing runtime files are
    /// overwritten, so re-staging into one directory is safe.
    std::filesystem::path target;

    /// An existing `.nhproj`, staged as-is. Wins over `config`/`geometry`.
    std::filesystem::path project{};

    /// Loose entry config and geometry, packed into an archive together with
    /// the config's transitive `include` chain. Both or neither.
    std::filesystem::path config{};
    std::filesystem::path geometry{};

    /// Browser tab title in viewer mode. A default is derived when empty.
    std::string title{};
    std::filesystem::path events{};
    std::string initialEvent{};
    std::optional<std::size_t> event_index{};
    std::optional<double> event_world_scale{};
    std::optional<double> event_energy_scale{};
    std::string event_format{"auto"};
    /// An unsaved working copy from the native viewer, instead of a disk path.
    std::span<const std::byte> archive_bytes{};
    std::string archive_name{};
    bool lock{true};
};

struct StagedRoot {
    std::filesystem::path dir;
    Posture posture{Posture::Application};
    /// The archive's file name within `dir`. Empty in application mode.
    std::string archive;
};

/// Assemble a servable directory. Throws `Error` on anything that would produce
/// a root the browser cannot open.
[[nodiscard]] StagedRoot stageRoot(const StageOptions &options);

} // namespace nodehammer::web
