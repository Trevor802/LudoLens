#include "launcher/games.h"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <optional>

#include "common/anti_cheat.h"
#include "common/json.h"
#include "common/language.h"

namespace launcher {
namespace {

namespace fs = std::filesystem;

std::string read(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::string text{std::istreambuf_iterator<char>(in), {}};
    if (text.starts_with("\xEF\xBB\xBF")) text.erase(0, 3);
    return text;
}

std::wstring registry(HKEY root, const std::wstring& key, const wchar_t* value) {
    wchar_t text[1024];
    DWORD size = sizeof(text);
    return RegGetValueW(root, key.c_str(), value, RRF_RT_REG_SZ, nullptr, text, &size) == ERROR_SUCCESS ? text : L"";
}

// Whether a program is 32-bit, from its header.
bool is_x86(const fs::path& exe) {
    std::ifstream in(exe, std::ios::binary);
    IMAGE_DOS_HEADER dos{};
    DWORD signature = 0;
    IMAGE_FILE_HEADER header{};
    in.read(reinterpret_cast<char*>(&dos), sizeof(dos));
    in.seekg(dos.e_lfanew);
    in.read(reinterpret_cast<char*>(&signature), sizeof(signature));
    in.read(reinterpret_cast<char*>(&header), sizeof(header));
    return in && signature == IMAGE_NT_SIGNATURE && header.Machine == IMAGE_FILE_MACHINE_I386;
}

// Finds the game in its folder. A folder can also hold programs that only start it, tools, and several builds.
std::optional<Game> look_in(const fs::path& folder) {
    Game best;
    std::uintmax_t best_size = 0;
    bool anti_cheat = false, shipping = false;
    std::error_code error;
    for (fs::recursive_directory_iterator it(folder, fs::directory_options::skip_permission_denied, error), end; !error && it != end; it.increment(error)) {
        std::error_code ignored;
        const fs::path& path = it->path();
        const std::wstring name = path.filename().wstring();
        if (it->is_directory(ignored)) {
            anti_cheat |= lens::anti_cheat::is_folder(name);
            // <game>/<project>/Binaries/Win64 is the deepest place. The rest is large and holds no programs.
            if (it.depth() >= 3 || name.ends_with(L"_Data") || _wcsicmp(name.c_str(), L"Engine") == 0 || _wcsicmp(name.c_str(), L"Content") == 0) it.disable_recursion_pending();
            continue;
        }
        if (_wcsicmp(path.extension().c_str(), L".exe") != 0) continue;
        const Kind kind = inspect_files(path);
        if (kind.engine == Engine::Other) continue;
        anti_cheat |= kind.anti_cheat;
        const std::uintmax_t size = it->file_size(ignored);
        const bool ships = name.find(L"-Shipping") != name.npos;
        if (best.engine != Engine::Other && (ships < shipping || (ships == shipping && size <= best_size))) continue;
        best.engine = kind.engine;
        best.exe = path;
        best_size = size;
        shipping = ships;
    }
    if (best.engine == Engine::Other) return {};
    best.anti_cheat = anti_cheat;
    best.x86 = is_x86(best.exe);
    best.exe.make_preferred();
    return best;
}

void add(std::vector<Game>& list, const fs::path& folder, Game::Source source, std::string name, std::wstring start) {
    std::optional<Game> game = look_in(folder);
    if (!game || std::any_of(list.begin(), list.end(), [&](const Game& g) { return same_file(g.exe, game->exe); })) return;
    game->source = source;
    game->name = std::move(name);
    game->start = start.empty() ? game->exe.wstring() : std::move(start);
    list.push_back(std::move(*game));
}

// Valve's text files: pairs of "key" "value", and "key" { ... }. Gives every pair in order; the names we need are unique.
std::vector<std::pair<std::string, std::string>> read_vdf(const fs::path& path) {
    std::vector<std::pair<std::string, std::string>> out;
    const std::string text = read(path);
    std::optional<std::string> key;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '{' || text[i] == '}') key.reset();
        if (text[i] != '"') continue;
        std::string word;
        for (++i; i < text.size() && text[i] != '"'; ++i) {
            if (text[i] == '\\' && i + 1 < text.size()) ++i;
            word += text[i];
        }
        if (key) {
            out.emplace_back(std::move(*key), std::move(word));
            key.reset();
        } else key = std::move(word);
    }
    return out;
}

