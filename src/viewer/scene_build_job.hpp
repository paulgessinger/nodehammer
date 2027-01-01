#pragma once

#include <scene_build.hpp>
#include <tessellation/build_pipeline.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace nodehammer::viewer {

/// Drives the validate + select + dedup + tessellate stages off the main
/// loop. Native builds use a NativeJob, browser builds use a compute
/// worker when available. The cooperative browser fallback advances
/// the same BuildPipeline across frames within the poll budget.
///
/// The viewer always feeds this through bytes-resolved-through-ProjectFs
/// — the BuildSession does the resolve + parse + import dance and then
/// hands the parsed config + imported scene to `start()`.
class SceneBuildJob {
  public:
    SceneBuildJob();
    ~SceneBuildJob();
    SceneBuildJob(const SceneBuildJob &) = delete;
    SceneBuildJob &operator=(const SceneBuildJob &) = delete;

    /// Begin a build. Calling `start` a second time before
    /// `take` is invalid; the App is expected to drive a single in-flight
    /// build at a time. The two `_label` strings are diagnostic-only —
    /// they show up in the pre-build log so failures stay attributable.
    ///
    /// When `wedge_cut` is set, the prep stage applies an azimuthal Boolean
    /// wedge cut before tessellation; the caller passes a *pristine* scene so
    /// re-cutting at a new angle re-derives from uncut geometry each build.
    ///
    /// Inputs are shared so the caller (the UI thread) only
    /// bumps a refcount here — the deep copy of the scene that prep consumes is
    /// taken on the worker thread, off the main loop. That keeps re-aiming the
    /// wedge cut from stalling the frame on a large scene (the copy of a fully
    /// imported ODD is tens of ms; doing it here used to freeze the UI right as
    /// the "Applying cut…" toast appeared).
    void start(std::shared_ptr<tessellation::BuildInputs> inputs, std::string config_label,
               std::string geometry_label,
               std::optional<::nodehammer::tessellation::WedgeCutParams> wedge_cut = std::nullopt);

    /// Single-use inputs for callers that don't retain a project between builds.
    void start(std::shared_ptr<const config::NHConfig> config,
               std::shared_ptr<const ir::semantic::Scene> scene, std::string config_label,
               std::string geometry_label,
               std::optional<tessellation::WedgeCutParams> wedge_cut = std::nullopt) {
        start(std::make_shared<tessellation::BuildInputs>(std::move(config), std::move(scene)),
              std::move(config_label), std::move(geometry_label), wedge_cut);
    }

    /// Drive progress. Returns true once the build has finished (either
    /// with a scene or with diagnostics describing a failure). Until then
    /// callers should keep showing the placeholder UI.
    /// `budget_ns` caps the per-call wall-clock cost on the web path
    /// (ignored on native, where the worker thread runs unbounded).
    bool poll(uint64_t budget_ns = 8'000'000);

    /// Move out the build result. Valid only after `poll()` has returned
    /// true. Resets the job to its idle state — a fresh `start` may follow.
    ::nodehammer::pipeline::SceneBuildResult take();

    /// Tessellation progress for UI feedback. Both return 0 until the
    /// tessellation phase is reached; on completion, `processed == total`.
    [[nodiscard]] size_t tessellationTotal() const;
    [[nodiscard]] size_t tessellationProcessed() const;

    /// Wedge-cut progress for UI feedback. Both return 0 unless a wedge cut
    /// was requested and the `Cutting` phase has been reached; `total` is the
    /// placement count and `processed` grows as the cut is applied.
    [[nodiscard]] size_t wedgeCutTotal() const;
    [[nodiscard]] size_t wedgeCutProcessed() const;

    /// High-level phase the job is in, so UI can describe what's going on
    /// instead of falling back to an indeterminate animated bar.
    /// `Preparing` covers the (synchronous) config-load / import / select /
    /// dedup stages; `Cutting` covers the cooperative azimuthal wedge cut
    /// (only when one was requested); `Tessellating` covers the cooperative
    /// iterator; `Finalizing` is the brief packaging step.
    // The phase enum is owned by the core BuildPipeline — the single source of
    // truth shared across every backend (and asserted against the web-worker's
    // numeric wire protocol), so a future reorder can't silently drift the UI
    // labels out of sync with the pipeline. All existing `SceneBuildJob::Phase::
    // Cutting`-style references keep compiling through this alias.
    using Phase = ::nodehammer::tessellation::BuildPipeline::Phase;
    [[nodiscard]] Phase phase() const;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace nodehammer::viewer
