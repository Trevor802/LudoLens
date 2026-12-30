#pragma once
#include <windows.h>

#include <string>

// A running agent holds a named mutex. The DLL being loaded proves nothing: it can outlive the panel.
namespace lens::alive {

inline std::wstring name(DWORD pid) { return L"Local\\LudoLens-agent-" + std::to_wstring(pid); }

inline bool check(DWORD pid) {
    const HANDLE mutex = OpenMutexW(SYNCHRONIZE, FALSE, name(pid).c_str());
    if (mutex) CloseHandle(mutex);
    return mutex || GetLastError() == ERROR_ACCESS_DENIED;  // denied: the game runs as administrator
}

}  // namespace lens::alive
