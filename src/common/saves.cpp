#include "common/saves.h"

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <map>
#include <memory>
#include <stdexcept>

#include "common/language.h"
#include "common/settings.h"
#include "script/files.h"
#include "script/folders.h"

namespace lens::saves {
namespace {

namespace fs = std::filesystem;
using script::from_utf8;
using script::slashed;
using script::utf8;

constexpr std::size_t kMostFiles = 5000;
constexpr std::uint64_t kMostBytes = 2ull << 30;
constexpr std::string_view kFresh = ".ludolens-new";  // the end of a file that is about to take the place of another

[[noreturn]] void fail(const std::string& text) { throw std::runtime_error(text); }

char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c; }
bool same(std::string_view a, std::string_view b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) { return lower(x) == lower(y); });
}
bool ends(std::string_view text, std::string_view end) { return text.size() >= end.size() && same(text.substr(text.size() - end.size()), end); }

// What is never a save, wherever it is.
bool is_noise(std::string_view path) {
    const std::string_view name = path.substr(path.rfind('/') + 1);
    return same(name, "steam_autocloud.vdf") || ends(name, ".log") || ends(name, kFresh);
}
// Folders that engines put next to the saves. They only count if a pattern names them.
bool is_side_folder(std::string_view name) {
    for (const std::string_view n : {"Unity", "Analytics", "Cache", "Caches", "Crashes", "Logs", "Temp"})
        if (same(name, n)) return true;
    return false;
}

bool included(const std::string& path, const std::vector<std::string>& patterns) {
    if (is_noise(path)) return false;
    bool in = patterns.empty();
    for (const std::string& p : patterns) {
        if (p.starts_with('!')) {
            if (matches(path, std::string_view(p).substr(1))) return false;
        } else in |= matches(path, p);
    }
    return in;
}

// A path of a list that somebody else may have written: it must stay within the folder.
bool is_inside(const std::string& path) {
    if (path.empty()) return false;
    for (std::size_t from = 0; from <= path.size();) {
        const std::size_t end = std::min(path.find('/', from), path.size());
        if (!script::is_file_name(path.substr(from, end - from))) return false;  // also not "..", nor with a : or a backslash
        from = end + 1;
    }
    return true;
}

bool has_programs(const fs::path& folder) {
    std::error_code error;
    for (fs::directory_iterator it(folder, error), end; !error && it != end; it.increment(error))
        if (_wcsicmp(it->path().extension().c_str(), L".exe") == 0) return true;
    return false;
}

std::string hex(std::uint64_t n) {
    char text[17];
    std::snprintf(text, sizeof(text), "%016llx", static_cast<unsigned long long>(n));
    return text;
}

struct Sum {  // FNV-1a: finds files that are damaged, not those that somebody has changed on purpose
    std::uint64_t value = 14695981039346656037ull, size = 0;
    void add(const char* data, std::size_t n) {
        for (std::size_t i = 0; i < n; ++i) value = (value ^ static_cast<unsigned char>(data[i])) * 1099511628211ull;
        size += n;
    }
    bool operator==(const Sum&) const = default;
};

// Reads a file, and writes it to another place if there is one.
std::optional<Sum> read(const fs::path& from, const fs::path& to = {}) {
    std::ifstream in(from, std::ios::binary);
    if (!in) return {};
    std::ofstream out;
    if (!to.empty()) {
        std::error_code ignored;
        fs::create_directories(to.parent_path(), ignored);
        out.open(to, std::ios::binary | std::ios::trunc);
        if (!out) return {};
    }
    Sum sum;
    const auto buffer = std::make_unique<char[]>(1 << 20);
    while (in) {
        in.read(buffer.get(), 1 << 20);
        const auto n = static_cast<std::size_t>(in.gcount());
        sum.add(buffer.get(), n);
        if (!to.empty() && !out.write(buffer.get(), static_cast<std::streamsize>(n))) return {};
    }
    if (in.bad()) return {};
    if (!to.empty()) {
        out.close();
        if (out.fail()) return {};
    }
    return sum;
}

