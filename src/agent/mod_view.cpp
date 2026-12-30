#include "agent/mod_view.h"

#include "agent/click_hint.h"

#include <windows.h>

#include <shellapi.h>

#include <algorithm>
#include <cfloat>
#include <system_error>

#include "agent/style.h"
#include "agent/assets.h"
#include "agent/helper_program.h"
#include "common/language.h"
#include "imgui.h"
#include "misc/cpp/imgui_stdlib.h"
#include "script/files.h"

namespace lens {

using State = script::ScriptInfo::State;

void ModView::draw(bool look_only) {
    given();
    if (!look_only) toolbar();
    std::vector<script::ScriptInfo> mine, others;
    for (auto& s : host_.list())
        if (s.mod) (s.mod->is_for(games_) ? mine : others).push_back(std::move(s));
    const bool look = looked_ < 0 || ImGui::GetTime() - looked_ >= 1;  // the files may change at any time
    if (look) looked_ = ImGui::GetTime();
    for (const auto* list : {&mine, &others})
        for (const auto& s : *list)
            if (const auto at = unfolded_.find(s.mod->folder); at != unfolded_.end() && (look || at->second < 0))
                at->second = static_cast<int>(assets::list(host_.mods_folder() / script::from_utf8(s.mod->folder) / "assets").size());
    ImGui::BeginChild("##list");
    if (mine.empty() && others.empty()) {
        ImGui::PushTextWrapPos(0);
        ImGui::TextColored(kDim, "%s", tr("No mods yet. A mod is a folder with a script and the files that it brings into the game.", "还没有 mod。一个 mod 就是一个文件夹，里面有脚本和它要放进游戏的文件。"));
        ImGui::PopTextWrapPos();
    }
    if (!look_only && search_.find_first_not_of(' ') != search_.npos) {
        bool any = false;
        for (const auto* list : {&mine, &others})
            for (const auto& s : *list)
                if (contains_words(s.mod->name + "\n" + s.mod->folder + "\n" + s.mod->about + "\n" + s.mod->author, search_)) row(s, list == &mine), any = true;
        if (!any && !(mine.empty() && others.empty())) ImGui::TextColored(kDim, "%s", tr("Nothing found", "没有找到"));
        ImGui::EndChild();
        return;
    }
    for (const auto& s : mine) row(s, true);
    if (!others.empty() && ImGui::TreeNodeEx("others", ImGuiTreeNodeFlags_SpanAvailWidth, tr("For other games (%d)", "其他游戏的（%d 个）"), static_cast<int>(others.size()))) {
        for (const auto& s : others) row(s, false);
        ImGui::TreePop();
    }
    ImGui::EndChild();
}

ModView::~ModView() {
    if (picking_) CloseHandle(picking_);
    if (packing_) CloseHandle(packing_);
}

void ModView::give(const script::Mod& mod) {
    std::string name = mod.folder + (mod.version.empty() ? "" : " " + mod.version);
    if (!script::is_file_name(name)) name = mod.folder;
    exported_ = mod.name;
    // Without an id a newer version is only recognised by the name of the folder, which others may change.
    const Json json = settings::read(host_.mods_folder() / script::from_utf8(mod.folder) / "mod.json");
    nameless_ = !json.find("id");
    packed_ = new_folder();
    packing_ = ask_for_files(L"--pack", {host_.mods_folder() / script::from_utf8(mod.folder), script::from_utf8(name + ".zip"), packed_});
    if (!packing_) rt_.write_log(LogKind::Error, LogSource::Script, tr("Cannot start ludolens-inject; pack the folder of the mod yourself", "无法启动 ludolens-inject，请自己压缩 mod 的文件夹"));
}

void ModView::given() {
    if (!packing_ || WaitForSingleObject(packing_, 0) != WAIT_OBJECT_0) return;
    CloseHandle(packing_);
    packing_ = nullptr;
    const Json result = settings::read(packed_ / "result.json");
    host_.drop(packed_);
    const Json *file = result.find("file"), *error = result.find("error");
    if (!file || !error) return;  // no place was chosen
    if (!error->text.empty()) return rt_.write_log(LogKind::Error, LogSource::Script, tr("Not exported: ", "没有导出：") + exported_ + ": " + error->text);
    rt_.write_log(LogKind::Info, LogSource::Script, tr("Exported: ", "已导出：") + exported_ + " > " + file->text);
    if (nameless_) rt_.write_log(LogKind::Warning, LogSource::Script, tr("This mod has no id in its mod.json. Give it one before you share it, so that newer versions are recognised", "这个 mod 的 mod.json 里没有 id。分享前最好加上，这样更新时才认得出是同一个 mod"));
}

std::filesystem::path ModView::new_folder() {
    // One folder for each game that is running, beside the mods, so that installing is only a change of names.
    const auto all = host_.mods_folder().parent_path() / "mods.new";
    std::error_code error;
    for (std::filesystem::directory_iterator it(all, error), end; !error && it != end; it.increment(error)) {  // from games that have ended in the middle of it
        const DWORD process = std::wcstoul(it->path().filename().c_str(), nullptr, 10);
        if (HANDLE there = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process)) CloseHandle(there);
        else if (GetLastError() == ERROR_INVALID_PARAMETER)
            for (std::filesystem::directory_iterator one(it->path(), error); !error && one != end; one.increment(error)) host_.drop(one->path());
    }
    static int number = 0;
    return all / std::to_wstring(GetCurrentProcessId()) / std::to_wstring(++number);
}

