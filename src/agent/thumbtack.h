#pragma once
#include "agent/style.h"
#include "common/language.h"
#include "imgui.h"
#include "imgui_internal.h"

namespace lens {

// Seen from the side: upright while pinned, lying at an angle otherwise.
inline void draw_thumbtack(ImDrawList* draw, ImVec2 middle, float size, bool pinned) {
    const float unit = size / 16, turn = pinned ? 0.0f : 0.7071f, stand = pinned ? 1.0f : 0.7071f;
    const auto point = [&](float x, float y) { return ImVec2(middle.x + (x * stand - y * turn) * unit, middle.y + (x * turn + y * stand) * unit); };
    const ImU32 color = pinned ? ImGui::GetColorU32(kWarn) : ImGui::GetColorU32(ImGuiCol_Text, 0.6f);
    const ImVec2 head[] = {point(-3.5f, -6.5f), point(3.5f, -6.5f), point(3.5f, -4.5f), point(-3.5f, -4.5f)};
    const ImVec2 body[] = {point(-2, -4.5f), point(2, -4.5f), point(4.5f, 1), point(-4.5f, 1)};
    draw->AddConvexPolyFilled(head, 4, color);
    draw->AddConvexPolyFilled(body, 4, color);
    draw->AddLine(point(0, 1), point(0, 6.5f), color, unit * 1.5f);
}

// A thumbtack in the title bar of the current window; to be called right after ImGui::Begin(), whatever that returned.
// A pinned window stays in view while the game has the mouse. True if it was clicked.
inline bool title_thumbtack(bool pinned, const char* tip) {
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    const ImRect bar = window->TitleBarRect();
    const float size = ImGui::GetFontSize(), pad = ImGui::GetStyle().FramePadding.x;
    const ImVec2 at(bar.Max.x - pad - size, bar.GetCenter().y - size / 2);
    const ImRect box(at, ImVec2(at.x + size, at.y + size));
    const ImGuiID id = window->GetID("##thumbtack");

    ImGui::PushClipRect(bar.Min, bar.Max, false);
    ImGui::ItemAdd(box, id, nullptr, ImGuiItemFlags_NoNav);
    bool hovered = false, held = false;
    const bool clicked = ImGui::ButtonBehavior(box, id, &hovered, &held);
    if (hovered) window->DrawList->AddRectFilled(box.Min, box.Max, ImGui::GetColorU32(ImGuiCol_ButtonHovered), 3);
    draw_thumbtack(window->DrawList, box.GetCenter(), size, pinned);
    ImGui::PopClipRect();
    if (hovered) ImGui::SetTooltip("%s", tip);
    return clicked;
}

inline const char* take_out_tip() { return tr("Pin: takes this out into a small window, which stays in view while you play", "钉住：弹出成小窗口，游戏时也显示"); }

// The same among other controls, as high as a button. Takes a part of the panel out into a window of its own.
inline bool thumbtack_button(const char* id) {
    const float high = ImGui::GetFrameHeight(), size = ImGui::GetFontSize();
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton(id, ImVec2(size, high));
    ImDrawList* draw = ImGui::GetWindowDrawList();
    if (ImGui::IsItemHovered()) draw->AddRectFilled(at, ImVec2(at.x + size, at.y + high), ImGui::GetColorU32(ImGuiCol_ButtonHovered), 3);
    draw_thumbtack(draw, ImVec2(at.x + size / 2, at.y + high / 2), size, false);
    ImGui::SetItemTooltip("%s", take_out_tip());
    return clicked;
}

// One of several, of which one is shown. Flat unless it is that one.
inline bool switch_button(const char* label, bool on) {
    ImGui::PushStyleColor(ImGuiCol_Button, on ? ImGui::GetStyleColorVec4(ImGuiCol_TabSelected) : ImVec4(0, 0, 0, 0));
    const bool clicked = ImGui::Button(label);
    ImGui::PopStyleColor();
    return clicked;
}

}  // namespace lens
