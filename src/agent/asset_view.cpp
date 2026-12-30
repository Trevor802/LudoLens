#include "agent/asset_view.h"

#include <shellapi.h>

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <system_error>
#include <utility>

#include "agent/helper_program.h"
#include "agent/style.h"
#include "common/language.h"
#include "misc/cpp/imgui_stdlib.h"
#include "script/files.h"

namespace lens {

void AssetView::draw(bool look_only) {
    if (!look_only) chooser();
    refresh();
    if (!look_only) toolbar();
    ImGui::BeginChild("##list");
    if (search_.empty()) folder("");
    else
        for (const auto& a : assets_)
            if (contains(a.file, search_)) row(a, a.file.c_str());
    ImGui::EndChild();
}

void AssetView::choose(std::string mod) {
    mod_ = std::move(mod);
    folder_ = mod_.empty() ? script::assets_beside(host_.folder()) : host_.mods_folder() / script::from_utf8(mod_) / "assets";
    worker_.reset();  // the old one ends first
    worker_ = std::make_unique<assets::Worker>(folder_);
    shown_.clear();
    assets_.clear();
    message_.clear();
    looked_ = -1;
}

std::filesystem::path AssetView::target() const { return mod_.empty() ? folder_ / script::from_utf8(script::game_folder(folder_, games_)) : folder_; }

void AssetView::chooser() {
    const auto name = [](const script::Mod& m) { return m.name + tr(" (mod)", "（mod）"); };
    const char* shared = tr("For all scripts", "所有脚本共用");
    std::string now = shared;
    std::vector<std::shared_ptr<const script::Mod>> mods;
    for (const auto& s : host_.list())
        if (s.mod && (s.mod->is_for(games_) || s.mod->folder == mod_)) mods.push_back(s.mod);
    if (mods.empty() && mod_.empty()) return;
    bool there = mod_.empty();
    for (const auto& m : mods)
        if (m->folder == mod_) now = name(*m), there = true;
    if (!there) return choose("");  // it was deleted
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (!ImGui::BeginCombo("##mod", now.c_str())) return;
    if (ImGui::Selectable(shared, mod_.empty())) choose("");
    for (const auto& m : mods)
        if (ImGui::Selectable((name(*m) + "###" + m->folder).c_str(), m->folder == mod_)) choose(m->folder);
    ImGui::EndCombo();
}

// The files may change at any time, but looking once a second is enough.
void AssetView::refresh() {
    for (auto& p : worker_->take_pictures()) {
        const auto it = shown_.find(p.asset.file);
        if (it == shown_.end() || it->second.asset != p.asset) continue;  // it has changed since
        Shown& s = it->second;
        s.ready = true;
        s.width = p.width;
        s.height = p.height;
        s.small_width = static_cast<float>(p.small_width);
        s.small_height = static_cast<float>(p.small_height);
        if (!device_ || p.pixels.empty()) continue;
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = p.small_width;
        desc.Height = p.small_height;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.Usage = D3D11_USAGE_IMMUTABLE;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        const D3D11_SUBRESOURCE_DATA data{p.pixels.data(), 4 * p.small_width, 0};
        Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
        if (SUCCEEDED(device_->CreateTexture2D(&desc, &data, &texture))) device_->CreateShaderResourceView(texture.Get(), nullptr, &s.view);
    }
    if (const std::string file = worker_->take_failed(); !file.empty()) {
        message_ = tr("Cannot delete ", "无法删除 ") + file;
        bad_ = true;
    }
    if (import_ && WaitForSingleObject(import_, 0) == WAIT_OBJECT_0) {
        CloseHandle(import_);
        import_ = nullptr;
        looked_ = -1;
    }
    if (looked_ >= 0 && ImGui::GetTime() - looked_ < 1) return;
    looked_ = ImGui::GetTime();
    assets_ = assets::list(folder_);
    std::erase_if(shown_, [&](const auto& s) { return !std::binary_search(assets_.begin(), assets_.end(), s.second.asset, [](const auto& a, const auto& b) { return a.file < b.file; }); });
}

void AssetView::toolbar() {
    ImGui::BeginDisabled(import_ != nullptr);
    if (ImGui::Button(tr("Import…", "导入…"))) import();
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("%s", mod_.empty() ? tr("Copies files into the folder of this game", "把文件复制到当前游戏的文件夹") : tr("Copies files into this mod", "把文件复制到这个 mod 里"));
    ImGui::SameLine();
    if (ImGui::Button(tr("Open folder", "打开文件夹"))) {
        const auto game = target();
        std::error_code ignored;
        std::filesystem::create_directories(game, ignored);
        ShellExecuteW(nullptr, L"open", game.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
    ImGui::SetItemTooltip("%s", mod_.empty() ? tr("Files can also be put there directly; there is a folder for each game, and General for any game", "也可以直接把文件放进去；每个游戏各有一个文件夹，General 是通用的") : tr("Files can also be put there directly", "也可以直接把文件放进去"));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##search", tr("Search…", "搜索…"), &search_);
    ImGui::PushTextWrapPos(0);
    if (!message_.empty()) ImGui::TextColored(bad_ ? kBad : kGood, "%s", message_.c_str());
    if (assets_.empty()) ImGui::TextColored(kDim, "%s", tr("Nothing here yet. Import pictures, models, AssetBundles or paks, then load them with a script such as replace-texture.lua, import-model.lua, load-bundle.lua (Unity) or load-pak.lua (Unreal).", "这里还没有文件。先导入图片、模型、AssetBundle 或 pak，再用脚本读取，例如 replace-texture.lua、import-model.lua、load-bundle.lua（Unity）、load-pak.lua（虚幻）。"));
    ImGui::PopTextWrapPos();
    ImGui::Separator();
}

void AssetView::import() {
    message_.clear();
    const auto game = target();
    std::error_code ignored;
    std::filesystem::create_directories(game, ignored);
    import_ = ask_for_files(L"--import", {game});
    if (import_) return;
    message_ = tr("Cannot start ludolens-inject; use the folder instead", "无法启动 ludolens-inject，请改用文件夹");
    bad_ = true;
}

void AssetView::folder(const std::string& path) {
    std::vector<std::string> folders;
    for (const auto& a : assets_) {  // sorted, so those of one folder follow each other
        if (!a.file.starts_with(path)) continue;
        const std::size_t end = a.file.find('/', path.size());
        if (end == a.file.npos) continue;
        std::string name = a.file.substr(path.size(), end - path.size());
        if (folders.empty() || folders.back() != name) folders.push_back(std::move(name));
    }
    // The ones that matter for this game first.
    const auto rank = [&](const std::string& f) { return !path.empty() || !mod_.empty() ? 0 : script::is_for(f, games_) ? 0 : f == "General" ? 1 : 2; };
    std::stable_sort(folders.begin(), folders.end(), [&](const std::string& a, const std::string& b) { return rank(a) < rank(b); });
    for (const std::string& f : folders) {
        const int r = rank(f);
        ImGui::SetNextItemOpen(path.empty() && r < 2, ImGuiCond_Once);
        const bool open = ImGui::TreeNodeEx(f.c_str(), ImGuiTreeNodeFlags_SpanAvailWidth);
        if (path.empty() && mod_.empty() && r == 0) {
            ImGui::SameLine();
            ImGui::TextColored(kGood, "%s", tr("this game", "当前游戏"));
        }
        if (!open) continue;
        folder(path + f + "/");
        ImGui::TreePop();
    }
    for (const auto& a : assets_)
        if (a.file.starts_with(path) && a.file.find('/', path.size()) == a.file.npos) row(a, a.file.c_str() + path.size());
}

void AssetView::row(const assets::Asset& asset, const char* name) {
    const ImGuiStyle& style = ImGui::GetStyle();
    const float side = ImGui::GetTextLineHeight() * 2 + style.ItemSpacing.y;
    ImGui::PushID(asset.file.c_str());
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const char* label = tr("Copy path", "复制路径");
    const float button = ImGui::CalcTextSize(label).x + style.FramePadding.x * 2, more = ImGui::CalcTextSize("...").x + style.FramePadding.x * 2;
    const float left = ImGui::GetCursorPosX(), room = ImGui::GetContentRegionAvail().x - button - more - style.ItemSpacing.x * 2;

    ImGui::Dummy(ImVec2(side, side));
    Shown* s = nullptr;
    if (assets::is_picture(asset.file) && ImGui::IsItemVisible()) {
        s = &shown_[asset.file];
        if (s->asset != asset) {  // new, or the file has changed; what was there stays until the new one is ready
            s->asset = asset;
            s->ready = false;
            worker_->make_small(asset);
        }
    }
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const auto texture = [](const Shown& p) { return ImTextureRef(static_cast<ImTextureID>(reinterpret_cast<std::intptr_t>(p.view.Get()))); };
    if (s && s->view) {
        const float scale = side / std::max(s->small_width, s->small_height), w = s->small_width * scale, h = s->small_height * scale;
        const ImVec2 from(at.x + (side - w) / 2, at.y + (side - h) / 2);
        draw->AddImage(texture(*s), from, ImVec2(from.x + w, from.y + h));
        if (ImGui::BeginItemTooltip()) {
            const float zoom = ImGui::GetFontSize() * 14 / std::max(s->small_width, s->small_height);
            ImGui::Image(texture(*s), ImVec2(s->small_width * zoom, s->small_height * zoom));
            ImGui::EndTooltip();
        }
    } else {
        draw->AddRect(at, ImVec2(at.x + side, at.y + side), ImGui::GetColorU32(ImGuiCol_Border));
        if (const auto dot = asset.file.rfind('.'); !s && dot != asset.file.npos && asset.file.size() - dot <= 8) {  // "OBJ", "BUNDLE", "UNITY3D"
            std::string kind = asset.file.substr(dot + 1);
            for (char& c : kind) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            float font = ImGui::GetFontSize() * 0.7f;
            ImVec2 room_for = ImGui::GetFont()->CalcTextSizeA(font, FLT_MAX, 0, kind.c_str());
            if (const float most = side - 4; room_for.x > most) {
                font *= most / room_for.x;
                room_for = ImGui::GetFont()->CalcTextSizeA(font, FLT_MAX, 0, kind.c_str());
            }
            draw->AddText(ImGui::GetFont(), font, ImVec2(at.x + (side - room_for.x) / 2, at.y + (side - room_for.y) / 2), ImGui::GetColorU32(ImGuiCol_TextDisabled), kind.c_str());
        }
    }

    ImGui::SameLine();
    ImGui::BeginGroup();
    ImGui::PushClipRect(at, ImVec2(at.x + room, at.y + side), true);
    ImGui::TextUnformatted(name);
    std::string about = assets::size_text(asset.bytes);
    if (s && s->ready) about = s->width ? std::to_string(s->width) + " x " + std::to_string(s->height) + "   " + about : tr("not a picture that can be read   ", "无法读取的图片   ") + about;
    ImGui::TextColored(s && s->ready && !s->width ? kWarn : kDim, "%s", about.c_str());
    ImGui::PopClipRect();
    ImGui::EndGroup();
    if (ImGui::IsItemHovered() && ImGui::IsMouseReleased(ImGuiMouseButton_Right)) ImGui::OpenPopup("menu");
    if (at.x + side + style.ItemSpacing.x + ImGui::CalcTextSize(name).x > at.x + room) ImGui::SetItemTooltip("%s", name);

    ImGui::SameLine();
    ImGui::SetCursorPosX(left + room + style.ItemSpacing.x);
    const bool fresh = copied_ == asset.file && ImGui::GetTime() - copied_at_ < 1.5;
    if (fresh) ImGui::PushStyleColor(ImGuiCol_Text, kGood);
    if (ImGui::Button(label)) {
        ImGui::SetClipboardText(assets::code(asset.file).c_str());
        copied_ = asset.file;
        copied_at_ = ImGui::GetTime();
    }
    if (fresh) ImGui::PopStyleColor();
    ImGui::SetItemTooltip("%s", fresh ? tr("Copied", "已复制") : (tr("For scripts: ", "用于脚本：") + assets::code(asset.file)).c_str());
    ImGui::SameLine();
    if (ImGui::Button("...")) ImGui::OpenPopup("menu");
    menu(asset);
    ImGui::PopID();
}

void AssetView::menu(const assets::Asset& asset) {
    bool rename = false, remove = false;
    if (ImGui::BeginPopup("menu")) {
        const auto path = (folder_ / script::from_utf8(asset.file)).make_preferred();
        if (ImGui::MenuItem(tr("Copy path", "复制路径"))) ImGui::SetClipboardText(assets::code(asset.file).c_str());
        if (ImGui::MenuItem(tr("Show in Explorer", "在资源管理器中显示"))) ShellExecuteW(nullptr, L"open", L"explorer.exe", (L"/select,\"" + path.wstring() + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
        ImGui::Separator();
        rename = ImGui::MenuItem(tr("Rename", "改名"));
        remove = ImGui::MenuItem(tr("Delete", "删除"));
        ImGui::EndPopup();
    }
    if (rename) {
        name_ = assets::stem(asset.file);
        message_.clear();
        ImGui::OpenPopup("rename");
    }
    if (remove) ImGui::OpenPopup("delete");
    if (ImGui::BeginPopup("rename")) {
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);
        bool done = ImGui::InputText("##name", &name_, ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
        ImGui::SameLine();
        done |= ImGui::Button(tr("Rename", "改名"));
        ImGui::TextColored(kDim, "%s", tr("Scripts that use the old name must be changed too", "用到旧名字的脚本也要改"));
        if (done) {
            const std::string error = assets::rename(folder_, asset.file, name_);
            message_ = error;
            bad_ = true;
            looked_ = -1;
            if (error.empty()) ImGui::CloseCurrentPopup();
        }
        if (!message_.empty()) ImGui::TextColored(kBad, "%s", message_.c_str());
        ImGui::EndPopup();
    }
    if (ImGui::BeginPopup("delete")) {
        ImGui::Text(tr("Move %s to the recycle bin?", "把 %s 移到回收站？"), asset.file.c_str());
        if (ImGui::Button(tr("Delete", "删除"))) {
            message_.clear();
            worker_->remove(asset.file);
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button(tr("Cancel", "取消"))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}

}  // namespace lens
