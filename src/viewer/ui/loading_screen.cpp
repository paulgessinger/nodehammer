#include "status_ui.hpp"

#include "controls.hpp"
#include "notifications.hpp"

#include <viewer/build_session.hpp>
#include <viewer/project_fs.hpp>
#include <viewer/scene_renderer.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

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

// The mark from docs/assets/icon.svg, which the web shell inlines. Lengths are
// in that file's units, relative to the center of the hexagon.
void drawBrand() {
    auto *draw = ImGui::GetWindowDrawList();
    const auto p = ImGui::GetCursorScreenPos();
    constexpr float scale = 29.f / 852.f;
    constexpr float pi = std::numbers::pi_v<float>;
    const ImVec2 center{p.x + 13.f, p.y + 14.5f};
    const auto polar = [&](float radius, float angle) {
        return ImVec2{center.x + scale * radius * std::cos(angle),
                      center.y + scale * radius * std::sin(angle)};
    };

    const auto hexagon = [&](float corner_distance, float corner_radius, ImU32 color) {
        for (int i = 0; i < 6; ++i) {
            const float angle = (static_cast<float>(i) - 1.5f) * pi / 3.f;
            draw->PathArcTo(polar(corner_distance, angle), scale * corner_radius, angle - pi / 6.f,
                            angle + pi / 6.f);
        }
        draw->PathFillConvex(color);
    };
    hexagon(336.f, 90.f, IM_COL32(54, 68, 143, 255));
    hexagon(186.7f, 60.f, IM_COL32(110, 130, 224, 255));

    // Each track is an arc of radius 232 from the vertex to a hit at distance 312.
    constexpr float track_radius = 232.f;
    constexpr float hit_distance = 312.f;
    constexpr float node_radius = 72.f;
    // ImGui picks segment counts for 1x displays; these stay round on high-DPI ones.
    constexpr int segments = 12;
    const float half_sweep = std::asin(hit_distance / (2.f * track_radius));
    constexpr std::array colors{IM_COL32(255, 146, 51, 255), IM_COL32(240, 66, 159, 255),
                                IM_COL32(53, 203, 239, 255)};
    float hit_angle = -pi / 2.f;
    for (const auto color : colors) {
        const float normal = hit_angle + pi / 2.f;
        draw->PathArcTo(polar(track_radius, normal + pi + half_sweep), scale * track_radius,
                        normal + half_sweep, normal - half_sweep, segments);
        draw->PathStroke(color, ImDrawFlags_None, scale * 62.f);
        draw->AddCircleFilled(polar(hit_distance, hit_angle), scale * node_radius, color,
                              2 * segments);
        hit_angle += 2.f * pi / 3.f;
    }
    draw->AddCircleFilled(center, scale * node_radius, IM_COL32_WHITE, 2 * segments);
    ImGui::Dummy({26, 29});
    ImGui::SameLine(0, 8);
    heading("nodehammer");
}

} // namespace

void renderLoadingScreen(UiState &state, const ViewerUiContext &ctx, bool welcome) {
    const auto phase = ctx.build_session.phase();
    const bool blocked = !ctx.build_error.empty() || phase == BuildPhase::Error ||
                         phase == BuildPhase::WaitingForUser ||
                         (ctx.project && ctx.project->status() == ProjectFsStatus::Error);
    const bool uploading = ctx.has_detector && !ctx.scene_uploaded;
    if (ctx.scene_uploaded || blocked || !ctx.scene_renderer.uploadError().empty() ||
        !(welcome || ctx.archive_fetch_pending || ctx.build_in_progress || uploading ||
          ctx.event_read_pending)) {
        state.chamber.reset();
        return;
    }

    const bool still = ctx.platform_window_state.prefers_reduced_motion;
    drawChamber(state, still);
    // Explore keeps its interactive welcome card or sidebar and progress toasts.
    if (!state.showingPresentationLoader()) {
        return;
    }
    const auto &vp = *ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp.GetWorkCenter(), ImGuiCond_Always, {.5f, .5f});
    ImGui::SetNextWindowSize({std::min(.82f * vp.WorkSize.x, 344.f), 0});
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
