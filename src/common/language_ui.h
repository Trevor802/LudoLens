#pragma once
#include <windows.h>

#include <imgui.h>

#include <map>
#include <string>
#include <vector>

#include "common/language.h"

// The parts of the choice of a language that need Dear ImGui: the fonts, and the list to choose from.
namespace lens::language {

// The fonts of Windows. Each language has its own in front, as Chinese, Japanese and Korean draw the same characters
// differently; the others follow for what it lacks. The files are mapped, not read, so only the used parts take memory.
class Fonts {
public:
    Fonts() = default;
    Fonts(const Fonts&) = delete;
    // After ImGui::DestroyContext.
    ~Fonts() {
        for (const auto& [file, view] : files_)
            if (view.data) UnmapViewOfFile(view.data);
    }

    // Before ImGui::NewFrame: the fonts for the language that is chosen now. True if they are others than before.
    bool update() {
        const std::string now = code();
        if (text_ && now == code_) return false;
        code_ = now;
        const std::vector<const char*> order = now == "ja"      ? std::vector{"YuGothM.ttc", "msyh.ttc", "malgun.ttf"}
                                             : now == "ko"      ? std::vector{"malgun.ttf", "msyh.ttc"}
                                             : now == "zh-Hant" ? std::vector{"msjh.ttc", "msyh.ttc", "malgun.ttf"}
                                                                : std::vector{"msyh.ttc", "malgun.ttf"};
        Pair& pair = made_[order.front()];
        if (!pair.text) {
            for (const char* file : order) add(pair.text, file);
            add(pair.text, "segoeui.ttf");
            if (!pair.text) pair.text = ImGui::GetIO().Fonts->AddFontDefault();
            // Fixed width for code, with the others for what this one lacks.
            add(pair.code, "consola.ttf");
            if (pair.code)
                for (const char* file : order) add(pair.code, file);
        }
        text_ = pair.text;
        code_font_ = pair.code;
        ImGui::GetIO().FontDefault = text_;
        return true;
    }
    ImFont* code_font() const { return code_font_; }  // null if there is none

private:
    struct View {
        void* data = nullptr;
        int size = 0;
    };
    struct Pair {
        ImFont *text = nullptr, *code = nullptr;
    };

    void add(ImFont*& font, const char* file) {
        const View& view = map(file);
        if (!view.data) return;
        ImFontConfig config;
        config.FontDataOwnedByAtlas = false;
        config.MergeMode = font != nullptr;
        config.DstFont = font;
        ImFont* made = ImGui::GetIO().Fonts->AddFontFromMemoryTTF(view.data, view.size, 0, &config);
        if (!font) font = made;
    }

    const View& map(const char* file) {
        const auto [it, fresh] = files_.try_emplace(file);
        if (!fresh) return it->second;
        char folder[MAX_PATH] = {};
        GetWindowsDirectoryA(folder, MAX_PATH);
        const HANDLE handle = CreateFileA((std::string(folder) + "\\Fonts\\" + file).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        if (handle == INVALID_HANDLE_VALUE) return it->second;
        if (const HANDLE mapping = CreateFileMappingW(handle, nullptr, PAGE_READONLY, 0, 0, nullptr)) {
            it->second.data = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0);
            it->second.size = static_cast<int>(GetFileSize(handle, nullptr));
            CloseHandle(mapping);
        }
        CloseHandle(handle);
        return it->second;
    }

    std::map<std::string, View> files_;
    std::map<std::string, Pair> made_;
    std::string code_;
    ImFont *text_ = nullptr, *code_font_ = nullptr;
};

// The drop-down list, with each language in its own words. True when another one was chosen.
inline bool combo(const char* label) {
    if (!ImGui::BeginCombo(label, name(), ImGuiComboFlags_HeightLargest)) return false;
    std::string chosen;
    for (const auto& language : all()) {
        const bool now = language->code == code();
        if (ImGui::Selectable(language->name.c_str(), now) && !now) chosen = language->code;
        if (now) ImGui::SetItemDefaultFocus();
    }
    ImGui::EndCombo();
    if (chosen.empty()) return false;
    choose(chosen);
    return true;
}

}  // namespace lens::language
