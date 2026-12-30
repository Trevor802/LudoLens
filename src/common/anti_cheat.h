#pragma once
#include <windows.h>
#include <tlhelp32.h>

#include <cwchar>
#include <filesystem>
#include <string>

// Finds out whether a game comes with anti-cheat, for a warning: with it running, injecting fails or gets the user banned.
// Nothing here or elsewhere hides LudoLens from it.
namespace lens::anti_cheat {

inline bool begins(const std::wstring& name, const wchar_t* with) { return _wcsnicmp(name.c_str(), with, std::wcslen(with)) == 0; }

// Whether a folder of this name belongs to one, such as EasyAntiCheat_EOS.
inline bool is_folder(const std::wstring& name) { return begins(name, L"EasyAntiCheat") || begins(name, L"BattlEye"); }

inline bool in_folder(const std::filesystem::path& folder) {
    std::error_code error;
    for (std::filesystem::directory_iterator it(folder, error), end; !error && it != end; it.increment(error)) {
        const std::wstring name = it->path().filename().wstring();
        if (_wcsicmp(name.c_str(), L"start_protected_game.exe") == 0) return true;
        if (std::error_code failed; is_folder(name) && it->is_directory(failed)) return true;
    }
    return false;
}

// Looks beside the program, and for Unreal, <game>/<project>/Binaries/Win64/<program>, in the folders above as well.
inline bool beside(const std::filesystem::path& exe) {
    const std::filesystem::path dir = exe.parent_path(), project = dir.parent_path().parent_path();
    if (in_folder(dir)) return true;
    return _wcsicmp(dir.parent_path().filename().c_str(), L"Binaries") == 0 && (in_folder(project) || in_folder(project.parent_path()));
}

// Whether the process has loaded the part of one that sits within the game.
inline bool loaded(DWORD pid) {
    const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, pid);
    if (snap == INVALID_HANDLE_VALUE) return false;
    MODULEENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    bool found = false;
    for (BOOL ok = Module32FirstW(snap, &entry); ok && !found; ok = Module32NextW(snap, &entry))
        found = begins(entry.szModule, L"EasyAntiCheat") || begins(entry.szModule, L"BEClient");
    CloseHandle(snap);
    return found;
}

}  // namespace lens::anti_cheat
