#pragma once
#include <algorithm>
#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "common/settings.h"

// UI text. English (the default) and simplified Chinese sit side by side at the point of use:
//     ImGui::Button(tr("Inject", "注入"))
// Every other language is a file languages/<code>.json next to the programs, which has the English text as the key:
//     { "name": "Deutsch", "texts": { "Inject": "Injizieren" } }
// What is missing there is shown in English. The choice is kept in the settings, so the launcher and the panel share it.
namespace lens::language {

struct Hash {
    using is_transparent = void;
    std::size_t operator()(std::string_view text) const { return std::hash<std::string_view>{}(text); }
};
struct Language {
    std::string code, name;
    std::unordered_map<std::string, std::string, Hash, std::equal_to<>> texts;  // empty for the two that are in the code
};

inline std::atomic<const Language*> g_now{nullptr};  // null: English

// What printf would take from the arguments, and the ID that ImGui reads after ###. A translation has to agree in both:
// these files can be written by anybody, and a wrong %s would crash the game.
inline std::string shape(std::string_view text) {
    std::string out;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text.substr(i, 3) == "###") return out += text.substr(i);
        if (text[i] != '%') continue;
        const std::size_t end = text.find_first_not_of("0123456789.+-# lhzjtI", i + 1);
        out += text.substr(i, end == std::string_view::npos ? end : end - i + 1);
        if (end == std::string_view::npos) break;
        i = end;
    }
    return out;
}

inline std::unique_ptr<Language> read(const std::filesystem::path& file) {
    const Json json = settings::read(file);
    auto out = std::make_unique<Language>();
    out->code = script::utf8(file.stem());
    out->name = json.text_of("name");
    if (out->name.empty()) return nullptr;
    if (const Json* texts = json.find("texts"))
        for (const auto& [english, text] : texts->fields)
            if (!text.text.empty() && shape(english) == shape(text.text)) out->texts.emplace(english, text.text);
    return out;
}

// All that can be chosen. They are read once and stay, because texts of a former choice may still be in use.
inline const std::vector<std::unique_ptr<Language>>& all() {
    static std::vector<std::unique_ptr<Language>> list;
    static std::once_flag once;
    std::call_once(once, [] {
        std::error_code error;
        for (std::filesystem::directory_iterator it(settings::beside(L"languages"), error), end; !error && it != end; it.increment(error))
            if (it->path().extension() == L".json")
                if (auto language = read(it->path()); language && language->code != "en" && language->code != "zh") list.push_back(std::move(language));
        std::sort(list.begin(), list.end(), [](const auto& a, const auto& b) { return a->code < b->code; });
        // Chinese in front of its other script, which is the last of the list by its code.
        const auto at = std::find_if(list.begin(), list.end(), [](const auto& l) { return l->code > "zh"; });
        list.insert(at, std::make_unique<Language>(Language{"zh", "简体中文", {}}));
        list.insert(list.begin(), std::make_unique<Language>(Language{"en", "English", {}}));
    });
    return list;
}

inline std::string code() {
    const Language* now = g_now;
    return now ? now->code : "en";
}
inline const char* name() {
    const Language* now = g_now;
    return now ? now->name.c_str() : "English";
}

inline void use(std::string_view code) {
    const Language* found = nullptr;
    if (!code.empty() && code != "en")
        for (const auto& language : all())
            if (language->code == code) found = language.get();
    g_now = found;
}

inline void load() { use(settings::read(settings::shared()).text_of("language")); }

inline void choose(const std::string& code) {
    use(code);
    settings::update(settings::shared(), [&](Json& json) { json.at("language") = Json::of(code); });
}

}  // namespace lens::language

namespace lens {
inline const char* tr(const char* english, const char* chinese) {
    const language::Language* now = language::g_now.load(std::memory_order_acquire);
    if (!now) return english;
    if (now->code == "zh") return chinese;
    const auto it = now->texts.find(std::string_view(english));
    return it == now->texts.end() ? english : it->second.c_str();
}

// One kind of files for the dialogs of Windows, which want zeros between the parts. `shown` is for the user.
inline std::wstring file_filter(const char* name, const std::wstring& shown, const std::wstring& patterns) {
    return script::from_utf8(name).wstring() + L" (" + shown + L")" + L'\0' + patterns + L'\0';
}
}  // namespace lens
