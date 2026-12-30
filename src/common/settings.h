#pragma once
#include <windows.h>

#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <system_error>
#include <vector>

#include "common/json.h"
#include "script/files.h"

// What LudoLens remembers, in JSON files in the folder config next to the programs: settings.json is for all games, and
// games/<name>.json for one. Each part of LudoLens has keys of its own there and leaves the others alone.
namespace lens::settings {

inline const char g_here = 0;

// A file next to the programs.
inline std::filesystem::path beside(const wchar_t* file) {
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&g_here), &self);
    wchar_t path[MAX_PATH];
    return std::filesystem::path(std::wstring(path, GetModuleFileNameW(self, path, MAX_PATH))).parent_path() / file;
}
inline std::filesystem::path shared() { return beside(L"config") / L"settings.json"; }
inline std::filesystem::path of_game(const std::string& name) { return beside(L"config") / L"games" / script::from_utf8(name + ".json"); }

// An empty table if there is no such file, or it has a mistake: then `mistake` is its line.
inline Json parse(const std::string& text, int& mistake) {
    Json out;
    mistake = text.empty() ? 0 : Json::parse(text, out);
    if (!mistake && !text.empty() && out.kind != Json::Kind::Table) mistake = 1;
    if (mistake) out = {};
    out.kind = Json::Kind::Table;
    return out;
}
inline Json read(const std::filesystem::path& file, int* mistake = nullptr) {
    std::string text;
    int line = 0;
    script::read_file(file, text);
    Json out = parse(text, line);
    if (mistake) *mistake = line;
    return out;
}

// Changes a file, which the launcher and several games may do at the same time. False if it cannot be written.
// One with a mistake in it is kept under another name, as somebody wrote it by hand.
inline bool update(const std::filesystem::path& file, const std::function<void(Json&)>& change) {
    const std::shared_ptr<void> mutex(CreateMutexW(nullptr, FALSE, L"LudoLens.settings"), [](void* m) {
        if (!m) return;
        ReleaseMutex(m);
        CloseHandle(m);
    });
    if (mutex) WaitForSingleObject(mutex.get(), 2000);
    std::error_code error;
    std::string text;
    if (!script::read_file(file, text) && std::filesystem::exists(file, error)) return false;  // not what is in it, so do not lose that
    int mistake = 0;
    Json json = parse(text, mistake);
    const std::string before = json.write();
    change(json);
    const std::string after = json.write();
    if (after == before) return true;
    std::filesystem::create_directories(file.parent_path(), error);
    std::filesystem::path fresh = file, broken = file;
    fresh += L".new";
    broken += L".broken";
    std::ofstream out(fresh, std::ios::binary | std::ios::trunc);
    out << after << "\n";
    out.close();
    if (!out.fail()) {
        if (mistake) std::filesystem::copy_file(file, broken, std::filesystem::copy_options::overwrite_existing, error);
        // In one step, so that a game that ends in the middle of it leaves a whole file. Not while somebody reads the old one.
        for (int i = 0; i < 30; ++i, Sleep(10))
            if (MoveFileExW(fresh.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
    }
    std::filesystem::remove(fresh, error);
    return false;
}

// "This has just been started": still there the next time if the game ended right after that.
inline void set_trial(Json& json, std::string_view what, bool on) {
    if (on) json.at("trial").at(what) = Json::of(true);
    else if (Json* trial = json.find("trial")) {
        trial->erase(what);
        if (trial->fields.empty()) json.erase("trial");
    }
}
inline bool on_trial(const Json& json, std::string_view what) {
    const Json* trial = json.find("trial");
    const Json* it = trial ? trial->find(what) : nullptr;
    return it && it->truth;
}

}  // namespace lens::settings
