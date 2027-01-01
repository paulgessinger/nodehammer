#include "controls.hpp"

#include <inter-regular.h>
#include <inter-semibold.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace nodehammer::viewer::ui {
namespace {

constexpr ImVec4 rgb(unsigned hex, float alpha = 1.f) {
    return {static_cast<float>(hex >> 16) / 255.f, static_cast<float>((hex >> 8) & 255) / 255.f,
            static_cast<float>(hex & 255) / 255.f, alpha};
}

constexpr auto mint = rgb(0x78d6c6);
constexpr auto ink = rgb(0x102825);

} // namespace

void applyViewerStyle() {
    auto &io = ImGui::GetIO();
    // Keep the heading face with its atlas. The icon merge targets the last face.
    io.Fonts->UserData = io.Fonts->AddFontFromMemoryCompressedTTF(
        inter_semibold_compressed_data, inter_semibold_compressed_size, 16.f);
    io.FontDefault = io.Fonts->AddFontFromMemoryCompressedTTF(inter_regular_compressed_data,
                                                              inter_regular_compressed_size, 14.f);

    auto &style = ImGui::GetStyle();
    style.FontSizeBase = 14.f;
    style.WindowPadding = {12, 12};
    style.FramePadding = {8, 5};
    style.ItemSpacing = {6, 6};
    style.ItemInnerSpacing = {6, 4};
    style.WindowRounding = 8;
    style.ChildRounding = style.PopupRounding = 7;
    style.FrameRounding = style.TabRounding = 5;
    style.ScrollbarSize = 10;
    style.GrabRounding = style.ScrollbarRounding = 6;
    style.DockingSeparatorSize = 3;
    style.IndentSpacing = 16;
    style.DisabledAlpha = .55f;

    auto &c = style.Colors;
    c[ImGuiCol_Text] = rgb(0xe8eaed);
    c[ImGuiCol_TextDisabled] = rgb(0x9da2aa);
    c[ImGuiCol_WindowBg] = rgb(0x101113);
    c[ImGuiCol_TitleBg] = c[ImGuiCol_TitleBgCollapsed] = c[ImGuiCol_MenuBarBg] =
        c[ImGuiCol_PopupBg] = rgb(0x1a1b1e);
    c[ImGuiCol_TitleBgActive] = c[ImGuiCol_TableHeaderBg] = rgb(0x24262a);
    c[ImGuiCol_Border] = c[ImGuiCol_Separator] = c[ImGuiCol_TableBorderStrong] = rgb(0x33363a);
    c[ImGuiCol_TableBorderLight] = c[ImGuiCol_TreeLines] = rgb(0x292b2e);
    c[ImGuiCol_Button] = rgb(0x292b2f);
    c[ImGuiCol_FrameBg] = c[ImGuiCol_TabSelected] = c[ImGuiCol_TabDimmedSelected] = rgb(0x303234);
    c[ImGuiCol_Tab] = c[ImGuiCol_TabDimmed] = c[ImGuiCol_ScrollbarBg] = rgb(0x1a1b1e);
    c[ImGuiCol_ScrollbarGrab] = rgb(0x46494d);
    c[ImGuiCol_ScrollbarGrabHovered] = rgb(0x61666c);
    c[ImGuiCol_Header] = rgb(0x242629);
    c[ImGuiCol_CheckboxSelectedBg] = rgb(0x24403c);
    c[ImGuiCol_HeaderHovered] = c[ImGuiCol_FrameBgHovered] = c[ImGuiCol_ButtonHovered] =
        c[ImGuiCol_TabHovered] = rgb(0x3b4245);
    c[ImGuiCol_HeaderActive] = c[ImGuiCol_FrameBgActive] = c[ImGuiCol_ButtonActive] = rgb(0x37534f);
    c[ImGuiCol_TextSelectedBg] = c[ImGuiCol_DockingPreview] = c[ImGuiCol_ResizeGripHovered] =
        c[ImGuiCol_SeparatorHovered] = rgb(0x78d6c6, .4f);
    c[ImGuiCol_ResizeGrip] = rgb(0x78d6c6, .12f);
    c[ImGuiCol_CheckMark] = c[ImGuiCol_SliderGrab] = c[ImGuiCol_SeparatorActive] =
        c[ImGuiCol_ScrollbarGrabActive] = c[ImGuiCol_ResizeGripActive] = c[ImGuiCol_NavCursor] =
            c[ImGuiCol_TabSelectedOverline] = c[ImGuiCol_TextLink] = mint;
    c[ImGuiCol_SliderGrabActive] = rgb(0xa5ebdf);
}

void heading(const char *label) {
    ImGui::PushFont(static_cast<ImFont *>(ImGui::GetIO().Fonts->UserData), 16.f);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    ImGui::PopFont();
}

bool primaryButton(const char *label, ImVec2 size) {
    ImGui::PushStyleColor(ImGuiCol_Button, mint);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, rgb(0x96e4d7));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, rgb(0x57c2b0));
    ImGui::PushStyleColor(ImGuiCol_Text, ink);
    const bool pressed = ImGui::Button(label, size);
    ImGui::PopStyleColor(4);
    return pressed;
}

