#include "agent/ai_programs.h"

#include <algorithm>
#include <filesystem>
#include <system_error>
#include <vector>

#include "script/files.h"

namespace lens::programs {
namespace {

namespace fs = std::filesystem;

// Those folders in `root` whose name begins like that.
std::vector<fs::path> folders(const fs::path& root, const std::wstring& begin) {
    std::vector<fs::path> out;
    WIN32_FIND_DATAW entry;
    const HANDLE all = FindFirstFileW((root / (begin + L"*")).c_str(), &entry);
    if (all == INVALID_HANDLE_VALUE) return out;
    do
        if ((entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && entry.cFileName[0] != L'.') out.push_back(root / entry.cFileName);
    while (FindNextFileW(all, &entry));
    FindClose(all);
    return out;
}

// What npm has installed in a folder. Where the program is within the package of Codex has changed between versions.
void in_npm(const fs::path& folder, bool claude, std::vector<fs::path>& out) {
    const fs::path modules = folder / L"node_modules";
    if (claude) return out.push_back(modules / L"@anthropic-ai" / L"claude-code" / L"bin" / L"claude.exe");
    std::error_code error;
    fs::recursive_directory_iterator it(modules / L"@openai", fs::directory_options::skip_permission_denied, error);
    for (; !error && it != fs::recursive_directory_iterator(); it.increment(error))
        if (it->path().filename() == L"codex.exe") out.push_back(it->path());
}

// The PATH of this process, and what it is now in the registry: Steam and the game may run since before the program was installed.
std::vector<std::wstring> path_folders() {
    std::wstring all = variable(L"PATH");
    const auto add = [&](HKEY root, const wchar_t* key) {
        DWORD size = 0;
        if (RegGetValueW(root, key, L"Path", RRF_RT_REG_SZ, nullptr, nullptr, &size)) return;
        std::wstring text(size / sizeof(wchar_t) + 1, L'\0');
        size = static_cast<DWORD>(text.size() * sizeof(wchar_t));
        if (!RegGetValueW(root, key, L"Path", RRF_RT_REG_SZ, nullptr, text.data(), &size)) all += L';' + std::wstring(text.c_str());
    };
    add(HKEY_CURRENT_USER, L"Environment");
    add(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Environment");
    std::vector<std::wstring> out;
    for (std::size_t at = 0; at < all.size();) {
        const std::size_t end = std::min(all.find(L';', at), all.size());
        std::wstring one = all.substr(at, end - at);
        std::erase(one, L'"');
        if (one.size() > 2 && one[1] == L':') out.push_back(std::move(one));  // not one that depends on the current folder
        at = end + 1;
    }
    return out;
}

bool is_key(const wchar_t* v) { return !_wcsnicmp(v, L"ANTHROPIC_API_KEY=", 18) || !_wcsnicmp(v, L"ANTHROPIC_AUTH_TOKEN=", 21); }

std::wstring variables(bool with_key) {
    std::wstring out;
    wchar_t* const all = GetEnvironmentStringsW();
    if (!all) return out;
    for (const wchar_t* v = all; *v; v += wcslen(v) + 1)
        if (with_key || !is_key(v)) out.append(v, wcslen(v) + 1);
    FreeEnvironmentStringsW(all);
    out += L'\0';
    return out;
}

}  // namespace

std::wstring variable(const wchar_t* name) {
    const DWORD size = GetEnvironmentVariableW(name, nullptr, 0);
    std::wstring text(size, L'\0');
    text.resize(size ? GetEnvironmentVariableW(name, text.data(), size) : 0);
    return text;
}

std::wstring find(AiKind kind) {
    const bool claude = kind == AiKind::Claude;
    const wchar_t* const name = claude ? L"claude.exe" : L"codex.exe";
    const fs::path home = variable(L"USERPROFILE"), roaming = variable(L"APPDATA"), local = variable(L"LOCALAPPDATA");
    std::vector<fs::path> places;
    if (claude) places.push_back(home / L".local" / L"bin" / name);
    else {
        places.push_back(local / L"Programs" / L"OpenAI" / L"Codex" / L"bin" / name);
        for (const auto& f : folders(local / L"OpenAI" / L"Codex" / L"bin", L"")) places.push_back(f / name);  // of the Codex app
    }
    places.push_back(local / L"Microsoft" / L"WinGet" / L"Links" / name);
    in_npm(roaming / L"npm", claude, places);
    for (const auto& folder : path_folders()) {
        places.push_back(fs::path(folder) / name);
        in_npm(folder, claude, places);
    }
    // The extensions for VS Code and its relatives bring the whole program along, and share the sign-in with it.
    for (const wchar_t* editor : {L".vscode", L".vscode-insiders", L".cursor", L".windsurf"})
        for (const auto& f : folders(home / editor / L"extensions", claude ? L"anthropic.claude-code-" : L"openai.chatgpt-"))
            if (claude) places.push_back(f / L"resources" / L"native-binary" / name);
            else
                for (const auto& system : folders(f / L"bin", L"windows-")) places.push_back(system / name);
    // Of Codex the newest, as an old one next to the app can no longer use the current models. Claude Code keeps itself up to date.
    std::wstring best;
    ULONGLONG newest = 0;
    for (const auto& path : places) {
        WIN32_FILE_ATTRIBUTE_DATA a;
        if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &a) || (a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        const ULONGLONG time = static_cast<ULONGLONG>(a.ftLastWriteTime.dwHighDateTime) << 32 | a.ftLastWriteTime.dwLowDateTime;
        if (best.empty() || (!claude && time > newest)) best = path.wstring(), newest = time;
    }
    return best;
}

bool has_both(AiKind kind) {
    if (kind != AiKind::Claude || (variable(L"ANTHROPIC_API_KEY").empty() && variable(L"ANTHROPIC_AUTH_TOKEN").empty())) return false;
    if (!variable(L"ANTHROPIC_BASE_URL").empty()) return false;  // the key is for another service, which the subscription is not
    fs::path folder = variable(L"CLAUDE_CONFIG_DIR");
    if (folder.empty()) folder = fs::path(variable(L"USERPROFILE")) / L".claude";
    std::string text;  // only whether there is a sign-in; the file can also hold others
    const bool both = script::read_file(folder / L".credentials.json", text) && text.find("\"claudeAiOauth\"") != text.npos;
    SecureZeroMemory(text.data(), text.size());
    return both;
}

std::wstring environment(AiKind kind, bool use_key) { return variables(use_key || !has_both(kind)); }

HANDLE sign_in(AiKind kind, const std::wstring& program) {
    wchar_t system[MAX_PATH];
    const std::wstring shell = std::wstring(system, GetSystemDirectoryW(system, MAX_PATH)) + L"\\cmd.exe";
    // Stays open if it fails, so that the reason can be read.
    std::wstring line = L"\"" + shell + L"\" /d /s /c \"\"" + program + (kind == AiKind::Claude ? L"\" auth login" : L"\" login") + L" || pause\"";
    std::wstring own = variables(false);
    STARTUPINFOW info{sizeof(info)};
    PROCESS_INFORMATION made{};
    if (!CreateProcessW(shell.c_str(), line.data(), nullptr, nullptr, FALSE, CREATE_NEW_CONSOLE | CREATE_UNICODE_ENVIRONMENT, own.empty() ? nullptr : own.data(), variable(L"USERPROFILE").c_str(), &info, &made)) return nullptr;
    CloseHandle(made.hThread);
    return made.hProcess;
}

}  // namespace lens::programs
