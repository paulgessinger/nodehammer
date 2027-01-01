#include "status_ui.hpp"

#include "controls.hpp"
#include "notifications.hpp"

#include <viewer/build_session.hpp>
#include <viewer/project_fs.hpp>
#include <viewer/scene_renderer.hpp>

#include <algorithm>
#include <array>
#include <cmath>

namespace nodehammer::viewer::ui {
namespace {

// One small alpha sprite in the existing font atlas keeps all the droplets in
// one UI batch. Even a full chamber uses at most 44k of sokol_imgui's 64k vertices.
ImFontAtlasRectId makeDropletSprite(ImFontAtlas &atlas) {
    constexpr int size = 16;
    ImFontAtlasRect rect;
    const auto id = atlas.AddCustomRect(size, size, &rect);
    if (id == ImFontAtlasRectId_Invalid) {
        return id;
    }
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            const float d = std::hypot(static_cast<float>(x) - 7.5f, static_cast<float>(y) - 7.5f);
            const auto alpha = static_cast<ImU8>(255 * std::clamp((7.5f - d) * .5f, 0.f, 1.f));
            auto *pixel = atlas.TexData->GetPixelsAt(rect.x + x, rect.y + y);
            if (atlas.TexData->Format == ImTextureFormat_Alpha8) {
                *static_cast<ImU8 *>(pixel) = alpha;
            } else {
                *static_cast<ImU32 *>(pixel) = IM_COL32(255, 255, 255, alpha);
            }
        }
    }
    return id;
}

void drawChamber(UiState &state, bool still) {
    const auto &vp = *ImGui::GetMainViewport();
    const auto &io = ImGui::GetIO();
    if (!state.chamber || !state.chamber->matches(vp.Size.x, vp.Size.y)) {
        state.chamber.emplace(vp.Size.x, vp.Size.y);
    }
    if (!still) {
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !io.WantCaptureMouse) {
            state.chamber->click(io.MousePos.x - vp.Pos.x, io.MousePos.y - vp.Pos.y);
        }
        state.chamber->advance(io.DeltaTime);
    }

    auto *draw = ImGui::GetBackgroundDrawList();
    if (state.droplet_sprite == ImFontAtlasRectId_Invalid) {
        state.droplet_sprite = makeDropletSprite(*io.Fonts);
    }
    ImFontAtlasRect sprite;
    if (!io.Fonts->GetCustomRect(state.droplet_sprite, &sprite)) {
        return;
    }
    constexpr std::array colors{IM_COL32(196, 224, 226, 0), IM_COL32(120, 214, 198, 0),
                                IM_COL32(230, 185, 128, 0)};
    for (const auto &d : state.chamber->droplets()) {
        const float x = vp.Pos.x + d.x, y = vp.Pos.y + d.y, r = d.radius * 1.2f;
        const auto alpha = static_cast<ImU32>(d.opacity * 255.f);
        draw->AddImage(io.Fonts->TexRef, {x - r, y - r}, {x + r, y + r}, sprite.uv0, sprite.uv1,
                       colors.at(d.color) | (alpha << IM_COL32_A_SHIFT));
    }
}

// Match the six curved spokes of the web shell's nodehammer mark.
void drawBrand() {
    auto *draw = ImGui::GetWindowDrawList();
    const auto p = ImGui::GetCursorScreenPos();
    const ImVec2 center{p.x + 13.f, p.y + 14.f};
    constexpr auto mint = IM_COL32(120, 214, 198, 255);
    constexpr std::array<ImVec2, 6> corners{
        {{0, -13}, {11.25f, -6.5f}, {11.25f, 6.5f}, {0, 13}, {-11.25f, 6.5f}, {-11.25f, -6.5f}}};
    for (const auto &v : corners) {
        const ImVec2 tip{center.x + v.x, center.y + v.y};
        const ImVec2 bend{center.x + .73f * v.x + .4f * v.y, center.y + .73f * v.y - .4f * v.x};
        draw->AddBezierQuadratic(tip, bend, center, mint, 1.5f);
    }
    for (const auto &v : corners) {
        draw->PathLineTo({center.x + v.x, center.y + v.y});
    }
    draw->PathStroke(mint, ImDrawFlags_Closed, 1.5f);
    ImGui::Dummy({26, 28});
    ImGui::SameLine(0, 8);
    heading("nodehammer");
}

} // namespace

void renderLoadingScreen(UiState &state, const ViewerUiContext &ctx) {
    const auto phase = ctx.build_session.phase();
    const bool blocked = !ctx.build_error.empty() || phase == BuildPhase::Error ||
                         phase == BuildPhase::WaitingForUser ||
                         (ctx.project && ctx.project->status() == ProjectFsStatus::Error);
    const bool uploading = ctx.has_detector && !ctx.scene_uploaded;
    if (ctx.scene_uploaded || blocked || !ctx.scene_renderer.uploadError().empty() ||
        !(ctx.archive_fetch_pending || ctx.build_in_progress || uploading ||
          ctx.event_read_pending)) {
        state.chamber.reset();
        return;
    }

    const bool still = ctx.platform_window_state.prefers_reduced_motion;
    drawChamber(state, still);
    const auto &vp = *ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp.GetCenter(), ImGuiCond_Always, {.5f, .5f});
    ImGui::SetNextWindowSize({std::min(.82f * vp.Size.x, 344.f), 0});
    constexpr ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoDocking |
                                       ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoBackground |
                                       ImGuiWindowFlags_NoSavedSettings |
                                       ImGuiWindowFlags_NoFocusOnAppearing;
    ImGui::Begin("##present-loading", nullptr, flags);
    ImGui::PushTextWrapPos();
    drawBrand();
    if (!ctx.cfg.title.empty() && ctx.cfg.title != "nodehammer viewer") {
        ImGui::Spacing();
        heading(ctx.cfg.title.c_str());
    }
    ImGui::Spacing();
    const auto progress = ctx.notifications->currentProgress();
    float fraction = progress ? progress->fraction : -1.f;
    if (fraction < 0.f) {
        fraction = still ? -1.5f : -1.f - static_cast<float>(ImGui::GetTime());
    }
    ImGui::PushStyleColor(ImGuiCol_PlotHistogram, IM_COL32(120, 214, 198, 255));
    ImGui::ProgressBar(fraction, {-1, 4}, "");
    ImGui::PopStyleColor();
    if (progress) {
        ImGui::TextUnformatted(progress->message.data(),
                               progress->message.data() + progress->message.size());
    } else if (ctx.archive_fetch_pending) {
        ImGui::TextDisabled("Loading project…");
    } else if (ctx.build_in_progress) {
        ImGui::TextDisabled("Building scene…");
    } else {
        ImGui::TextDisabled(uploading ? "Uploading scene…" : "Loading events…");
    }
    ImGui::PopTextWrapPos();
    ImGui::End();
}

} // namespace nodehammer::viewer::ui
