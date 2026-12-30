#include "agent/console_output.h"

#include <algorithm>
#include <string_view>

#include "agent/style.h"
#include "common/language.h"
#include "imgui.h"

namespace lens {

namespace {
constexpr std::size_t kLines = 200, kRan = 100, kLongest = 4000;
constexpr float kMargin = 4;

std::string shortened(std::string text, bool typed) {
    // An AI may run whole programs here. Their first line is enough to tell them apart.
    if (const std::size_t end = text.find('\n'); typed && end != text.npos) text = text.substr(0, end) + " ...";
    if (text.size() > kLongest) {
        std::size_t end = kLongest;
        while (end && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) --end;  // not within a character
        text = text.substr(0, end) + " ...";
    }
    return text;
}

float room(float width) { return std::max(width - ImGui::GetStyle().ScrollbarSize - 2 * kMargin, 1.0f); }
}  // namespace

void ConsoleOutput::read(LogTap& tap) {
    tap.each_after(seen_, [&](const LogTap::Line& l) {
        seen_ = l.number;
        if (l.source != LogSource::Script) return;
        constexpr std::string_view kCode = "> ", kResult = "[console] ";  // see ScriptHost::run_console
        const bool typed = l.text.starts_with(kCode);
        if (!typed && !l.text.starts_with(kResult)) return;
        if (typed) keep(l.text.substr(kCode.size()));
        lines_.push_back({l.kind, typed, shortened(l.text.substr(typed ? 0 : kResult.size()), typed)});
        if (typed) to_end_ = true;
        if (lines_.size() > kLines) lines_.pop_front();
    });
}

// Each piece is on its own, so what is local in one is unknown in the next.
void ConsoleOutput::keep(const std::string& code) {
    if (!parses_ || (code.find('=') == code.npos && code.find("function") == code.npos) || code.size() > 100000 || !parses_(code)) return;
    ran_.push_back("do " + code + "\nend\n");
    if (ran_.size() > kRan) ran_.pop_front();
    code_.clear();
    for (const std::string& each : ran_) code_ += each;
}

float ConsoleOutput::height(float width, float most) const {
    float sum = 2 * kMargin;
    for (auto l = lines_.rbegin(); l != lines_.rend() && sum < most; ++l)
        sum += ImGui::CalcTextSize(l->text.c_str(), nullptr, false, room(width)).y + ImGui::GetStyle().ItemSpacing.y;
    return std::min(sum, most);
}

void ConsoleOutput::draw(float height) {
    const float wrap = room(ImGui::GetContentRegionAvail().x);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(kMargin, kMargin));
    const bool visible = ImGui::BeginChild("##output", ImVec2(0, height), ImGuiChildFlags_AlwaysUseWindowPadding);
    ImGui::PopStyleVar();
    if (visible) {
        const bool at_end = ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 1;
        // Typing goes on in the field below, which would keep the usual menus from opening.
        const bool asked = ImGui::IsMouseReleased(ImGuiMouseButton_Right) && ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
        if (asked) menu_.clear();
        for (const Line& l : lines_) {
            ImGui::PushStyleColor(ImGuiCol_Text, l.typed ? kDim : l.kind == LogKind::Error ? kBad : l.kind == LogKind::Warning ? kWarn : ImGui::GetStyleColorVec4(ImGuiCol_Text));
            ImGui::PushTextWrapPos(kMargin + wrap);
            ImGui::TextUnformatted(l.text.c_str(), l.text.c_str() + l.text.size());
            ImGui::PopTextWrapPos();
            ImGui::PopStyleColor();
            if (asked && ImGui::IsMouseHoveringRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax())) menu_ = l.typed ? l.text.substr(2) : l.text;
        }
        if (at_end || to_end_) ImGui::SetScrollHereY(1);
        to_end_ = false;
        if (asked) ImGui::OpenPopup("menu");
        if (ImGui::BeginPopup("menu")) {
            if (ImGui::MenuItem(tr("Copy", "复制"), nullptr, false, !menu_.empty())) ImGui::SetClipboardText(menu_.c_str());
            if (ImGui::MenuItem(tr("Copy all", "全部复制"))) {
                std::string all;
                for (const Line& l : lines_) all += l.text + "\n";
                ImGui::SetClipboardText(all.c_str());
            }
            if (ImGui::MenuItem(tr("Clear", "清空"))) lines_.clear();
            ImGui::EndPopup();
        }
    }
    ImGui::EndChild();
}

}  // namespace lens
