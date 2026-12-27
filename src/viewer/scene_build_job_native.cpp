#include "scene_build_job.hpp"

#include "native_job.hpp"
#include "scene_build_job_internal.hpp"

#include <diagnostic_codes.hpp>
#include <scene_build.hpp>
#include <tessellation/build_pipeline.hpp>

#include <atomic>
#include <cstdint>
#include <exception>
#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace nodehammer::viewer {

struct SceneBuildJob::Impl {
    // The viewer only samples the mirrors. The worker exclusively owns the
    // pipeline, including replacement and destruction of its nested jobs.
    std::atomic<Phase> worker_phase{Phase::Idle};
    std::atomic<std::size_t> tess_total{0}, tess_processed{0};
    std::atomic<std::size_t> cut_total{0}, cut_processed{0};

    // Declared last so destruction joins the worker before releasing the mirrors.
    NativeJob<pipeline::SceneBuildResult> job;

    void publishProgress(const tessellation::BuildPipeline &pipe) {
        tess_total.store(pipe.tessellationTotal(), std::memory_order_relaxed);
        tess_processed.store(pipe.tessellationProcessed(), std::memory_order_relaxed);
        cut_total.store(pipe.wedgeCutTotal(), std::memory_order_relaxed);
        cut_processed.store(pipe.wedgeCutProcessed(), std::memory_order_relaxed);
        worker_phase.store(pipe.phase(), std::memory_order_relaxed);
    }
};

namespace {
// The build runs on a dedicated worker thread with no frame-responsiveness
// constraint, so the slice budget only governs how often the worker publishes
// its phase + progress counters to the main thread. A coarse slice keeps
// throughput near drive-to-completion while still updating the toast several
// times across a multi-second ODD build. (Driving with UINT64_MAX would run a
// whole phase inside one advance and leave the mirror/counters stale until it
// finished.)
constexpr std::uint64_t kNativeSliceNs = 50'000'000;
} // namespace

SceneBuildJob::SceneBuildJob() : impl_(std::make_unique<Impl>()) {}

SceneBuildJob::~SceneBuildJob() = default;

void SceneBuildJob::start(std::shared_ptr<const ::nodehammer::config::NHConfig> config,
                          std::shared_ptr<const ::nodehammer::ir::semantic::Scene> scene,
                          std::string config_label, std::string geometry_label,
                          std::optional<::nodehammer::tessellation::WedgeCutParams> wedge_cut) {
    impl_->worker_phase.store(Phase::Preparing, std::memory_order_relaxed);
    impl_->tess_total = 0;
    impl_->tess_processed = 0;
    impl_->cut_total = 0;
    impl_->cut_processed = 0;
    logPreBuild(config_label, geometry_label);
    impl_->job.start([impl = impl_.get(), config = std::move(config), scene = std::move(scene),
                      wedge_cut]() mutable {
        tessellation::BuildPipeline pipe;
        pipe.start(std::move(config), std::move(scene), wedge_cut);
        while (!pipe.advance(kNativeSliceNs)) {
            impl->publishProgress(pipe);
        }
        impl->publishProgress(pipe);
        return pipe.take();
    });
}

bool SceneBuildJob::poll(uint64_t /*budget_ns*/) { return impl_->job.poll(); }

::nodehammer::pipeline::SceneBuildResult SceneBuildJob::take() {
    pipeline::SceneBuildResult result;
    try {
        result = impl_->job.take();
    } catch (const std::exception &error) {
        result.failure.emplace(codes::kFatalComputeWorker, error.what(), "scene build");
    } catch (...) {
        result.failure.emplace(codes::kFatalComputeWorker, "Unknown scene build failure");
    }
    impl_->worker_phase.store(Phase::Idle, std::memory_order_relaxed);
    return result;
}

size_t SceneBuildJob::tessellationTotal() const {
    return impl_->tess_total.load(std::memory_order_relaxed);
}
size_t SceneBuildJob::tessellationProcessed() const {
    return impl_->tess_processed.load(std::memory_order_relaxed);
}

size_t SceneBuildJob::wedgeCutTotal() const {
    return impl_->cut_total.load(std::memory_order_relaxed);
}
size_t SceneBuildJob::wedgeCutProcessed() const {
    return impl_->cut_processed.load(std::memory_order_relaxed);
}

SceneBuildJob::Phase SceneBuildJob::phase() const {
    return impl_->worker_phase.load(std::memory_order_relaxed);
}

} // namespace nodehammer::viewer
