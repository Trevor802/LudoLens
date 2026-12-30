#include "script/folders.h"

#include <windows.h>
#include <objbase.h>
#include <shellapi.h>

#include <algorithm>
#include <string_view>

#include "script/files.h"

namespace lens::script {
namespace {

std::string lower(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return s;
}

std::string plain(const std::string& name) {
    std::string out;
    for (const char c : lower(name))
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || static_cast<unsigned char>(c) >= 0x80) out += c;
    return out;
}

}  // namespace

std::vector<std::string> names_from(const std::filesystem::path& program) {
    std::string name = utf8(program.filename());
    for (const std::string_view ending : {".exe", "-shipping", "-win64", "-win32", "-wingdk"})  // Unreal adds the latter
        if (lower(name).ends_with(ending)) name.resize(name.size() - ending.size());
    std::vector<std::string> names{name};
    // Stores put a game into a folder with its name, which is often the better one.
    for (auto folder = program.parent_path(); folder.has_relative_path(); folder = folder.parent_path()) {
        if (lower(utf8(folder.parent_path().filename())) != "common") continue;
        names.insert(names.begin(), utf8(folder.filename()));
        break;
    }
    return names;
}

std::vector<std::string> game_names() {
    wchar_t path[MAX_PATH];
    return names_from(std::wstring(path, GetModuleFileNameW(nullptr, path, MAX_PATH)));
}

bool is_for(const std::string& folder, const std::vector<std::string>& names) {
    const std::string wanted = plain(folder);
    return !wanted.empty() && std::any_of(names.begin(), names.end(), [&](const std::string& n) { return plain(n) == wanted; });
}

std::string game_folder(const std::filesystem::path& root, const std::vector<std::string>& names) {
    std::error_code error;
    for (std::filesystem::directory_iterator it(root, error), end; !error && it != end; it.increment(error)) {
        std::error_code ignored;
        if (const std::string name = utf8(it->path().filename()); it->is_directory(ignored) && is_for(name, names)) return name;
    }
    return names.front();
}

std::filesystem::path assets_beside(const std::filesystem::path& scripts) { return scripts.parent_path() / "assets"; }

bool is_file_name(const std::string& name) {
    const bool strange = std::any_of(name.begin(), name.end(), [](char c) { return static_cast<unsigned char>(c) < 0x20 || std::string_view("\\/:*?\"<>|").find(c) != std::string_view::npos; });
    return !name.empty() && !strange && name.front() != ' ' && name.back() != ' ' && name.back() != '.';
}

std::string slashed(const std::filesystem::path& path) {
    std::string text = utf8(path);
    std::replace(text.begin(), text.end(), '\\', '/');
    return text;
}

bool recycle(const std::filesystem::path& file) {
    std::error_code error;
    std::wstring from = std::filesystem::absolute(file, error).make_preferred().wstring();
    if (error) return false;
    from += L'\0';  // it is a list, which ends with an empty name
    const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE));
    SHFILEOPSTRUCTW op{};
    op.wFunc = FO_DELETE;
    op.pFrom = from.c_str();
    // Windows still asks if the drive has no recycle bin and the file would be gone for good.
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI | FOF_WANTNUKEWARNING;
    const bool done = SHFileOperationW(&op) == 0 && !op.fAnyOperationsAborted;
    if (com) CoUninitialize();
    return done && !std::filesystem::exists(file, error);
}

std::string description(const std::string& source) {
    for (std::string_view rest = source; !rest.empty();) {
        const std::size_t end = rest.find('\n');
        std::string_view line = rest.substr(0, end);
        rest = end == rest.npos ? std::string_view() : rest.substr(end + 1);
        const std::size_t from = line.find_first_not_of(" \t\r");
        if (from == line.npos) continue;
        line.remove_prefix(from);
        if (!line.starts_with("--")) return {};
        const std::size_t text = line.find_first_not_of(" \t-[");
        if (text == line.npos || line[text] == '\r') continue;
        line = line.substr(text);
        while (line.ends_with('\r') || line.ends_with(' ')) line.remove_suffix(1);
        return std::string(line);
    }
    return {};
}

}  // namespace lens::script
