#include "agent/console_view.h"

#include <algorithm>
#include <cfloat>

#include "agent/style.h"
#include "common/language.h"
#include "imgui.h"

namespace lens {

using State = script::ScriptInfo::State;

void ConsoleView::update() {
    output_.read(tap_);
    const bool busy = host_.console().state != State::Stopped;
    if (busy_ && !busy) output_.forget();  // it was reset, and its variables are gone
    busy_ = busy;
}

void ConsoleView::draw(bool look_only) {
    const ImGuiStyle& style = ImGui::GetStyle();
    const float line = look_only ? 0 : ImGui::GetFrameHeight() + style.ItemSpacing.y;
    const float room = std::max(ImGui::GetContentRegionAvail().y - line, 1.0f);
    // What was typed last is right above the place to type.
    const float high = output_.empty() ? 0 : output_.height(ImGui::GetContentRegionAvail().x, room);
    const float top = ImGui::GetCursorPosY();
    if (high > 0) {
        ImGui::SetCursorPosY(top + room - high);
        output_.draw(high);
    } else {
        ImGui::PushTextWrapPos(0);
        ImGui::TextColored(kDim, "%s", tr("Results appear here. Lens.selected() is the object that is selected in the panel.", "结果显示在这里。Lens.selected() 是面板里选中的对象。"));
        ImGui::PopTextWrapPos();
    }
    if (look_only) return;
    ImGui::SetCursorPosY(top + room + style.ItemSpacing.y);
    const auto info = host_.console();
    const bool busy = info.state != State::Stopped;
    const float reset = ImGui::CalcTextSize(tr("Reset", "重置")).x + style.FramePadding.x * 2 + style.ItemSpacing.x;
    ImGui::BeginDisabled(info.state == State::Stuck);
    if (const auto code = input_.draw(busy ? -reset : -FLT_MIN, output_.code(), host_.folder() / "lib")) host_.evaluate(*code);
    if (busy) {
        ImGui::SameLine();
        if (ImGui::Button(tr("Reset", "重置"))) host_.reset_console();
        ImGui::SetItemTooltip("%s", tr("Ends what the console started and forgets its variables", "停止控制台里启动的内容，并清除其中的变量"));
    }
    ImGui::EndDisabled();
}

}  // namespace lens