struct Kept {
    std::string path;
    Sum sum;
};

std::string time_text(std::int64_t at) {
    const std::time_t t = at;
    std::tm local{};
    localtime_s(&local, &t);
    char text[32];
    std::strftime(text, sizeof(text), "%Y-%m-%d %H.%M.%S", &local);
    return text;
}

Json number(double n) {
    Json out;
    out.kind = Json::Kind::Number;
    out.number = n;
    return out;
}
double number_of(const Json& json, std::string_view name) {
    const Json* field = json.find(name);
    return field && field->kind == Json::Kind::Number ? field->number : 0;
}

bool read_backup(const fs::path& folder, Backup& out, std::vector<Kept>* files) {
    std::string text;
    Json json;
    if (!script::read_file(folder / "backup.json", text) || Json::parse(text, json) || json.kind != Json::Kind::Table) return false;
    out.id = utf8(folder.filename());
    out.name = json.text_of("name");
    const Json* automatic = json.find("automatic");
    out.automatic = automatic && automatic->truth;
    out.made = static_cast<std::int64_t>(number_of(json, "made"));
    out.saved = static_cast<std::int64_t>(number_of(json, "saved"));
    if (const Json* info = json.find("info")) out.info = *info;
    if (json.find("patterns")) out.patterns = json.texts_of("patterns");
    const Json* list = json.find("files");
    if (!list || list->items.empty()) return false;
    for (const Json& f : list->items) {
        const auto size = static_cast<std::uint64_t>(number_of(f, "size"));
        out.size += size;
        ++out.count;
        if (!files) continue;
        Kept k{f.text_of("file"), {}};
        k.sum.size = size;
        k.sum.value = std::strtoull(f.text_of("sum").c_str(), nullptr, 16);
        files->push_back(std::move(k));
    }
    return true;
}

bool write_text(const fs::path& file, const std::string& text) {
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out << text << "\n";
    out.close();
    return !out.fail();
}

bool move_over(const fs::path& from, const fs::path& to) {
    for (int i = 0; i < 20; ++i, Sleep(10))  // a virus scanner may be looking at it
        if (MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
    return false;
}
bool erase(const fs::path& file) {
    for (int i = 0; i < 20; ++i, Sleep(10))
        if (DeleteFileW(file.c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND) return true;
    return false;
}
fs::path fresh(const fs::path& file) { return file.wstring() + from_utf8(std::string(kFresh)).wstring(); }

// Makes the saves at a place those of a backup. The new files are all there before the first old one goes.
// Returns what is wrong. `touched`: some of the old files may be gone.
std::string swap(const fs::path& from, const std::vector<Kept>& wanted, const Place& to, const std::vector<File>& present, bool& touched) {
    // Files that are right already stay as they are, even if something has them open. That matters most on the way back.
    std::vector<Kept> changed;
    for (const Kept& k : wanted)
        if (read(to.folder / from_utf8(k.path)) != k.sum) changed.push_back(k);
    const auto clean = [&] { for (const Kept& k : changed) erase(fresh(to.folder / from_utf8(k.path))); };
    for (const Kept& k : changed) {
        const fs::path file = fresh(to.folder / from_utf8(k.path));
        const std::optional<Sum> copied = read(from / from_utf8(k.path), file), written = copied ? read(file) : std::nullopt;
        if (copied == k.sum && written == k.sum) continue;
        clean();
        return tr("This could not be written: ", "无法写入：") + k.path;
    }
    for (const Kept& k : changed) {
        const fs::path file = to.folder / from_utf8(k.path);
        touched = true;
        if (move_over(fresh(file), file)) continue;
        clean();
        return tr("This file could not be replaced, something else has it open: ", "无法替换这个文件，有别的程序正在使用它：") + k.path;
    }
    for (const File& f : present) {
        if (std::any_of(wanted.begin(), wanted.end(), [&](const Kept& k) { return same(k.path, f.path); })) continue;
        touched = true;
        if (!erase(to.folder / from_utf8(f.path))) return tr("This file could not be removed, something else has it open: ", "无法移走这个文件，有别的程序正在使用它：") + f.path;
    }
    return {};
}

fs::path known(REFKNOWNFOLDERID id) {
    PWSTR path = nullptr;
    const fs::path out = SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_DONT_VERIFY, nullptr, &path)) ? fs::path(path) : fs::path();
    CoTaskMemFree(path);
    return out;
}

