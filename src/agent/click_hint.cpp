#include "agent/click_hint.h"

#include <algorithm>

#include "common/language.h"
#include "imgui.h"

namespace lens {
namespace {

using When = script::Input::When;

constexpr ImU32 kFrame = IM_COL32(255, 176, 32, 255), kAlways = IM_COL32(120, 200, 255, 255), kGame = IM_COL32(130, 220, 130, 255), kText = IM_COL32_WHITE, kFaint = IM_COL32(190, 190, 190, 255), kGone = IM_COL32(255, 120, 100, 255);
constexpr std::size_t kMostScripts = 6;

struct Line {
    std::string text;
    float scale;
    ImU32 color;
};

}  // namespace

std::string keys_of(const script::ScriptInfo& script, When when) {
    std::string out;
    for (const auto& i : script.inputs)
        if (i.when == when) out += (out.empty() ? "" : tr(", ", "、")) + i.keys;
    return out;
}

void show_keys(const script::ScriptInfo& script) {
    const auto part = [&](When when, ImU32 color, const char* title, const char* about) {
        const std::string keys = keys_of(script, when);
        if (keys.empty()) return;
        ImGui::SameLine();
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(color), "%s%s", title, keys.c_str());
        ImGui::SetItemTooltip("%s", about);
    };
    part(When::Click, kFrame, tr("in click mode: ", "点击模式："), tr("Only in click mode. Insert switches to it", "只在点击模式有效，按 Insert 切换"));
    part(When::Always, kAlways, tr("keys: ", "按键："), tr("At any time, in click mode and during play", "随时有效，点击模式和游戏中都可以用"));
    part(When::Game, kGame, tr("during play: ", "游戏中："), tr("Only during play, not in click mode or while the panel is open", "只在游戏中有效，点击模式和打开面板时不触发"));
}

void draw_click_hint(const std::string& selected, bool destroyed, const std::vector<script::ScriptInfo>& scripts, const script::ScriptInfo& console) {
    std::vector<Line> lines{{tr("Click mode", "点击模式"), 1.7f, kFrame}};
    if (selected.empty()) lines.push_back({tr("Nothing is selected in the panel", "面板里没有选中的对象"), 1.25f, kFaint});
    else lines.push_back({tr("Selected: ", "选中：") + selected + (destroyed ? tr(" (destroyed)", "（已销毁）") : ""), 1.25f, destroyed ? kGone : kText});

    const auto list = [&](const char* title, When when, ImU32 color) {
        std::vector<std::string> waiting;
        const auto add = [&](const script::ScriptInfo& s, const std::string& name) {
            if (s.state != script::ScriptInfo::State::Running) return;
            if (const std::string keys = keys_of(s, when); !keys.empty()) waiting.push_back(name + tr(" (", "（") + keys + tr(")", "）"));
        };
        for (const auto& s : scripts) add(s, s.mod ? s.mod->name : script::shown(s.file));
        add(console, tr("Console", "控制台"));
        if (waiting.empty()) return false;
        lines.push_back({title, 1.25f, kText});
        // A single one that is too many takes no more room than the line that would stand for it.
        const std::size_t shown = waiting.size() > kMostScripts + 1 ? kMostScripts : waiting.size();
        for (std::size_t i = 0; i < shown; ++i) lines.push_back({waiting[i], 1.25f, color});
        if (shown < waiting.size()) lines.push_back({tr("and more: ", "还有：") + std::to_string(waiting.size() - shown), 1.25f, kFaint});
        return true;
    };
    bool any = list(tr("Only in click mode:", "只在点击模式有效："), When::Click, kFrame);
    any |= list(tr("In click mode and during play:", "点击模式和游戏中都有效："), When::Always, kAlways);
    any |= list(tr("Only during play, not now:", "只在游戏中有效，现在不触发："), When::Game, kGame);
    if (!any) lines.push_back({tr("No running script waits for keys or clicks", "没有正在运行的脚本等待按键或点击"), 1.25f, kFaint});
    lines.push_back({tr("Insert: back to the game", "按 Insert 回到游戏"), 1.0f, kFaint});

    const ImVec2 screen = ImGui::GetIO().DisplaySize;
    const float font = ImGui::GetFontSize(), thick = std::max(3.0f, font * 0.25f), pad = font * 0.8f, gap = font * 0.3f, widest = screen.x * 0.9f - 2 * pad;
    ImDrawList* draw = ImGui::GetBackgroundDrawList();
    draw->AddRect(ImVec2(thick / 2, thick / 2), ImVec2(screen.x - thick / 2, screen.y - thick / 2), kFrame, 0, 0, thick);

    // Long names are wrapped rather than cut.
    std::vector<ImVec2> sizes;
    ImVec2 all(0, -gap);
    for (const Line& l : lines) {
        sizes.push_back(ImGui::GetFont()->CalcTextSizeA(font * l.scale, FLT_MAX, widest, l.text.c_str()));
        all.x = std::max(all.x, sizes.back().x);
        all.y += sizes.back().y + gap;
    }
    const float left = (screen.x - all.x) / 2, top = thick + font;
    const ImVec2 from(left - pad, top - pad / 2), to(left + all.x + pad, top + all.y + pad / 2);
    draw->AddRectFilled(from, to, IM_COL32(0, 0, 0, 190), 8);
    draw->AddRect(from, to, kFrame, 8, 0, std::max(1.0f, thick / 3));
    float y = top;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        draw->AddText(ImGui::GetFont(), font * lines[i].scale, ImVec2((screen.x - sizes[i].x) / 2, y), lines[i].color, lines[i].text.c_str(), nullptr, widest);
        y += sizes[i].y + gap;
    }
}

}  // namespace lens
