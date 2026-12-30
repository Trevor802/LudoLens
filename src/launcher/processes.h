#pragma once
#include <windows.h>

#include <filesystem>
#include <string>
#include <vector>

namespace launcher {

enum class Engine { Other, Il2Cpp, Mono, Unreal };

struct Kind {
    Engine engine = Engine::Other;
    bool anti_cheat = false;
};
// Judges by the files next to the program, which works without any access to a process.
Kind inspect_files(const std::filesystem::path& exe);

struct Process {
    DWORD pid = 0;
    std::filesystem::path path;
    HWND window = nullptr;
    std::string name, title;  // UTF-8
    Engine engine = Engine::Other;
    bool x86 = false;
    bool anti_cheat = false;
    bool injected = false;
};

// Programs with a visible window; supported games come first.
std::vector<Process> list_processes();

std::wstring path_of(DWORD pid);  // of its program; empty if Windows does not tell
bool has_window(DWORD pid);       // a visible one with a title, as in the list

std::string to_utf8(const std::wstring& text);
std::wstring from_utf8(const std::string& text);

}  // namespace launcher
