#pragma once
#include <windows.h>

#include <filesystem>
#include <initializer_list>
#include <string>

#include "common/settings.h"

namespace lens {

// Dialogs for choosing files run in a program of their own: here they would load all sorts of things into the game, and
// what keeps mouse and keyboard from the game would get in their way. Gives the process, or null.
inline HANDLE ask_for_files(const wchar_t* option, std::initializer_list<std::filesystem::path> with) {
    const std::wstring program = settings::beside(sizeof(void*) == 8 ? L"ludolens-inject-x64.exe" : L"ludolens-inject-x86.exe");
    std::wstring line = L"\"" + program + L"\" " + option;
    for (const auto& w : with) line += L" \"" + w.wstring() + L"\"";
    STARTUPINFOW start{sizeof(start)};
    PROCESS_INFORMATION made{};
    if (!CreateProcessW(program.c_str(), line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &start, &made)) return nullptr;
    AllowSetForegroundWindow(made.dwProcessId);
    CloseHandle(made.hThread);
    return made.hProcess;
}

}  // namespace lens
