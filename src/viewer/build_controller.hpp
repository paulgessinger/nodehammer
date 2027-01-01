#pragma once

#include "scene_build_job.hpp"
#include "ui/notifications.hpp"

#include <config/config_ast.hpp>
#include <ir/expanded/scene.hpp>
#include <ir/render.hpp>
#include <tessellation/wedge_cut.hpp>
#include <viewer/build_session.hpp>
#include <viewer/project_fs.hpp>

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace nodehammer::viewer {

class CaloProjection;

/// Owns the viewer's CPU-side build orchestration — the `BuildSession` (walk →
/// resolve → parse → import), the off-loop `SceneBuildJob` (validate → select →
/// dedup → wedge → tessellate), the pristine-inputs cache, and the Boolean-cut
/// bookkeeping — all pulled out of `App::Impl`. It rides on the Stage-7
/// `SceneBuildJob`/`BuildPipeline` rework.
///
/// GPU work stays in the App: the controller only produces CPU `render::Scene`s
/// and reports them through callbacks (base scene, cut scene, and a
/// "build starting" hook so the App can drop the resident cut bake). The App
/// still owns `scene`/`cut_scene`, the GPU uploads, and the camera framing.
class BuildController {
  public:
    /// The live azimuthal-cut config the controller reads each frame (mirrors
    /// the `cfg` fields; kept as plain data so the controller carries no app_state
    /// dependency). Angles are `float` to match the cfg fields exactly so the
    /// resident-cut freshness comparison is bit-identical to the old inline one.
    struct AngleCut {
        bool enabled{false};
        float start_deg{0.f};
        float end_deg{0.f};
    };

    struct Callbacks {
        /// A fresh uncut base scene finished tessellating → upload + frame it.
        std::function<void(std::shared_ptr<const ir::render::Scene>)> on_base_scene_ready;
        /// A Boolean-cut bake finished → upload it into the cut renderer.
        std::function<void(std::shared_ptr<const ir::render::Scene>)> on_cut_scene_ready;
        /// A new project build is starting → invalidate the resident cut bake
        /// (drop `cut_scene`, its upload flag, and clear the cut renderer).
        std::function<void()> on_project_build_starting;
    };

    void configure(ui::Notifications *notifications, Callbacks callbacks);

    /// Drive the project walk, the session, and the in-flight build job once per
    /// frame. `cut` is the live cut config; `cut_uploaded` is whether the App
    /// currently has a GPU-resident cut (needed for the freshness check).
    /// Pass the previous frame interval only while the preview is stationary.
    void poll(ProjectFs *project, const AngleCut &cut, bool cut_uploaded,
              double stationary_frame_ms = 0.);

    /// Queue a Boolean-cut (re)build for the next poll (toggle / angle commit).
    void requestCutRebuild() { pending_cut_rebuild_ = true; }

    void setRootConfigKey(std::string key);
    void setRootGeometryKey(std::string key);
    void setRootKeys(std::string config_key, std::string geometry_key);
    /// Project load failures follow the same recovery paths as base build failures.
    void setProjectError(std::string message);
    void clearError() {
        base_error_.clear();
        cut_error_.clear();
    }

    /// Drop the pristine cache, root keys, session keys, the pending-cut flag,
    /// and the error string (project close). Leaves any in-flight job to drain.
    void reset();

    // Accessors for the UI context, render()'s cut selection, and jobsRunning().
    [[nodiscard]] SceneBuildJob &job() { return job_; }
    [[nodiscard]] BuildSession &session() { return session_; }
    [[nodiscard]] const BuildSession &session() const { return session_; }
    [[nodiscard]] std::string &rootConfigKey() { return root_config_key_; }
    [[nodiscard]] const std::string &rootConfigKey() const { return root_config_key_; }
    [[nodiscard]] std::string &rootGeometryKey() { return root_geometry_key_; }
    [[nodiscard]] const std::string &rootGeometryKey() const { return root_geometry_key_; }
    [[nodiscard]] std::string &error() { return base_error_.empty() ? cut_error_ : base_error_; }
    [[nodiscard]] bool inProgress() const { return in_progress_; }
    [[nodiscard]] bool buildingCut() const { return in_progress_ && building_cut_; }
    [[nodiscard]] bool pendingCutRebuild() const { return pending_cut_rebuild_; }
    [[nodiscard]] float cutBuiltStartDeg() const { return cut_built_start_deg_; }
    [[nodiscard]] float cutBuiltEndDeg() const { return cut_built_end_deg_; }
    /// Uncut source for the last successful base build, also during a rebuild.
    [[nodiscard]] std::shared_ptr<const ir::semantic::Scene> sourceScene() const {
        return resident_.inputs ? resident_.inputs->scene : nullptr;
    }
    [[nodiscard]] std::uint64_t geometryHash() const { return resident_.geometry_hash; }
    [[nodiscard]] std::shared_ptr<const CaloProjection> caloProjection() const {
        return projection_;
    }

  private:
    struct BaseInputs {
        std::shared_ptr<tessellation::BuildInputs> inputs;
        std::string config_label;
        std::string geometry_label;
        std::uint64_t input_hash{};
        std::uint64_t geometry_hash{};
    };

    void startBuild(const BaseInputs &base, std::optional<tessellation::WedgeCutParams> wedge,
                    const AngleCut &cut);
    void finishBuild(const AngleCut &cut, const BuildSessionInputs *replacement);
    void updateProgress();

    ui::Notifications *notifications_{nullptr};
    Callbacks cb_;

    SceneBuildJob job_;
    BuildSession session_;
    bool in_progress_{false};
    std::chrono::steady_clock::time_point start_time_{};

    // Only publish a source and its hashes together with its render scene.
    // Cut bakes and detector lookups always use the resident uncut inputs.
    BaseInputs resident_;
    BaseInputs pending_;
    std::shared_ptr<const CaloProjection> projection_;

    bool building_cut_{false};        ///< the in-flight build is a cut (vs base) build
    bool pending_cut_rebuild_{false}; ///< a cut (re)build was requested
    float cut_built_start_deg_{0.f};  ///< angle the resident cut scene was built at
    float cut_built_end_deg_{0.f};
    float in_flight_cut_start_deg_{0.f}; ///< angle the in-flight cut build is using
    float in_flight_cut_end_deg_{0.f};

    ui::Notifications::ProgressHandle progress_handle_{0};
    // Restoring a cut on the last good base must not mask a failed replacement.
    std::string base_error_;
    std::string cut_error_;
    std::string root_config_key_;
    std::string root_geometry_key_;
};

} // namespace nodehammer::viewer