void ModView::pick() {
    unpacked_ = new_folder();
    failed_.clear();
    offer_.reset();
    answer_ = std::make_shared<Answer>();
    picking_ = ask_for_files(L"--unpack", {unpacked_});
    if (picking_) return;
    offer_.emplace();
    offer_->error = tr("Cannot start ludolens-inject; unpack the zip into the mods folder yourself", "无法启动 ludolens-inject，请自己把 zip 解压到 mods 文件夹");
}

void ModView::package() {
    if (picking_ && WaitForSingleObject(picking_, 0) == WAIT_OBJECT_0) {
        CloseHandle(picking_);
        picking_ = nullptr;
        std::error_code ignored;
        if (std::filesystem::exists(unpacked_ / "result.json", ignored)) host_.examine(unpacked_, [a = answer_](script::Offer o) {
            std::lock_guard lock(a->mutex);
            a->offer = std::move(o);
        });
    }
    if (answer_) {
        std::lock_guard lock(answer_->mutex);
        if (answer_->offer) offer_ = std::exchange(answer_->offer, std::nullopt);
        if (answer_->installed) {
            installing_ = false;
            failed_ = *std::exchange(answer_->installed, std::nullopt);
            if (failed_.empty()) {
                offer_.reset();
                looked_ = -1;
            }
        }
    }
    if (!offer_) return;
    const script::Offer& o = *offer_;
    bool close = false;
    ImGui::BeginChild("##package", ImVec2(0, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
    ImGui::PushTextWrapPos(0);
    if (!o.error.empty()) {
        ImGui::TextColored(kBad, "%s", o.error.c_str());
        close = ImGui::Button(tr("Close", "关闭"));
    } else {
        const script::Mod& mod = *o.mod;
        const auto version = [](const std::string& v) { return v.empty() ? std::string(tr("no version", "没有写版本")) : v; };
        ImGui::TextUnformatted(mod.name.c_str());
        if (!mod.version.empty()) {
            ImGui::SameLine();
            ImGui::TextColored(kDim, "%s", mod.version.c_str());
        }
        if (!mod.author.empty()) {
            ImGui::SameLine();
            ImGui::TextColored(kDim, "%s%s", tr("by ", "作者："), mod.author.c_str());
        }
        if (!mod.about.empty()) ImGui::TextColored(kDim, "%s", mod.about.c_str());
        if (!o.fits) {
            std::string games;
            for (const auto& g : mod.games) games += (games.empty() ? "" : ", ") + g;
            ImGui::TextColored(kWarn, "%s%s", tr("Not for this game, but for: ", "不适用于当前游戏，适用于："), games.c_str());
        }
        for (const auto& need : o.misses) ImGui::TextColored(kWarn, "%s%s", tr("It also needs: ", "还需要："), need.c_str());
        bool lost = false;
        if (!o.replaces.empty()) {
            const int order = script::compare_versions(mod.version, o.version);
            const std::string change = version(o.version) + " > " + version(mod.version);
            ImGui::TextColored(order < 0 ? kWarn : kDim, "%s%s", order < 0 ? tr("This is older than the one you have: ", "比已安装的版本旧：") : order ? tr("Update: ", "更新：") : tr("You already have this version; it will be replaced: ", "已经装了这个版本，会重新安装："), change.c_str());
            ImGui::TextColored(kDim, "%s", tr("The files you have now go to the recycle bin, with everything changed in them. Settings are kept.", "现在的文件会移到回收站，包括你对它们的修改。设置会保留。"));
            const std::string home = "../mods/" + mod.folder + "/";
            for (const auto& file : editor_.unsaved()) lost |= file.starts_with(home);
            if (lost) ImGui::TextColored(kWarn, "%s", tr("Its unsaved changes will be lost", "编辑器里未保存的修改会丢失"));
        }
        ImGui::TextColored(kDim, "%s", tr("A mod is a program and can do anything on this computer. Only install those you trust.", "mod 是程序，在这台电脑上什么都能做。只安装你信任的。"));
        if (!failed_.empty()) ImGui::TextColored(kBad, "%s", failed_.c_str());
        ImGui::BeginDisabled(installing_);
        if (ImGui::Button(o.replaces.empty() ? tr("Install", "安装") : tr("Replace", "替换"))) {
            installing_ = true;
            failed_.clear();
            if (!o.replaces.empty())
                for (const auto& s : host_.list())
                    if (s.file == o.replaces && s.mod) {
                        editor_.forget("../mods/" + s.mod->folder + "/mod.json");
                        for (const auto& file : s.mod->files) editor_.forget("../mods/" + s.mod->folder + "/" + file);
                    }
            host_.install(unpacked_, [a = answer_](std::string error) {
                std::lock_guard lock(a->mutex);
                a->installed = std::move(error);
            });
        }
        ImGui::SameLine();
        close = ImGui::Button(tr("Cancel", "取消"));
        ImGui::EndDisabled();
    }
    ImGui::PopTextWrapPos();
    ImGui::EndChild();
    if (!close) return;
    offer_.reset();
    host_.drop(unpacked_);
}

void ModView::toolbar() {
    if (ImGui::Button(tr("New mod…", "新建 mod…"))) {
        name_.clear();
        message_.clear();
        ImGui::OpenPopup("new");
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(picking_ || offer_ || installing_);
    if (ImGui::Button(tr("Install zip…", "安装 zip…"))) pick();
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("%s", tr("Adds a mod that you have downloaded, or a newer version of one", "添加下载来的 mod，或更新已有的"));
    ImGui::SameLine();
    if (ImGui::Button(tr("Open folder", "打开文件夹"))) {
        std::error_code ignored;
        std::filesystem::create_directories(host_.mods_folder(), ignored);
        ShellExecuteW(nullptr, L"open", host_.mods_folder().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
    ImGui::SetItemTooltip("%s", tr("Each folder in it is a mod. Folders can also be put there directly", "里面的每个文件夹就是一个 mod，也可以直接把文件夹放进去"));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##search", tr("Search…", "搜索…"), &search_);
    if (ImGui::BeginPopup("new")) {
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);
        bool done = ImGui::InputTextWithHint("##name", tr("Name", "名字"), &name_, ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::SameLine();
        done |= ImGui::Button(tr("Create", "创建"));
        if (done) {
            std::string file;
            message_ = host_.create_mod(name_, file);
            if (message_.empty()) {
                editor_.open(file);
                ImGui::CloseCurrentPopup();
            }
        }
        if (!message_.empty()) ImGui::TextColored(kBad, "%s", message_.c_str());
        ImGui::EndPopup();
    }
    ImGui::PushTextWrapPos(0);
    ImGui::TextColored(kDim, "%s", tr("Ticked mods start by themselves the next time you use LudoLens in this game.", "勾选的 mod，下次在这个游戏里打开 LudoLens 时会自动启动。"));
    ImGui::PopTextWrapPos();
    package();
    ImGui::Separator();
}

void ModView::row(const script::ScriptInfo& s, bool fits) {
    const script::Mod& mod = *s.mod;
    const ImGuiStyle& style = ImGui::GetStyle();
    ImGui::PushID(mod.folder.c_str());
    const auto width = [&](const char* label) { return ImGui::CalcTextSize(label).x + style.FramePadding.x * 2; };
    const float room = ImGui::GetContentRegionAvail().x - width(tr("Edit", "编辑")) - width("...") - style.ItemSpacing.x;
    const float right = ImGui::GetCursorPosX() + room;
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const auto unfolded = unfolded_.find(mod.folder);
    const bool open = unfolded != unfolded_.end();
    const int pictures = open ? unfolded->second : 0;
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
    if (ImGui::ArrowButton("##files", open ? ImGuiDir_Down : ImGuiDir_Right)) open ? void(unfolded_.erase(mod.folder)) : void(unfolded_.emplace(mod.folder, -1));
    ImGui::PopStyleColor();
    ImGui::SetItemTooltip("%s", tr("The files of this mod", "这个 mod 的文件"));
    ImGui::SameLine(0, 0);
    ImGui::PushClipRect(at, ImVec2(at.x + room - style.ItemSpacing.x, at.y + ImGui::GetFrameHeight()), true);
    ImGui::BeginDisabled(!fits || s.state == State::Stuck);
    bool wanted = s.wanted;
    if (ImGui::Checkbox(mod.name.c_str(), &wanted)) wanted ? host_.start(s.file) : host_.stop(s.file);
    ImGui::EndDisabled();
    if (!mod.version.empty()) {
        ImGui::SameLine();
        ImGui::TextColored(kDim, "%s", mod.version.c_str());
    }
    if (s.state != State::Stopped) {
        ImGui::SameLine();
        const char* text = s.state == State::Running ? tr("running", "运行中") : s.state == State::Starting ? tr("starting", "启动中")
                         : s.state == State::Failed ? tr("failed", "出错") : tr("stuck", "卡住");
        ImGui::TextColored(s.state == State::Running ? kGood : s.state == State::Starting ? kWarn : kBad, "%s", text);
    }
    show_keys(s);
    if (s.reloads) {
        ImGui::SameLine();
        ImGui::TextColored(kDim, tr("reloads: %d", "已重新加载 %d 次"), s.reloads);
    }
    ImGui::PopClipRect();
    ImGui::SameLine();
    ImGui::SetCursorPosX(right);
    if (ImGui::SmallButton(tr("Edit", "编辑"))) editor_.open(s.file);
    ImGui::SameLine();
    if (ImGui::SmallButton("...")) ImGui::OpenPopup("menu");
    menu(s);

    const float indent = ImGui::GetFrameHeight() * 2 + style.ItemInnerSpacing.x;
    ImGui::Indent(indent);
    ImGui::PushTextWrapPos(0);
    std::string about = mod.about;
    if (!mod.author.empty()) about += (about.empty() ? "" : "  ") + std::string(tr("by ", "作者：")) + mod.author;
    if (!fits) {
        about += about.empty() ? "" : "\n";
        about += tr("For: ", "适用于：");
        for (const auto& g : mod.games) about += (&g == &mod.games.front() ? "" : ", ") + g;
    }
    if (!mod.needs.empty()) {
        about += about.empty() ? "" : "\n";
        about += tr("Needs: ", "需要：");
        for (const auto& need : mod.needs) about += (&need == &mod.needs.front() ? "" : ", ") + need.id + (need.versions == "*" ? "" : " " + need.versions);
    }
    if (!about.empty()) ImGui::TextColored(kDim, "%s", about.c_str());
    if (!s.blocked.empty()) ImGui::TextColored(s.wanted ? kBad : kWarn, "%s", s.blocked.c_str());
    const std::string& error = s.error.empty() ? mod.error : s.error;
    if (!error.empty()) {
        if (s.state == State::Running) ImGui::TextColored(kWarn, "%s", tr("The new version was not loaded; the previous one keeps running", "新版本没有加载，之前的版本仍在运行"));
        ImGui::TextColored(kBad, "%s", error.c_str());
    }
    ImGui::PopTextWrapPos();
    own_.draw(s);
    if (open) {
        const std::string home = "../mods/" + mod.folder + "/";
        const auto file = [&](const std::string& name) {
            if (ImGui::Selectable(name.c_str(), editor_.shows(home + name))) editor_.open(home + name);
        };
        for (const auto& name : mod.files) file(name);
        file("mod.json");
        char label[64];
        std::snprintf(label, sizeof(label), tr("Assets (%d)###assets", "资源（%d）###assets"), std::max(pictures, 0));
        if (ImGui::Selectable(label)) assets_ = mod.folder;
        ImGui::SetItemTooltip("%s", tr("Pictures, models and other files of this mod", "这个 mod 的图片、模型等文件"));
    }
    ImGui::Unindent(indent);
    ImGui::PopID();
}

void ModView::menu(const script::ScriptInfo& s) {
    const script::Mod& mod = *s.mod;
    const std::string home = "../mods/" + mod.folder + "/";
    bool remove = false;
    if (ImGui::BeginPopup("menu")) {
        if (ImGui::MenuItem(tr("Open folder", "打开文件夹"))) ShellExecuteW(nullptr, L"open", (host_.mods_folder() / script::from_utf8(mod.folder)).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        ImGui::BeginDisabled(packing_ || !mod.error.empty());
        if (ImGui::MenuItem(tr("Export zip…", "导出 zip…"))) give(mod);
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            bool unsaved = false;
            for (const auto& file : editor_.unsaved()) unsaved |= file.starts_with(home);
            ImGui::SetTooltip("%s%s%s", tr("Packs the mod for others, who add it with \"Install zip…\"", "把 mod 打包发给别人，对方用“安装 zip…”装上"),
                              mod.error.empty() ? "" : tr("\nNot while it has a mistake", "\n要先改正它的错误"), unsaved ? tr("\nChanges in the editor that are not saved are left out", "\n编辑器里没保存的修改不会包括在内") : "");
        }
        ImGui::BeginDisabled(s.state == State::Stuck);
        remove = ImGui::MenuItem(tr("Delete", "删除"));
        ImGui::EndDisabled();
        ImGui::EndPopup();
    }
    if (remove) ImGui::OpenPopup("delete");
    if (!ImGui::BeginPopup("delete")) return;
    ImGui::Text(tr("Move the mod %s with all of its files to the recycle bin?", "把 mod %s 连同它的所有文件移到回收站？"), mod.name.c_str());
    std::vector<std::string> open;
    for (const auto& file : editor_.unsaved())
        if (file.starts_with(home)) open.push_back(file);
    if (!open.empty()) ImGui::TextColored(kWarn, "%s", tr("Its unsaved changes will be lost", "编辑器里未保存的修改会丢失"));
    if (ImGui::Button(tr("Delete", "删除"))) {
        editor_.forget(home + "mod.json");
        for (const auto& file : mod.files) editor_.forget(home + file);
        host_.remove(s.file);
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("Cancel", "取消"))) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

}  // namespace lens
