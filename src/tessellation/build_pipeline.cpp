#include <tessellation/build_pipeline.hpp>

#include <diagnostic_codes.hpp>
#include <tessellation/tessellation_job.hpp>
#include <tessellation/tessellation_pass.hpp>
#include <tessellation/wedge_cut.hpp>

#include <exception>
#include <memory>
#include <optional>
#include <utility>

namespace nodehammer::tessellation {

// The pipeline body is the canonical lift of the web-cooperative state machine
// (formerly CooperativeBackend::poll): a Queued → Preparing → (Cutting?) →
// Tessellating → Finalizing → Done walk, where the first advance() burns a
// frame (Queued → Preparing) and the actual synchronous prep runs on entry to
// the Preparing state. Every viewer backend and the synchronous shim now drive
// this one machine.
struct BuildPipeline::Impl {
    Phase phase{Phase::Idle};

    // Inputs stay immutable. On the first Preparing advance, selection projects
    // directly into a separate result; unfiltered inputs are copied. This work
    // stays off the caller's hot path (worker thread or after a paint).
    std::shared_ptr<BuildInputs> inputs;
    std::weak_ptr<BuildInputs> cache_target;
    std::optional<WedgeCutParams> wedge_cut;

    pipeline::ScenePrepResult prep;
    WedgeCutJob wedge_job;
    TessellationJob tess_job;

    pipeline::SceneBuildResult result;