// Valve's text files, one word after the other; braces are words without quotes.
struct Words {
    std::string_view s;
    std::size_t at = 0;
    char next(std::string& word) {  // '"' for a word, a brace, or 0 at the end
        while (at < s.size() && s[at] != '"' && s[at] != '{' && s[at] != '}') ++at;
        if (at == s.size()) return 0;
        const char kind = s[at++];
        if (kind != '"') return kind;
        word.clear();
        for (; at < s.size() && s[at] != '"'; ++at) {
            if (s[at] == '\\' && at + 1 < s.size()) ++at;
            word += s[at];
        }
        ++at;
        return kind;
    }
};

std::string value_of(std::string_view text, std::string_view key) {  // of the first with this name, however deep it is
    Words words{text};
    std::string word;
    for (char kind; (kind = words.next(word)) != 0;)
        if (kind == '"' && same(word, key)) return words.next(word) == '"' ? word : "";
    return {};
}

std::optional<Place> look_in_steam(const fs::path& program) {
    wchar_t text[MAX_PATH];
    DWORD size = sizeof(text);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", RRF_RT_REG_SZ, nullptr, text, &size) != ERROR_SUCCESS) return {};
    const fs::path steam = text;
    // <library>/steamapps/common/<game>/...
    fs::path game = program.parent_path();
    while (game.has_relative_path() && _wcsicmp(game.parent_path().filename().c_str(), L"common") != 0) game = game.parent_path();
    if (!game.has_relative_path()) return {};
    std::string id;
    std::error_code error;
    for (fs::directory_iterator it(game.parent_path().parent_path(), error), end; !error && id.empty() && it != end; it.increment(error)) {
        std::string about;
        if (it->path().extension() == L".acf" && script::read_file(it->path(), about) && same(value_of(about, "installdir"), utf8(game.filename()))) id = value_of(about, "appid");
    }
    if (id.empty()) return {};
    Roots roots{{}, game, known(FOLDERID_Documents), known(FOLDERID_LocalAppData), known(FOLDERID_RoamingAppData), known(FOLDERID_SavedGames), known(FOLDERID_LocalAppDataLow)};
    // Several people may play here: the one who played last.
    fs::path record;
    fs::file_time_type newest{};
    error.clear();
    for (fs::directory_iterator it(steam / "userdata", error), end; !error && it != end; it.increment(error)) {
        std::error_code missing;
        const fs::path file = it->path() / from_utf8(id) / "remotecache.vdf";
        const auto time = fs::last_write_time(file, missing);
        if (missing || (!record.empty() && time <= newest)) continue;
        record = file;
        newest = time;
    }
    std::string source;
    if (record.empty() || !script::read_file(record, source)) return {};
    roots.remote = record.parent_path() / "remote";
    return from_steam(source, roots);
}

}  // namespace