void add_steam(std::vector<Game>& list) {
    std::wstring steam = registry(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath");
    if (steam.empty()) steam = registry(HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Valve\\Steam", L"InstallPath");
    if (steam.empty()) return;
    std::vector<fs::path> libraries{steam};
    for (const auto& [key, value] : read_vdf(fs::path(steam) / L"steamapps" / L"libraryfolders.vdf"))
        if (key == "path" && !same_file(from_utf8(value), steam)) libraries.emplace_back(from_utf8(value));
    for (const fs::path& library : libraries) {
        std::error_code error;
        for (fs::directory_iterator it(library / L"steamapps", error), end; !error && it != end; it.increment(error)) {
            if (it->path().extension() != L".acf") continue;
            std::string id, name, folder;
            unsigned long state = 0;
            for (const auto& [key, value] : read_vdf(it->path())) {
                if (key == "appid" && id.empty()) id = value;
                else if (key == "name" && name.empty()) name = value;
                else if (key == "installdir" && folder.empty()) folder = value;
                else if (key == "StateFlags") state = std::strtoul(value.c_str(), nullptr, 10);
            }
            if (id.empty() || folder.empty() || !(state & 4)) continue;  // 4: completely installed
            // Through Steam, as the player does it: it brings the launch options and the saves, and many games quit without it.
            add(list, library / L"steamapps" / L"common" / from_utf8(folder), Game::Source::Steam, name, L"steam://rungameid/" + from_utf8(id));
        }
    }
}

void add_epic(std::vector<Game>& list) {
    wchar_t data[MAX_PATH];
    if (!GetEnvironmentVariableW(L"ProgramData", data, MAX_PATH)) return;
    std::error_code error;
    for (fs::directory_iterator it(fs::path(data) / L"Epic\\EpicGamesLauncher\\Data\\Manifests", error), end; !error && it != end; it.increment(error)) {
        lens::Json file;
        if (it->path().extension() != L".item" || lens::Json::parse(read(it->path()), file)) continue;
        const auto text = [&](const char* key) {
            const lens::Json* v = file.find(key);
            return v ? v->text : std::string();
        };
        const std::string folder = text("InstallLocation"), app = text("AppName");
        if (const lens::Json* v = file.find("bIsIncompleteInstall"); folder.empty() || app.empty() || (v && v->truth)) continue;
        const std::string id = text("CatalogNamespace") + "%3A" + text("CatalogItemId") + "%3A" + app;
        add(list, from_utf8(folder), Game::Source::Epic, text("DisplayName"), L"com.epicgames.launcher://apps/" + from_utf8(id) + L"?action=launch&silent=true");
    }
}

void add_gog(std::vector<Game>& list) {
    const std::wstring root = L"SOFTWARE\\WOW6432Node\\GOG.com\\Games";
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, root.c_str(), 0, KEY_READ, &key) != ERROR_SUCCESS) return;
    wchar_t id[256];
    for (DWORD i = 0, n = 256; RegEnumKeyExW(key, i, id, &n, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS; ++i, n = 256) {
        const std::wstring at = root + L"\\" + id, folder = registry(HKEY_LOCAL_MACHINE, at, L"path");
        if (!folder.empty()) add(list, folder, Game::Source::Gog, to_utf8(registry(HKEY_LOCAL_MACHINE, at, L"gameName")), {});
    }
    RegCloseKey(key);
}

std::vector<fs::path> read_added() {
    std::vector<fs::path> out;
    for (const std::string& path : lens::settings::read(lens::settings::shared()).texts_of("games")) out.emplace_back(from_utf8(path));
    return out;
}

void write_added(const std::vector<fs::path>& list) {
    std::vector<std::string> paths;
    for (const fs::path& p : list) paths.push_back(to_utf8(p.wstring()));
    lens::settings::update(lens::settings::shared(), [&](lens::Json& json) { json.put("games", lens::Json::of(paths)); });
}

// What to call a game that no store has named: Unreal programs are called like "FSD-Win64-Shipping".
std::string name_of(const fs::path& exe) {
    const std::wstring name = exe.stem().wstring();
    return to_utf8(name.substr(0, std::min(name.find(L"-Win"), name.size())));
}

}  // namespace

bool same_file(const fs::path& a, const fs::path& b) {
    return _wcsicmp(fs::path(a).lexically_normal().make_preferred().c_str(), fs::path(b).lexically_normal().make_preferred().c_str()) == 0;
}

std::vector<Game> find_games() {
    std::vector<Game> list;
    add_steam(list);
    add_epic(list);
    add_gog(list);
    for (const fs::path& exe : read_added()) {
        const Kind kind = inspect_files(exe);
        if (kind.engine == Engine::Other || std::any_of(list.begin(), list.end(), [&](const Game& g) { return same_file(g.exe, exe); })) continue;
        list.push_back({Game::Source::Added, name_of(exe), exe, exe.wstring(), kind.engine, is_x86(exe), kind.anti_cheat});
    }
    std::sort(list.begin(), list.end(), [](const Game& a, const Game& b) { return _stricmp(a.name.c_str(), b.name.c_str()) < 0; });
    return list;
}

bool add_game(fs::path& exe) {
    if (inspect_files(exe).engine == Engine::Other) {
        const std::optional<Game> game = look_in(exe.parent_path());
        if (!game) return false;
        exe = game->exe;
    }
    std::vector<fs::path> list = read_added();
    if (std::none_of(list.begin(), list.end(), [&](const fs::path& p) { return same_file(p, exe); })) {
        list.push_back(exe);
        write_added(list);
    }
    return true;
}

void remove_game(const fs::path& exe) {
    std::vector<fs::path> list = read_added();
    std::erase_if(list, [&](const fs::path& p) { return same_file(p, exe); });
    write_added(list);
}

}  // namespace launcher
