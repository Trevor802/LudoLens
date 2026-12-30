#include "agent/script_view.h"

#include "agent/click_hint.h"

#include <windows.h>

#include <shellapi.h>

#include <algorithm>
#include <cfloat>
#include <system_error>
#include <utility>

#include "agent/style.h"
#include "common/language.h"
#include "imgui_internal.h"
#include "misc/cpp/imgui_stdlib.h"
#include "script/files.h"

namespace lens {

using State = script::ScriptInfo::State;

void ScriptView::draw(bool look_only) {
    refresh();
    if (!look_only) toolbar();
    ImGui::BeginChild("##list");
    auto scripts = host_.list();
    std::erase_if(scripts, [](const auto& s) { return s.mod != nullptr; });  // these have their own list
    if (look_only || search_.find_first_not_of(' ') == search_.npos) folder(scripts, "");
    else found(std::move(scripts));
    ImGui::EndChild();
}

int ScriptView::rank(const std::string& folder) const { return script::is_for(folder, games_) ? 0 : folder == "General" ? 1 : 2; }

void ScriptView::found(std::vector<script::ScriptInfo> scripts) {
    std::erase_if(scripts, [&](const auto& s) { return !contains_words(s.file + "\n" + descriptions_[s.file], search_); });
    const auto rank_of = [&](const auto& s) { return rank(s.file.substr(0, s.file.find('/'))); };
    std::stable_sort(scripts.begin(), scripts.end(), [&](const auto& a, const auto& b) { return rank_of(a) < rank_of(b); });
    for (const auto& s : scripts) row(s, s.file.c_str());
    if (scripts.empty()) ImGui::TextColored(kDim, "%s", tr("Nothing found", "没有找到"));
}

// The files may change at any time, but looking once a second is enough.
void ScriptView::refresh() {
    if (looked_ >= 0 && ImGui::GetTime() - looked_ < 1) return;
    looked_ = ImGui::GetTime();
    descriptions_.clear();
    for (const auto& s : host_.list())
        if (std::string source; !s.mod && script::read_file(host_.folder() / script::from_utf8(s.file), source)) descriptions_[s.file] = script::description(source);
}

void ScriptView::toolbar() {
    if (ImGui::Button(tr("New script", "新建脚本"))) {
        const std::string file = host_.create();
        message_ = file.empty() ? tr("Cannot write to the scripts folder", "无法写入脚本文件夹") : "";
        if (!file.empty()) editor_.open(file);
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("Open folder", "打开文件夹"))) {
        std::error_code ignored;
        std::filesystem::create_directories(host_.folder(), ignored);
        ShellExecuteW(nullptr, L"open", host_.folder().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
    ImGui::SetItemTooltip("%s", tr("The list shows this folder: General for any game, and a folder for each game", "列表对应这个文件夹：General 是通用脚本，每个游戏各有一个文件夹"));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##search", tr("Search…", "搜索…"), &search_);
    ImGui::PushTextWrapPos(0);
    if (!message_.empty()) ImGui::TextColored(kBad, "%s", message_.c_str());
    ImGui::TextColored(kDim, "%s", tr("Tick a script to run it. While it runs, saving the file loads it again. Output goes to the log.",
                                      "勾选即运行。运行期间保存文件会自动重新加载。输出显示在 Log 里。"));
    ImGui::PopTextWrapPos();
    ImGui::Separator();
}

void ScriptView::folder(const std::vector<script::ScriptInfo>& scripts, const std::string& path) {
    struct Folder { std::string name; int running = 0; };
    std::vector<Folder> folders;
    for (const auto& s : scripts) {  // sorted, so those of one folder follow each other
        if (!s.file.starts_with(path)) continue;
        const std::size_t end = s.file.find('/', path.size());
        if (end == s.file.npos) continue;
        std::string name = s.file.substr(path.size(), end - path.size());
        if (folders.empty() || folders.back().name != name) folders.push_back({std::move(name)});
        if (s.wanted) ++folders.back().running;
    }
    const auto rank_of = [&](const Folder& f) { return path.empty() ? rank(f.name) : 0; };
    std::stable_sort(folders.begin(), folders.end(), [&](const Folder& a, const Folder& b) { return rank_of(a) < rank_of(b); });
    for (const Folder& f : folders) {
        const int r = rank_of(f);
        ImGui::SetNextItemOpen(path.empty() && r < 2, ImGuiCond_Once);
        const bool open = ImGui::TreeNodeEx(f.name.c_str(), ImGuiTreeNodeFlags_SpanAvailWidth);
        if (path.empty() && r == 0) {
            ImGui::SameLine();
            ImGui::TextColored(kGood, "%s", tr("this game", "当前游戏"));
        }
        if (!open && f.running) {
            ImGui::SameLine();
            ImGui::TextColored(kGood, tr("%d running", "%d 个运行中"), f.running);
        }
        if (!open) continue;
        folder(scripts, path + f.name + "/");
        ImGui::TreePop();
    }
    for (const auto& s : scripts)
        if (s.file.starts_with(path) && s.file.find('/', path.size()) == s.file.npos) row(s, s.file.c_str() + path.size());
}

void ScriptView::row(const script::ScriptInfo& s, const char* name) {
    const std::string& about = descriptions_[s.file];
    ImGui::PushID(s.file.c_str());
    bool wanted = s.wanted;
    // The buttons are at the right end, and what does not fit in front of them is cut off.
    const ImGuiStyle& style = ImGui::GetStyle();
    const auto width = [&](const char* label) { return ImGui::CalcTextSize(label).x + style.FramePadding.x * 2; };
    const float room = ImGui::GetContentRegionAvail().x - width(tr("Edit", "编辑")) - style.ItemSpacing.x - width(tr("Delete", "删除"));
    const float right = ImGui::GetCursorPosX() + room;
    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImGui::PushClipRect(at, ImVec2(at.x + room - style.ItemSpacing.x, at.y + ImGui::GetFrameHeight()), true);
    ImGui::BeginDisabled(s.state == State::Stuck);
    if (ImGui::Checkbox(name, &wanted)) wanted ? host_.start(s.file) : host_.stop(s.file);
    ImGui::EndDisabled();
    if (!about.empty()) ImGui::SetItemTooltip("%s", about.c_str());
    if (s.state != State::Stopped) {
        ImGui::SameLine();
        const char* text = s.state == State::Running ? tr("running", "运行中") : s.state == State::Starting ? tr("starting", "启动中")
                         : s.state == State::Failed ? tr("failed", "出错") : tr("stuck", "卡住");
        ImGui::TextColored(s.state == State::Running ? kGood : s.state == State::Starting ? kWarn : kBad, "%s", text);
    }
    if (s.hooks) {
        ImGui::SameLine();
        ImGui::TextColored(kDim, tr("hooks: %zu", "%zu 个挂钩"), s.hooks);
    }
    show_keys(s);
    if (s.reloads) {
        ImGui::SameLine();
        ImGui::TextColored(kDim, tr("reloads: %d", "已重新加载 %d 次"), s.reloads);
    }
    if (!about.empty()) {
        ImGui::SameLine();
        const ImVec2 from = ImGui::GetCursorScreenPos(), size = ImGui::CalcTextSize(about.c_str());
        const float end = at.x + room - style.ItemSpacing.x, top = from.y + style.FramePadding.y;  // in line with the name
        if (end - from.x > ImGui::GetFontSize() * 2) {
            ImGui::Dummy(ImVec2(std::min(size.x, end - from.x), size.y));
            if (size.x > end - from.x) ImGui::SetItemTooltip("%s", about.c_str());
            ImGui::PushStyleColor(ImGuiCol_Text, kDim);
            ImGui::RenderTextEllipsis(ImGui::GetWindowDrawList(), ImVec2(from.x, top), ImVec2(end, top + size.y), end, about.c_str(), nullptr, &size);
            ImGui::PopStyleColor();
        }
    }
    ImGui::PopClipRect();
    ImGui::SameLine();
    ImGui::SetCursorPosX(right);
    if (ImGui::SmallButton(tr("Edit", "编辑"))) editor_.open(s.file);
    ImGui::SameLine();
    ImGui::BeginDisabled(s.state == State::Stuck);
    if (ImGui::SmallButton(tr("Delete", "删除"))) ImGui::OpenPopup("delete");
    ImGui::EndDisabled();
    if (ImGui::BeginPopup("delete")) {
        ImGui::Text(tr("Move %s to the recycle bin?", "把 %s 移到回收站？"), s.file.c_str());
        if (editor_.is_unsaved(s.file)) ImGui::TextColored(kWarn, "%s", tr("Its unsaved changes will be lost", "编辑器里未保存的修改会丢失"));
        if (ImGui::Button(tr("Delete", "删除"))) {
            editor_.forget(s.file);
            host_.remove(s.file);
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button(tr("Cancel", "取消"))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    if (!s.error.empty()) {
        ImGui::PushTextWrapPos(0);
        if (s.state == State::Running) ImGui::TextColored(kWarn, "%s", tr("The new version was not loaded; the previous one keeps running", "新版本没有加载，之前的版本仍在运行"));
        ImGui::TextColored(kBad, "%s", s.error.c_str());
        ImGui::PopTextWrapPos();
    }
    const float indent = ImGui::GetFrameHeight() + style.ItemInnerSpacing.x;
    ImGui::Indent(indent);
    own_.draw(s);
    ImGui::Unindent(indent);
    ImGui::PopID();
}

void ScriptView::draw_editor(bool look_only, bool* take_out) {
    if (const auto request = editor_.draw(host_.list(), look_only, take_out)) request->run ? host_.start(request->file) : host_.stop(request->file);
}

}  // namespace lens