std::int64_t seconds(fs::file_time_type time) { return time.time_since_epoch().count() / 10'000'000 - 11'644'473'600; }  // it counts from 1601, in steps of 100 ns

bool matches(std::string_view path, std::string_view pattern) {
    if (pattern.empty()) return path.empty();
    if (pattern.front() == '*') {
        for (std::size_t i = 0;; ++i) {
            if (matches(path.substr(i), pattern.substr(1))) return true;
            if (i == path.size() || path[i] == '/') return false;
        }
    }
    return !path.empty() && (pattern.front() == '?' ? path.front() != '/' : lower(path.front()) == lower(pattern.front())) && matches(path.substr(1), pattern.substr(1));
}

std::vector<File> files(const Place& place) {
    std::error_code error;
    if (place.folder.empty() || !place.folder.is_absolute() || !place.folder.has_relative_path()) fail(tr("This is not a folder for saves", "这不是存档文件夹"));
    if (place.files.empty() && has_programs(place.folder)) fail(tr("There are programs in this folder, so it has to be said which files are saves", "这个文件夹里有程序，需要指明哪些文件是存档"));
    std::vector<File> out;
    if (!fs::is_directory(place.folder, error)) return out;
    std::uint64_t bytes = 0;
    std::size_t seen = 0;
    const std::size_t prefix = slashed(place.folder / "x").size() - 1;
    for (fs::recursive_directory_iterator it(place.folder, fs::directory_options::skip_permission_denied, error), end; !error && it != end; it.increment(error)) {
        std::error_code ignored;
        std::string path = slashed(it->path()).substr(prefix);
        const DWORD kind = GetFileAttributesW(it->path().c_str());
        if (kind == INVALID_FILE_ATTRIBUTES) continue;
        if (kind & FILE_ATTRIBUTE_DIRECTORY) {
            const bool link = kind & FILE_ATTRIBUTE_REPARSE_POINT;
            // The folder of a whole game is large: only go where a pattern can lead.
            const auto depth = std::count(path.begin(), path.end(), '/') + 1;
            const bool deep = place.files.empty() || std::any_of(place.files.begin(), place.files.end(), [&](const std::string& p) { return !p.starts_with('!') && std::count(p.begin(), p.end(), '/') >= depth; });
            if (link || !deep || (place.files.empty() && is_side_folder(utf8(it->path().filename())))) it.disable_recursion_pending();
            continue;
        }
        if (++seen > kMostFiles * 20) fail(tr("There are too many files in this folder", "这个文件夹里的文件太多"));
        if (!included(path, place.files)) continue;
        out.push_back({std::move(path), it->file_size(ignored), it->last_write_time(ignored)});
        bytes += out.back().size;
        if (out.size() > kMostFiles || bytes > kMostBytes) fail(tr("This is too much for saves: ", "作为存档太多了：") + slashed(place.folder));
    }
    if (error) fail(tr("This folder cannot be read: ", "无法读取这个文件夹：") + slashed(place.folder));
    std::sort(out.begin(), out.end(), [](const File& a, const File& b) { return a.path < b.path; });
    return out;
}

// ---- backups ----

fs::path Store::at(const std::string& id) const {
    if (!script::is_file_name(id)) fail(tr("There is no such backup", "没有这个备份"));
    return folder_ / from_utf8(id);
}

std::vector<Backup> Store::list() const {
    std::vector<Backup> out;
    std::error_code error;
    for (fs::directory_iterator it(folder_, error), end; !error && it != end; it.increment(error)) {
        Backup b;
        if (it->path().extension() != L".new" && read_backup(it->path(), b, nullptr)) out.push_back(std::move(b));
    }
    std::sort(out.begin(), out.end(), [](const Backup& a, const Backup& b) { return a.made != b.made ? a.made > b.made : a.id > b.id; });
    return out;
}

std::optional<Backup> Store::make(const Place& from, const std::string& name, bool automatic, const Json& info) {
    std::optional<Backup> made = copy(from, name, automatic, info);
    if (made && automatic) prune();
    return made;
}

std::optional<Backup> Store::copy(const Place& from, const std::string& name, bool automatic, const Json& info) {
    const std::vector<File> before = files(from);
    if (before.empty()) fail(tr("There are no saves in ", "这里没有存档：") + slashed(from.folder));
    std::error_code error;
    const std::int64_t now = std::time(nullptr);
    fs::create_directories(folder_, error);
    std::string id = time_text(now);
    for (int n = 2; fs::exists(folder_ / from_utf8(id), error); ++n) id = time_text(now) + " " + std::string(n < 10 ? "0" : "") + std::to_string(n);
    const fs::path fresh = folder_ / from_utf8(id + ".new");
    fs::remove_all(fresh, error);
    const auto drop = [&] { std::error_code ignored; fs::remove_all(fresh, ignored); };

    Json json;
    json.at("name") = Json::of(name);
    json.at("automatic") = Json::of(automatic);
    json.at("made") = number(static_cast<double>(now));
    std::int64_t saved = 0;
    Json list;
    list.kind = Json::Kind::List;
    std::string failed;
    for (const File& f : before) {
        const std::optional<Sum> sum = read(from.folder / from_utf8(f.path), fresh / "files" / from_utf8(f.path));
        if (!sum) {
            failed = f.path;
            break;
        }
        saved = std::max(saved, seconds(f.time));
        Json one;
        one.at("file") = Json::of(f.path);
        one.at("size") = number(static_cast<double>(sum->size));
        one.at("time") = number(static_cast<double>(seconds(f.time)));
        one.at("sum") = Json::of(hex(sum->value));
        list.items.push_back(std::move(one));
    }
    if (failed.empty() && fs::exists(folder_ / "mods", error)) {
        fs::copy(folder_ / "mods", fresh / "mods", fs::copy_options::recursive, error);
        if (error) failed = "mods";
    }
    if (files(from) != before) return drop(), std::nullopt;  // the game was writing
    if (!failed.empty()) {
        drop();
        fail(tr("This could not be copied: ", "无法复制：") + failed);
    }
    json.at("saved") = number(static_cast<double>(saved));
    json.at("folder") = Json::of(slashed(from.folder));
    json.at("patterns") = Json::of(from.files);  // also if there are none, which means all
    if (info.kind == Json::Kind::Table) json.at("info") = info;
    json.at("files") = std::move(list);
    // Only when it is complete does it get its name.
    Backup made;
    if (!write_text(fresh / "backup.json", json.write()) || !move_over(fresh, folder_ / from_utf8(id)) || !read_backup(folder_ / from_utf8(id), made, nullptr)) {
        drop();
        fail(tr("The backup could not be written to ", "无法把备份写入 ") + slashed(folder_));
    }
    return made;
}

void Store::prune() {
    std::size_t count = 0;
    for (const Backup& b : list()) {
        std::error_code ignored;
        if (b.automatic && ++count > kAutomatic) fs::remove_all(at(b.id), ignored);
    }
}

std::optional<Backup> Store::restore(const std::string& id, const Place& to) {
    Backup wanted;
    std::vector<Kept> kept;
    const fs::path from = at(id) / "files";
    if (!read_backup(at(id), wanted, &kept)) fail(tr("There is no such backup", "没有这个备份"));
    for (const Kept& k : kept) {
        if (!is_inside(k.path) || !included(k.path, to.files)) fail(tr("This backup has a file that does not belong to the saves: ", "这个备份里有不属于存档的文件：") + k.path);
        if (read(from / from_utf8(k.path)) != k.sum) fail(tr("This backup is damaged: ", "这个备份已损坏：") + k.path);
    }
    const std::vector<File> present = files(to);
    std::optional<Backup> before;
    for (int i = 0; !present.empty() && !before; ++i, Sleep(before ? 0 : 50)) {
        if (i == 5) fail(tr("The game is writing its saves; try again", "游戏正在写存档，请再试一次"));
        before = copy(to, "", true, {});
    }
    // From here on there is something to go back to. Old ones only go at the end, as `id` may be one of them.
    bool touched = false;
    std::vector<File> covered;  // the place may have been wider or narrower then
    for (const File& f : present)
        if (wanted.patterns && included(f.path, *wanted.patterns)) covered.push_back(f);
    // The data of mods, first next to where it goes. A backup without any is from before there was some.
    const fs::path mods = folder_ / "mods", fresh = folder_ / "mods.new", aside = folder_ / "mods.old";
    std::error_code problem;
    if (fs::exists(aside, problem) && !fs::exists(mods, problem)) move_over(aside, mods);  // the game ended in the middle of this the last time
    fs::remove_all(fresh, problem);
    fs::remove_all(aside, problem);
    fs::create_directories(fresh, problem);
    if (!problem && fs::exists(at(id) / "mods", problem)) fs::copy(at(id) / "mods", fresh, fs::copy_options::recursive, problem);
    if (problem) fail(tr("The data of the mods in this backup could not be copied", "无法复制这个备份里的 mod 数据"));
    if (fs::exists(mods, problem) && !move_over(mods, aside)) fail(tr("The data of the mods is in use; try again", "mod 数据正被占用，请再试一次"));
    std::string error = swap(from, kept, to, covered, touched);
    if (error.empty() && !move_over(fresh, mods)) error = tr("The data of the mods could not be put back", "无法放回 mod 数据");
    if (error.empty()) {
        fs::remove_all(aside, problem);
        return prune(), before;
    }
    if (fs::exists(aside, problem)) move_over(aside, mods);
    fs::remove_all(fresh, problem);
    if (touched) {
        bool ignored = false;
        std::string worse;
        if (before) {
            Backup b;
            std::vector<Kept> old;
            if (read_backup(at(before->id), b, &old)) worse = swap(at(before->id) / "files", old, to, files(to), ignored);
            else worse = before->id;
        } else {
            for (const Kept& k : kept) erase(to.folder / from_utf8(k.path));
        }
        if (!worse.empty()) fail(error + "\n" + tr("The saves from before could not be put back completely either. They are in the backup ", "之前的存档也没能完全放回去，它们在这个备份里：") + before->id);
    }
    fail(error);
}

void Store::rename(const std::string& id, const std::string& name) {
    const fs::path file = at(id) / "backup.json";
    fs::path fresh = file;
    fresh += L".new";
    std::string text;
    Json json;
    if (!script::read_file(file, text) || Json::parse(text, json) || json.kind != Json::Kind::Table) fail(tr("There is no such backup", "没有这个备份"));
    json.at("name") = Json::of(name);
    json.at("automatic") = Json::of(false);
    if (!write_text(fresh, json.write()) || !move_over(fresh, file)) fail(tr("The name could not be written", "无法保存名字"));
}

void Store::remove(const std::string& id) {
    Backup b;
    if (!read_backup(at(id), b, nullptr)) fail(tr("There is no such backup", "没有这个备份"));
    if (!script::recycle(at(id))) fail(tr("The backup could not be deleted", "无法删除这个备份"));
}

// ---- changes ----

struct Watch::Request {
    HANDLE folder = INVALID_HANDLE_VALUE;
    OVERLAPPED state{};
    alignas(DWORD) char names[16 * 1024];
    bool waits = false;

    explicit Request(const fs::path& path) {
        folder = CreateFileW(path.c_str(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
        state.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        ask();
    }
    ~Request() {
        DWORD ignored;
        if (waits && (CancelIoEx(folder, &state) || GetLastError() == ERROR_NOT_FOUND)) GetOverlappedResult(folder, &state, &ignored, TRUE);  // it writes into this object until then
        if (folder != INVALID_HANDLE_VALUE) CloseHandle(folder);
        if (state.hEvent) CloseHandle(state.hEvent);
    }
    void ask() {
        waits = folder != INVALID_HANDLE_VALUE && state.hEvent &&
                ReadDirectoryChangesW(folder, names, sizeof(names), TRUE, FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE, nullptr, &state, nullptr);
    }
};

Watch::Watch() = default;
Watch::~Watch() = default;

void Watch::on(const Place& place) {
    if (request_ && request_->waits && place_.folder == place.folder && place_.files == place.files) return;
    request_.reset();
    place_ = place;
    request_ = std::make_unique<Request>(place.folder);
}

bool Watch::changed() {
    bool out = false;
    DWORD size = 0;
    while (request_ && request_->waits && HasOverlappedIoCompleted(&request_->state)) {
        if (!GetOverlappedResult(request_->folder, &request_->state, &size, FALSE)) {
            request_.reset();  // the folder is gone
            return true;
        }
        if (!size) out = true;  // too much at once for the names
        for (const char* at = request_->names; size;) {
            const auto& one = *reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(at);
            out |= included(slashed(fs::path(std::wstring(one.FileName, one.FileNameLength / sizeof(wchar_t)))), place_.files);
            if (!one.NextEntryOffset) break;
            at += one.NextEntryOffset;
        }
        request_->ask();
    }
    return out;
}

// ---- where the saves are ----

std::optional<Place> from_steam(std::string_view record, const Roots& roots) {
    const std::map<std::string, const fs::path*> numbers{{"0", &roots.remote}, {"1", &roots.game}, {"2", &roots.documents}, {"3", &roots.local}, {"4", &roots.roaming}, {"9", &roots.saved_games}, {"12", &roots.low}};
    // "<id>" { "ChangeNumber" "3"   "<file>" { "root" "12" ... } ... }
    std::vector<std::pair<std::string, std::string>> all;  // number, file
    Words words{record};
    std::string word, key, file;
    int depth = 0;
    for (char kind; (kind = words.next(word)) != 0;) {
        if (kind == '{') {
            if (++depth == 2) file = key;
            key.clear();
        } else if (kind == '}') --depth, key.clear();
        else if (key.empty()) key = word;
        else {
            if (depth == 2 && key == "root") all.emplace_back(word, file);
            key.clear();
        }
    }
    // The root that has the most files that are really there: a list can have old entries, and settings elsewhere.
    std::map<std::string, std::vector<std::string>> there;
    for (auto& [number, path] : all) {
        std::replace(path.begin(), path.end(), '\\', '/');
        std::error_code error;
        const auto root = numbers.find(number);
        if (root == numbers.end() || root->second->empty() || !is_inside(path) || is_noise(path) || !fs::is_regular_file(*root->second / from_utf8(path), error)) continue;
        there[number].push_back(path);
    }
    const auto best = std::max_element(there.begin(), there.end(), [](const auto& a, const auto& b) { return a.second.size() < b.second.size(); });
    if (best == there.end()) return {};
    // The deepest folder that has them all.
    const auto folder_of = [](const std::string& p) { return p.substr(0, p.rfind('/') == p.npos ? 0 : p.rfind('/') + 1); };
    const std::vector<std::string>& list = best->second;
    std::string common = folder_of(list.front());
    for (const std::string& p : list)
        while (!p.starts_with(common)) common = folder_of(common.substr(0, common.size() - 1));
    const fs::path& root = *numbers.at(best->first);
    Place place{common.empty() ? root : root / from_utf8(common.substr(0, common.size() - 1)), {}, "steam"};
    // A folder that others use as well: only what Steam names.
    if ((common.empty() && best->first != "0") || (best->first == "1" && has_programs(place.folder)))
        for (const std::string& p : list) place.files.push_back(p.substr(common.size()));
    place.folder.make_preferred();
    return place;
}

std::vector<Place> find(const fs::path& program, const fs::path& usual) {
    std::vector<Place> out;
    if (auto steam = look_in_steam(program)) out.push_back(std::move(*steam));
    std::error_code error;
    if (!usual.empty() && fs::is_directory(usual, error)) {
        Place place{fs::path(usual).lexically_normal().make_preferred(), {}, "engine"};
        if (!place.folder.has_filename()) place.folder = place.folder.parent_path();
        const bool known = std::any_of(out.begin(), out.end(), [&](const Place& p) { return fs::equivalent(p.folder, place.folder, error); });
        try {
            if (!known && !files(place).empty()) out.push_back(std::move(place));
        } catch (const std::runtime_error&) {
            // too much to be only saves
        }
    }
    return out;
}

std::optional<Place> remembered(const fs::path& settings) {
    const Json json = settings::read(settings);
    const Json* saves = json.find("saves");
    if (!saves || saves->text_of("folder").empty()) return {};
    return Place{from_utf8(saves->text_of("folder")).make_preferred(), saves->texts_of("files"), "user"};
}

bool remember(const fs::path& settings, const std::optional<Place>& place) {
    return settings::update(settings, [&](Json& json) {
        if (!place) return json.erase("saves");
        Json saves;
        saves.at("folder") = Json::of(slashed(place->folder));
        saves.put("files", Json::of(place->files));
        json.put("saves", std::move(saves));
    });
}

}  // namespace lens::saves
