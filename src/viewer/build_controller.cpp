#include "build_controller.hpp"

#include <diagnostics.hpp>
#include <viewer/calo_projection.hpp>

#include <chrono>
#include <cstdio>
#include <format>
#include <iostream>
#include <limits>
#include <print>
#include <string>
#include <utility>

namespace nodehammer::viewer {

void BuildController::configure(ui::Notifications *notifications, Callbacks callbacks) {
    notifications_ = notifications;
    cb_ = std::move(callbacks);
}

void BuildController::setRootConfigKey(std::string key) {
    root_config_key_ = std::move(key);
    session_.setRootKeys(root_config_key_, root_geometry_key_);
    clearError();
}

void BuildController::setRootGeometryKey(std::string key) {
    root_geometry_key_ = std::move(key);
    session_.setRootKeys(root_config_key_, root_geometry_key_);
    clearError();
}

void BuildController::setRootKeys(std::string config_key, std::string geometry_key) {
    root_config_key_ = std::move(config_key);
    root_geometry_key_ = std::move(geometry_key);
    session_.setRootKeys(root_config_key_, root_geometry_key_);
    clearError();
}

void BuildController::setProjectError(std::string message) { base_error_ = std::move(message); }

void BuildController::reset() {
    resident_ = {};
    projection_.reset();
    pending_ = {};
    root_config_key_.clear();
    root_geometry_key_.clear();
    session_.setRootKeys({}, {});
    pending_cut_rebuild_ = false;
    clearError();
}

void BuildController::startBuild(const BaseInputs &base,
                                 std::optional<tessellation::WedgeCutParams> wedge,
                                 const AngleCut &cut) {
    start_time_ = std::chrono::steady_clock::now();
    building_cut_ = wedge.has_value();
    if (building_cut_) {
        in_flight_cut_start_deg_ = cut.start_deg;
        in_flight_cut_end_deg_ = cut.end_deg;
    }
    job_.start(base.inputs, base.config_label, base.geometry_label, wedge);
    in_progress_ = true;
    if (notifications_ != nullptr) {
        progress_handle_ = notifications_->startProgress("Preparing scene...");
        updateProgress();
    }
}

void BuildController::updateProgress() {
    if (progress_handle_ == 0 || notifications_ == nullptr) {
        return;
    }
    std::string label = building_cut_ ? "Preparing capped cut..." : "Preparing scene...";
    float frac = -1.0f;
    const auto phase = job_.phase();
    if (phase == SceneBuildJob::Phase::Bounds || phase == SceneBuildJob::Phase::Cutting) {
        const auto total = job_.wedgeCutTotal();
        const auto processed = job_.wedgeCutProcessed();
        const auto stage =
            phase == SceneBuildJob::Phase::Bounds ? "Calculating cut bounds" : "Applying cut";
        label = stage;
        if (total > 0) {
            frac = static_cast<float>(processed) / static_cast<float>(total);
            label = std::format("{} ({}/{} placements)", stage, processed, total);
        }
    } else if (phase == SceneBuildJob::Phase::Tessellating) {
        const auto total = job_.tessellationTotal();
        const auto processed = job_.tessellationProcessed();
        const auto stage = building_cut_ ? "Building capped geometry" : "Building geometry";
        label = stage;
        if (total > 0) {
            frac = static_cast<float>(processed) / static_cast<float>(total);
            label = std::format("{} ({}/{} nodes)", stage, processed, total);
        }
    } else if (phase == SceneBuildJob::Phase::PreparingCut) {
        label = "Preparing cut geometry...";
    } else if (phase == SceneBuildJob::Phase::PreparingTessellation) {
        label = "Preparing tessellation...";
    } else if (phase == SceneBuildJob::Phase::Pruning) {
        label = "Removing cut subtrees...";
    } else if (phase == SceneBuildJob::Phase::Finalizing) {
        label = "Finalizing scene...";
    }
    notifications_->updateProgress(progress_handle_, frac, label);
}

void BuildController::finishBuild(const AngleCut &cut, const BuildSessionInputs *replacement) {
    auto built = job_.take();
    in_progress_ = false;
    // A close, root change or file edit can supersede an in-flight job.
    // Drain it without publishing a stale scene or surfacing stale errors.
    const bool superseded =
        building_cut_ ? !resident_.inputs
                      : !pending_.inputs || session_.phase() != BuildPhase::Consumed ||
                            (replacement && replacement->input_hash != pending_.input_hash);
    if (!superseded) {
        // Both channels, in order: what the build observed, then — if it could
        // not deliver at all — the failure itself, which arrives as a value here
        // because the build ran on another thread of control
        // (docs/error-model.md).
        for (const auto &d : built.diags.items()) {
            std::println(stderr, "scene_build: {} {}", d.code, d.message);
            // Routine build summaries belong in the log; only actionable
            // diagnostics should interrupt the viewer with a toast.
            if (notifications_ != nullptr && d.severity >= diagnostics::Severity::Warning) {
                notifications_->diagnostic(d);
            }
        }
        if (built.failure && notifications_ != nullptr) {
            notifications_->diagnostic(built.failure->diagnostic());
        }
        auto &error = building_cut_ ? cut_error_ : base_error_;
        if (!built.failure) {
            const auto build_ms = std::chrono::duration<double, std::milli>(
                                      std::chrono::steady_clock::now() - start_time_)
                                      .count();
            std::println("viewer: tessellation complete ({:.1f} ms, {} nodes, {} mesh assets, "
                         "{} materials)",
                         build_ms, built.scene->nodes.size(), built.scene->meshAssets.size(),
                         built.scene->materials.size());
            if (progress_handle_ != 0 && notifications_ != nullptr) {
                notifications_->finishProgress(progress_handle_, "Tessellation complete");
                progress_handle_ = 0;
            }
            if (building_cut_) {
                // Boolean-cut bake → cut renderer. Record the angle it was built
                // at (not the live cfg, which may have moved during the build) so
                // the render selector knows whether it's still fresh.
                cut_built_start_deg_ = in_flight_cut_start_deg_;
                cut_built_end_deg_ = in_flight_cut_end_deg_;
                if (cb_.on_cut_scene_ready) {
                    cb_.on_cut_scene_ready(std::move(built.scene));
                }
            } else {
                // Material, selection and tessellation edits do not affect
                // the uncut source. Reuse its surfaces and projected events.
                if (!resident_.inputs || resident_.geometry_hash != pending_.geometry_hash ||
                    resident_.inputs->config->calorimeterVolumes !=
                        pending_.inputs->config->calorimeterVolumes) {
                    projection_.reset();
                    try {
                        projection_ = CaloProjection::build(
                            *pending_.inputs->scene, pending_.inputs->config->calorimeterVolumes);
                    } catch (const std::exception &projection_error) {
                        std::println(stderr, "viewer: using default calorimeter surfaces: {}",
                                     projection_error.what());
                    }
                }
                resident_ = std::move(pending_);
                if (cb_.on_base_scene_ready) {
                    cb_.on_base_scene_ready(std::move(built.scene));
                }
            }
            error.clear();
        } else {
            // Already surfaced as a toast above; this is the persistent
            // status-bar copy, and `what()` is the whole reason rather than the
            // first line of a list someone had to search.
            std::println(stderr, "scene_build: {} {}", built.failure->code(),
                         built.failure->what());
            error = built.failure->what();
        }
    }
    // Starting a base build dropped the previous cut. Bake the base we
    // actually kept, even if the replacement failed or was superseded.
    if (!building_cut_ && resident_.inputs && cut.enabled) {
        pending_cut_rebuild_ = true;
    }
    pending_ = {};
    if (progress_handle_ != 0 && notifications_ != nullptr) {
        notifications_->cancelProgress(progress_handle_);
        progress_handle_ = 0;
    }
}

void BuildController::poll(ProjectFs *project, const AngleCut &cut, bool cut_uploaded,
                           double stationary_frame_ms) {
    // Resolve any changes before installing a completed build. A backend
    // swap or an unrelated edit may still deliver byte-identical inputs.
    if (project != nullptr) {
        project->poll();
        session_.refresh(*project);
    }
    if (in_progress_) {
        updateProgress();
        // The cooperative browser backend gets just one slice per animation
        // frame. At ~30 Hz or slower a static preview leaves room to spend
        // about half a frame tessellating. Input restores the usual 8 ms.
        const bool longer_slice = building_cut_ && stationary_frame_ms >= 30. &&
                                  job_.phase() == SceneBuildJob::Phase::Tessellating;
        const bool ready = longer_slice ? job_.poll(16'000'000) : job_.poll();
        if (!ready) {
            return;
        }
    }
    auto inputs = project ? session_.takeInputs() : nullptr;
    if (in_progress_) {
        finishBuild(cut, inputs.get());
    }

    if (inputs) {
        if (resident_.inputs && inputs->input_hash == resident_.input_hash) {
            // Same source and config. Reuse the base and any surviving cut.
            base_error_.clear();
            resident_.config_label = std::move(inputs->config_key);
            resident_.geometry_label = std::move(inputs->geometry_key);
        } else {
            pending_ = {
                std::make_shared<tessellation::BuildInputs>(
                    std::make_shared<const config::NHConfig>(std::move(inputs->config.config)),
                    std::make_shared<const ir::semantic::Scene>(std::move(inputs->import.scene))),
                std::move(inputs->config_key), std::move(inputs->geometry_key), inputs->input_hash,
                inputs->geometry_hash};
            if (cb_.on_project_build_starting) {
                cb_.on_project_build_starting();
            }
            cut_error_.clear();
            pending_cut_rebuild_ = false;
            startBuild(pending_, std::nullopt, cut);
        }
    }

    // Boolean-cut (re)build: re-tessellate the wedge cut from the
    // cached pristine scene (never from already-cut geometry). Skipped if a
    // resident cut already matches the committed angle.
    const bool cut_fresh =
        cut_uploaded && cut_built_start_deg_ == cut.start_deg && cut_built_end_deg_ == cut.end_deg;
    if (pending_cut_rebuild_ && !in_progress_ && resident_.inputs) {
        pending_cut_rebuild_ = false;
        if (cut.enabled && !cut_fresh) {
            startBuild(resident_, tessellation::WedgeCutParams{cut.start_deg, cut.end_deg}, cut);
        }
    }
}

} // namespace nodehammer::viewer
