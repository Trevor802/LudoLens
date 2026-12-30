#include "script/mods.h"

#include <algorithm>
#include <charconv>
#include <fstream>
#include <system_error>

#include "common/json.h"
#include "common/language.h"
#include "common/version.h"
#include "script/files.h"
#include "script/folders.h"
#include "script/host.h"

namespace lens::script {
namespace {

namespace fs = std::filesystem;

const char kTemplate[] = R"(-- What this mod does.
-- The interface is described in docs/scripting.md of LudoLens. Save a file of the mod and it is loaded again.

-- Runs when the mod is ticked, and when the game starts with it. Timers and hooks made here end by themselves.
function onEnable()
  print('The files of this mod are in ' .. Lens.assets)
end

-- Runs when it is unticked, and before a saved change is loaded: put back what you have changed.
function onDisable()
end
)";

constexpr char kOwnId[] = "ludolens";  // in depends: LudoLens itself

bool is_id(const std::string& id) {
    const auto plain = [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'); };
    return !id.empty() && id.size() <= 64 && plain(id[0]) && std::all_of(id.begin(), id.end(), [&](char c) { return plain(c) || c == '-' || c == '_'; });
}

// The parts of a condition such as ">=1.2".
std::pair<std::string_view, std::string_view> split(std::string_view condition) {
    const std::size_t at = std::min(condition.find_first_not_of("<>="), condition.size());
    return {condition.substr(0, at), condition.substr(at)};
}
bool is_version(std::string_view v) { return !v.empty() && v[0] >= '0' && v[0] <= '9'; }

// Calls f with each condition until it returns false.
template <class F> bool each(std::string_view conditions, F f) {
    while (true) {
        const std::size_t from = conditions.find_first_not_of(' ');
        if (from == conditions.npos) return true;
        const std::size_t to = std::min(conditions.find(' ', from), conditions.size());
        if (!f(conditions.substr(from, to - from))) return false;
        conditions.remove_prefix(to);
    }
}
bool is_condition(std::string_view c) {
    const auto [how, version] = split(c);
    return c == "*" || (is_version(version) && (how.empty() || how == "=" || how == "<" || how == "<=" || how == ">" || how == ">="));
}

std::string read_needs(const Json& json, std::vector<Need>& out) {
    const Json* all = json.find("depends");
    if (!all || all->kind == Json::Kind::Null) return {};
    const auto wrong = [] { return std::string(tr("mod.json: depends looks like { \"id-of-a-mod\": \">=1.2\" }", "mod.json：depends 的写法是 { \"另一个 mod 的 id\": \">=1.2\" }")); };
    if (all->kind != Json::Kind::Table) return wrong();
    for (const auto& [id, versions] : all->fields) {
        if (id.empty() || versions.kind != Json::Kind::Text || !each(versions.text, is_condition)) return wrong() + ": " + id;
        if (id == kOwnId) {
            if (const Need need{id, versions.text}; !need.allows(LUDOLENS_VERSION)) return tr("It needs another version of LudoLens: ", "需要其他版本的 LudoLens：") + versions.text + tr("; there is ", "，现在是 ") + LUDOLENS_VERSION;
            continue;
        }
        out.push_back({id, versions.text.empty() ? "*" : versions.text});
    }
    return {};
}

}  // namespace

int compare_versions(std::string_view a, std::string_view b) {
    const auto cut = [](std::string_view v) { return v.substr(0, v.find('+')); };  // what follows is only a remark
    a = cut(a), b = cut(b);
    const std::size_t end_a = std::min(a.find('-'), a.size()), end_b = std::min(b.find('-'), b.size());
    std::string_view x = a.substr(0, end_a), y = b.substr(0, end_b);
    const auto next = [](std::string_view& v) {
        unsigned long long n = 0;
        const std::size_t dot = std::min(v.find('.'), v.size());
        std::from_chars(v.data(), v.data() + dot, n);
        v.remove_prefix(std::min(dot + 1, v.size()));
        return n;
    };
    while (!x.empty() || !y.empty())
        if (const auto m = next(x), n = next(y); m != n) return m < n ? -1 : 1;
    const std::string_view early_a = a.substr(end_a), early_b = b.substr(end_b);
    if (early_a.empty() != early_b.empty()) return early_a.empty() ? 1 : -1;
    return early_a.compare(early_b);
}

bool Need::allows(std::string_view version) const {
    return each(versions, [&](std::string_view c) {
        if (c == "*") return true;
        if (!is_version(version)) return false;
        const auto [how, wanted] = split(c);
        const int order = compare_versions(version, wanted);
        return how == "<" ? order < 0 : how == "<=" ? order <= 0 : how == ">" ? order > 0 : how == ">=" ? order >= 0 : order == 0;
    });
}

bool Mod::is_for(const std::vector<std::string>& names) const {
    return games.empty() || std::any_of(games.begin(), games.end(), [&](const std::string& g) { return script::is_for(g, names); });
}

fs::path mods_beside(const fs::path& scripts) { return scripts.parent_path() / "mods"; }

Mod read_mod(const fs::path& folder, std::vector<std::string> files) {
    Mod mod;
    mod.folder = mod.id = mod.name = utf8(folder.filename());
    mod.files = std::move(files);
    const auto has = [&](const std::string& file) { return std::find(mod.files.begin(), mod.files.end(), file) != mod.files.end(); };

    std::string source;
    std::error_code ignored;
    const bool described = fs::exists(folder / "mod.json", ignored);
    if (described && !read_file(folder / "mod.json", source)) mod.error = tr("mod.json cannot be read", "无法读取 mod.json");
    else if (described) {
        Json json;
        if (const int line = Json::parse(source, json)) mod.error = tr("mod.json has a mistake in line ", "mod.json 有错误，行号 ") + std::to_string(line);
        else if (json.kind != Json::Kind::Table) mod.error = tr("mod.json has to begin with {", "mod.json 应该以 { 开头");
        else {
            const auto text = [&](const char* name, std::string& out) {
                const Json* j = json.find(name);
                if (!j || j->kind == Json::Kind::Null) return;
                if (j->kind == Json::Kind::Text) out = j->text;
                else mod.error = std::string("mod.json: ") + name + tr(" has to be a text in quotes", " 应该是带引号的文字");
            };
            std::string main = mod.main;
            std::string id;
            text("id", id);
            if (id == kOwnId) mod.error = tr("mod.json: this id stands for LudoLens itself; choose another", "mod.json：这个 id 代表 LudoLens 自己，请换一个");
            else if (is_id(id)) mod.id = id;
            else if (mod.error.empty() && json.find("id")) mod.error = tr("mod.json: id may only have small letters a-z, digits, - and _", "mod.json：id 只能用小写字母 a-z、数字、- 和 _");
            text("name", mod.name);
            text("version", mod.version);
            text("author", mod.author);
            text("description", mod.about);
            text("main", main);
            if (mod.name.empty()) mod.name = mod.folder;
            if (const std::string wrong = read_needs(json, mod.needs); !wrong.empty()) mod.error = wrong;
            if (const Json* games = json.find("games")) {
                if (games->kind == Json::Kind::Text) mod.games.push_back(games->text);
                for (const Json& g : games->items)
                    if (g.kind == Json::Kind::Text) mod.games.push_back(g.text);
            }
            std::replace(main.begin(), main.end(), '\\', '/');
            if (has(main)) mod.main = main;
            else if (json.find("main") && mod.error.empty()) mod.error = tr("There is no script ", "找不到脚本 ") + main;
        }
    }
    if (mod.error.empty() && !has(mod.main)) mod.error = tr("There is no main.lua in this folder", "这个文件夹里没有 main.lua");
    return mod;
}

fs::path find_mod(const fs::path& unpacked) {
    std::vector<fs::path> level{unpacked};
    for (int depth = 0; depth < 4 && !level.empty(); ++depth) {
        std::vector<fs::path> found, below;
        std::error_code error;
        for (const fs::path& folder : level) {
            if (fs::exists(folder / "mod.json", error) || fs::exists(folder / "main.lua", error)) found.push_back(folder);
            for (fs::directory_iterator it(folder, error), end; !error && it != end; it.increment(error))
                if (std::error_code failed; it->is_directory(failed)) below.push_back(it->path());
        }
        if (!found.empty()) return found.size() == 1 ? found.front() : fs::path();
        level = std::move(below);
    }
    return {};
}

std::string folder_name(const std::string& wanted) {
    std::string out = wanted;
    while (!out.empty() && (out.back() == ' ' || out.back() == '.')) out.pop_back();
    while (!out.empty() && out.front() == ' ') out.erase(0, 1);
    return is_file_name(out) ? out : "Mod";
}

std::string create_mod(const fs::path& mods, const std::string& name, const std::string& game) {
    if (!is_file_name(name)) return tr("Windows does not allow this name", "Windows 不允许这个名字");
    const fs::path folder = mods / from_utf8(name);
    std::error_code error;
    fs::create_directories(mods, error);
    if (!fs::create_directory(folder, error)) return error ? tr("Cannot write to the mods folder", "无法写入 mods 文件夹") : tr("There is a mod with this name", "已经有同名的 mod");
    fs::create_directory(folder / "assets", error);
    std::ofstream json(folder / "mod.json", std::ios::binary), main(folder / "main.lua", std::ios::binary);
    std::string id;
    for (const char c : name) {
        const char small = c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c == ' ' ? '-' : c;
        if (is_id(id + small)) id += small;
    }
    json << "{\n";
    if (!id.empty()) json << "  \"id\": " << Json::quote(id) << ",\n";
    json << "  \"name\": " << Json::quote(name) << ",\n  \"version\": \"1.0\",\n  \"author\": \"\",\n  \"description\": \"\",\n  \"games\": [" << Json::quote(game) << "]\n}\n";
    main << kTemplate;
    json.close();
    main.close();
    return json && main ? "" : tr("Cannot write to the mods folder", "无法写入 mods 文件夹");
}

}  // namespace lens::script
