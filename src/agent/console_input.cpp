#include "agent/console_input.h"

#include "common/language.h"
#include "imgui_internal.h"
#include "misc/cpp/imgui_stdlib.h"

namespace lens {

int ConsoleInput::on_input(ImGuiInputTextCallbackData* data) {
    if (!hints_.apply(data) && data->EventFlag == ImGuiInputTextFlags_CallbackHistory) {
        const int last = static_cast<int>(history_.size()) - 1;
        int& at = recalled_;
        if (data->EventKey == ImGuiKey_UpArrow) at = at < 0 ? last : at > 0 ? at - 1 : 0;
        else if (at >= 0) at = at < last ? at + 1 : -1;
        data->DeleteChars(0, data->BufTextLen);
        if (at >= 0) data->InsertChars(0, history_[static_cast<std::size_t>(at)].c_str());
        hints_.quiet();
    }
    const bool any = data->HasSelection();
    begin_ = static_cast<std::size_t>(any ? data->SelectionStart : data->CursorPos);
    end_ = static_cast<std::size_t>(any ? data->SelectionEnd : data->CursorPos);
    return 0;
}

std::optional<std::string> ConsoleInput::draw(float width, const std::string& before, const std::filesystem::path& modules) {
    std::optional<std::string> run;
    if (focus_ && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        ImGui::SetKeyboardFocusHere();
        focus_ = false;
    }
    const ImGuiID field = ImGui::GetID("##console");
    if (ImGui::GetActiveID() == field) hints_.keys(text_);
    ImGui::SetNextItemWidth(width);
    // Tab asks for the callback too, so that it does not move on to the next control.
    const bool entered = ImGui::InputTextWithHint("##console", tr("Lua, runs at once: Lens.class('Player').Instance.health", "Lua，回车即执行：Lens.class('Player').Instance.health"), &text_,
                                                  ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackHistory | ImGuiInputTextFlags_CallbackCompletion | ImGuiInputTextFlags_CallbackAlways,
                                                  [](ImGuiInputTextCallbackData* data) { return static_cast<ConsoleInput*>(data->UserData)->on_input(data); }, this);
    const ImVec2 from = ImGui::GetItemRectMin(), to = ImGui::GetItemRectMax(), padding = ImGui::GetStyle().FramePadding;
    if (entered && !text_.empty()) {
        run = text_;
        if (history_.empty() || history_.back() != text_) history_.push_back(text_);
        text_.clear();
        begin_ = end_ = 0;
        recalled_ = -1;
        ImGui::SetKeyboardFocusHere(-1);
    }
    CodeHints::Field hints{this, text_, begin_, end_, ImGui::GetActiveID() == field, focus_, before, {modules}, {}, ImVec4(from.x, from.y, to.x, to.y)};
    const ImGuiInputTextState* state = ImGui::GetInputTextState(field);
    const float left = from.x + padding.x - (state ? state->Scroll.x : 0);
    hints.place = [&](std::size_t at) { return ImVec2(left + lens::width(text_.data(), text_.data() + at), from.y + padding.y); };
    if (hints_.draw(hints)) focus_ = true;
    return run;
}

}  // namespace lens