    void reset() {
        phase = Phase::Idle;
        inputs.reset();
        cache_target.reset();
        wedge_cut.reset();
        prep = {};
        wedge_job = WedgeCutJob{};
        tess_job = TessellationJob{};
        result = {};
    }
};

BuildPipeline::BuildPipeline() : impl_(std::make_unique<Impl>()) {}
BuildPipeline::~BuildPipeline() = default;
BuildPipeline::BuildPipeline(BuildPipeline &&) noexcept = default;
BuildPipeline &BuildPipeline::operator=(BuildPipeline &&) noexcept = default;

void BuildPipeline::start(std::shared_ptr<const config::NHConfig> config,
                          std::shared_ptr<const ir::semantic::Scene> scene,
                          std::optional<WedgeCutParams> wedgeCut) {
    start(std::make_shared<BuildInputs>(std::move(config), std::move(scene)), wedgeCut);
}

void BuildPipeline::start(std::shared_ptr<BuildInputs> inputs,
                          std::optional<WedgeCutParams> wedgeCut) {
    impl_->inputs = std::move(inputs);
    impl_->cache_target.reset();
    impl_->wedge_cut = wedgeCut;
    impl_->result = {};
    impl_->prep = {};
    impl_->wedge_job = WedgeCutJob{};
    impl_->tess_job = TessellationJob{};
    impl_->phase = Phase::Queued;
}

bool BuildPipeline::advance(std::uint64_t budget_ns) {
    // A worker or frame loop has no caller to unwind to. Geometry validation
    // and job initialization can also throw standard library exceptions.
    try {
        return advanceStep(budget_ns);
    } catch (const Error &e) {
        impl_->result.failure = e;
    } catch (const std::exception &e) {
        impl_->result.failure.emplace(codes::kFatalComputeWorker, e.what(), "scene build");
    } catch (...) {
        impl_->result.failure.emplace(codes::kFatalComputeWorker, "Unknown scene build failure");
    }
    impl_->inputs.reset();
    impl_->result.scene.reset();
    impl_->result.diags = std::move(impl_->prep.diags);
    impl_->phase = Phase::Done;
    return true;
}

bool BuildPipeline::advanceStep(std::uint64_t budget_ns) {
    Impl &s = *impl_;
    switch (s.phase) {
    case Phase::Idle:
        return false;
    case Phase::Done:
        return true;
    case Phase::Queued:
        // Burn one advance so a frame-driven caller's last frame paints before
        // we run the synchronous prep + first work slice.
        s.phase = Phase::Preparing;
        return false;
    case Phase::Preparing: {
        // Deferred-wedge prep (invariant #1): the wedge is always run as a
        // separate WedgeCutJob below, never inline in prep. Prep builds an owned
        // result, so the pristine source stays untouched (invariant #5).
        if (s.wedge_cut && s.inputs->selected_) {
            // The wedge appends to the catalogs and writes occurrence overrides.
            // Give each aim its own copy, including the original source ordinals.
            s.prep = *s.inputs->selected_;
        } else {
            s.prep = pipeline::prepareSceneForTessellationFromInputs(*s.inputs->config,
                                                                     *s.inputs->scene);
        }
        // One-shot callers can release the original detector after selection.
        if (!s.wedge_cut && !s.inputs->config->selection.empty()) {
            s.cache_target = s.inputs;
        }
        s.inputs.reset();
        s.phase = s.wedge_cut ? Phase::PreparingCut : Phase::PreparingTessellation;
        return false;
    }
    case Phase::PreparingCut:
        s.wedge_job.start(s.prep.scene, *s.wedge_cut, s.prep.cutOverrides);
        s.phase = Phase::Bounds;
        return false;
    case Phase::Bounds:
    case Phase::Cutting:
    case Phase::Pruning:
        if (s.wedge_job.advance(budget_ns)) {
            (void)s.wedge_job.take();
            s.phase = Phase::PreparingTessellation;
        } else if (s.wedge_job.computingBounds()) {
            s.phase = Phase::Bounds;
        } else if (s.wedge_job.pruning()) {
            s.phase = Phase::Pruning;
        } else {
            s.phase = Phase::Cutting;
        }
        return false;
    case Phase::PreparingTessellation:
        // Indexing and the effective-node counting pass have no cheap total.
        // Publish this stage before start() performs that synchronous work.
        s.tess_job.start(s.prep.config, s.prep.scene, &s.prep.cutOverrides, &s.prep.sourceMapping);
        s.phase = Phase::Tessellating;
        return false;
    case Phase::Tessellating:
        if (s.tess_job.advance(budget_ns)) {
            s.phase = Phase::Finalizing;
        }
        return false;
    case Phase::Finalizing: {
        // Result-packaging tail (invariant #4): append tessellation diags to
        // prep's and hand back a shared scene.
        //
        // The scene comes back even when tessellation reported errors. Those are
        // partial results — a node the pass could not mesh — and whether a scene
        // with a hole in it is worth looking at is the viewer's judgement, not
        // this driver's. It was throwing the whole build away over one unknown
        // shape, and saying so only in a list nobody had to read.
        TessellationPassResult tess = s.tess_job.take();
        s.result.scene = std::make_shared<ir::render::Scene>(std::move(tess.scene));
        if (auto target = s.cache_target.lock()) {
            // Cache only a successful, uncut selection. Keep per-build mesh
            // diagnostics out of the reusable preparation.
            s.result.diags = s.prep.diags;
            target->selected_ = std::make_unique<pipeline::ScenePrepResult>(std::move(s.prep));
        } else {
            s.result.diags = std::move(s.prep.diags);
        }
        s.result.diags.append(tess.diags);
        s.prep = {};
        s.phase = Phase::Done;
        return true;
    }
    }
    return false;
}

pipeline::SceneBuildResult BuildPipeline::take() {
    pipeline::SceneBuildResult out = std::move(impl_->result);
    impl_->reset();
    return out;
}

BuildPipeline::Phase BuildPipeline::phase() const { return impl_->phase; }

std::size_t BuildPipeline::tessellationTotal() const { return impl_->tess_job.totalNodes(); }
std::size_t BuildPipeline::tessellationProcessed() const {
    return impl_->tess_job.processedNodes();
}
std::size_t BuildPipeline::wedgeCutTotal() const { return impl_->wedge_job.totalPlacements(); }
std::size_t BuildPipeline::wedgeCutProcessed() const {
    return impl_->phase == Phase::Bounds ? impl_->wedge_job.boundedPlacements()
                                         : impl_->wedge_job.processedPlacements();
}

} // namespace nodehammer::tessellation