bool segmented(const char *id, int &selected, std::span<const char *const> labels) {
    ImGui::PushID(id);
    const float available = ImGui::GetContentRegionAvail().x;
    float width = 4.f;
    for (const char *label : labels) {
        width += ImGui::CalcTextSize(label).x + 18.f;
    }
    if (width > available) {
        ImGui::SetNextItemWidth(-1.f);
        const bool changed =
            ImGui::Combo("##choice", &selected, labels.data(), static_cast<int>(labels.size()));
        ImGui::PopID();
        return changed;
    }

    ImGui::BeginGroup();
    const auto pos = ImGui::GetCursorScreenPos();
    const float height = ImGui::GetFrameHeight() + 2.f;
    ImGui::GetWindowDrawList()->AddRectFilled(pos, {pos.x + width, pos.y + height},
                                              ImGui::GetColorU32(rgb(0x222427)), 7.f);
    float x = pos.x + 2.f;
    // Normal frame padding pushes labels down in the shorter inset buttons.
    // Center the line box, then lift it one pixel to balance Inter's descenders.
    const float button_height = height - 4.f;
    const float label_top = (button_height - ImGui::GetTextLineHeight()) * .5f - 1.f;
    ImGui::PushStyleVarY(ImGuiStyleVar_FramePadding, std::max(0.f, label_top));
    ImGui::PushStyleVarY(ImGuiStyleVar_ButtonTextAlign, 0.f);
    ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(0, 0, 0, 0));
    const int before = selected;
    int i = 0;
    for (const char *label : labels) {
        // Main menu bars use horizontal layout and advance after each item.
        ImGui::SetCursorScreenPos({x, pos.y + 2.f});
        const ImVec2 size{ImGui::CalcTextSize(label).x + 18.f, button_height};
        if (i == before ? primaryButton(label, size) : ImGui::Button(label, size)) {
            selected = i;
        }
        x += size.x;
        ++i;
    }
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
    ImGui::EndGroup();
    ImGui::PopID();
    return selected != before;
}

bool toggle(const char *label, bool &value) {
    const auto pos = ImGui::GetCursorScreenPos();
    const float h = ImGui::GetFrameHeight();
    const float width = ImGui::CalcTextSize(label).x + 34.f;
    const bool pressed = ImGui::InvisibleButton(label, {width, h}, ImGuiButtonFlags_EnableNav);
    if (pressed) {
        value = !value;
    }
    auto &draw = *ImGui::GetWindowDrawList();
    const float y = pos.y + h * .5f;
    const bool hover = ImGui::IsItemHovered();
    const auto track =
        value ? (hover ? rgb(0x96e4d7) : mint) : (hover ? rgb(0x606369) : rgb(0x43454a));
    draw.AddRectFilled({pos.x, y - 7.5f}, {pos.x + 26.f, y + 7.5f}, ImGui::GetColorU32(track), 8.f);
    draw.AddCircleFilled({pos.x + (value ? 18.5f : 7.5f), y}, 5.5f,
                         ImGui::GetColorU32(value ? ink : rgb(0xfafafa)));
    draw.AddText({pos.x + 34.f, y - ImGui::GetFontSize() * .5f}, ImGui::GetColorU32(ImGuiCol_Text),
                 label);
    return pressed;
}

bool slider(const char *label, float &value, float min, float max, const char *format) {
    ImGui::PushID(label);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    const float remaining = ImGui::GetContentRegionAvail().x;
    if (remaining > 205.f) {
        ImGui::SameLine(ImGui::GetCursorPosX() + 84.f);
    }
    // Keep ImGui's keyboard, navigation and edit lifetime on the entire track.
    // The value readout is drawn separately so deactivation still commits cuts.
    ImGui::SetNextItemWidth(-72.f);
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, 0.f);
    ImGui::PushStyleVar(ImGuiStyleVar_GrabMinSize, 10.f);
    const bool changed =
        ImGui::SliderFloat("##track", &value, min, max, format, ImGuiSliderFlags_NoInput);
    ImGui::PopStyleVar(2);
    if (ImGui::IsItemVisible()) {
        auto &draw = *ImGui::GetWindowDrawList();
        const auto a = ImGui::GetItemRectMin();
        const auto b = ImGui::GetItemRectMax();
        const float y = (a.y + b.y) * .5f;
        const float x =
            std::lerp(a.x + 7.f, b.x - 7.f, std::clamp((value - min) / (max - min), 0.f, 1.f));
        const auto track = ImGui::GetColorU32(ImGuiCol_FrameBg);
        const auto accent = ImGui::GetColorU32(ImGuiCol_CheckMark);
        draw.AddRectFilled({a.x, y - 3}, {b.x, y + 3}, track, 3);
        draw.AddRectFilled({a.x, y - 3}, {x, y + 3}, accent, 3);
        const bool hover =
            ImGui::IsItemHovered() || ImGui::IsItemActive() || ImGui::IsItemFocused();
        draw.AddCircleFilled({x, y}, hover ? 8.f : 7.f, ImGui::GetColorU32(ImGuiCol_Text));
        draw.AddCircleFilled({x, y}, 4.f, accent);
        char text[48];
        std::snprintf(text, sizeof(text), format, static_cast<double>(value));
        const auto size = ImGui::CalcTextSize(text);
        draw.AddRectFilled({b.x + 8, a.y}, {b.x + 72, b.y}, track, 6);
        draw.AddText({b.x + 40 - size.x * .5f, y - size.y * .5f}, ImGui::GetColorU32(ImGuiCol_Text),
                     text);
    }
    ImGui::PopID();
    return changed;
}

} // namespace nodehammer::viewer::ui
