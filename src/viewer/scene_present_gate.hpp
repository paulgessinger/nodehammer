#pragma once

namespace nodehammer::viewer {

/// Snapshot of the Boolean-cut pipeline that decides when the scene is "done"
/// for consumers that must see the finished view: the headless screenshot and
/// the embed `ScenePresented` event. GPU-free so the gate is unit-testable; the
/// App fills it from its upload flags and BuildController each frame.
struct BooleanCutStatus {
    bool enabled{false};            ///< cfg.boolean_cut
    bool cut_uploaded{false};       ///< a cut bake is GPU-resident
    bool cut_upload_pending{false}; ///< a cut bake landed and is still uploading
    bool build_in_progress{false};  ///< any (base or cut) build is running
    bool rebuild_pending{false};    ///< a cut (re)build is queued for the next poll
    float built_start_deg{0.f};     ///< angle the resident cut was built at
    float built_end_deg{0.f};
    float committed_start_deg{0.f}; ///< the committed cut angle (cfg)
    float committed_end_deg{0.f};
};

/// True when nothing is left to wait for: the Boolean cut is off, or its bake is
/// resident, no rebuild is queued, and it was built at the committed angle (the
/// same freshness test render() uses to choose the cut renderer).
[[nodiscard]] constexpr bool booleanCutSettled(const BooleanCutStatus &s) {
    return !s.enabled ||
           (s.cut_uploaded && !s.rebuild_pending && s.built_start_deg == s.committed_start_deg &&
            s.built_end_deg == s.committed_end_deg);
}

/// True when the cut is enabled but unsettled and nothing in flight can settle
/// it: no build running, no rebuild queued, no bake waiting to upload. That is
/// the state after a failed cut build or cut upload (or a stale bake whose
/// angle moved without a commit) — waiting longer would wait forever.
[[nodiscard]] constexpr bool booleanCutStalled(const BooleanCutStatus &s) {
    return s.enabled && !booleanCutSettled(s) && !s.build_in_progress && !s.rebuild_pending &&
           !s.cut_upload_pending;
}

/// Whether the frame just rendered may be announced as the presented scene.
/// `frame_drew_cut` is whether that frame drew the baked cut scene. With the
/// cut enabled, announce only the frame that shows the settled cut — unless the
/// cut has stalled, in which case announce the base (shader-cut) frame rather
/// than never announcing at all.
[[nodiscard]] constexpr bool scenePresentable(const BooleanCutStatus &s, bool frame_drew_cut) {
    if (!s.enabled) {
        return true;
    }
    if (booleanCutSettled(s)) {
        return frame_drew_cut;
    }
    return booleanCutStalled(s);
}

} // namespace nodehammer::viewer
