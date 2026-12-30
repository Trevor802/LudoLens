#include "launcher/processes.h"

#include <algorithm>
#include <filesystem>
#include <memory>

#include "common/alive.h"
#include "common/anti_cheat.h"

namespace launcher {
namespace {

namespace fs = std::filesystem;

struct HandleCloser {
    void operator()(void* h) const { if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h); }
};
using UniqueHandle = std::unique_ptr<void, HandleCloser>;

bool present(const fs::path& path) {
    std::error_code ignored;
    return fs::exists(path, ignored);
}

}  // namespace

Kind inspect_files(const fs::path& exe) {
    Kind p;
    const fs::path dir = exe.parent_path();
    // Unreal: <game>/<project>/Binaries/Win64/<program>, next to <project>/Content/Paks. Version 3 has no such folder.
    const fs::path project = dir.parent_path().parent_path();
    if (_wcsicmp(dir.parent_path().filename().c_str(), L"Binaries") == 0 && present(project / L"Content" / L"Paks")) {
        p.engine = Engine::Unreal;
        p.anti_cheat = lens::anti_cheat::beside(exe);
        return p;
    }
    // The data folder tells the game apart from helpers such as UnityCrashHandler64.exe.
    if (!present(dir / (exe.stem().wstring() + L"_Data"))) return p;
    if (present(dir / L"GameAssembly.dll")) p.engine = Engine::Il2Cpp;
    else if (present(dir / L"UnityPlayer.dll") || present(dir / L"MonoBleedingEdge") || present(dir / L"Mono")) p.engine = Engine::Mono;
    p.anti_cheat = lens::anti_cheat::beside(exe);
    return p;
}

namespace {

// Main windows only: no tooltips and dialogs.
bool is_main(HWND hwnd) { return IsWindowVisible(hwnd) && !GetWindow(hwnd, GW_OWNER) && !(GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOOLWINDOW); }

BOOL CALLBACK add_window(HWND hwnd, LPARAM out) {
    auto& list = *reinterpret_cast<std::vector<Process>*>(out);
    if (!is_main(hwnd)) return TRUE;
    wchar_t title[256];
    const int length = GetWindowTextW(hwnd, title, 256);
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (!length || !pid || pid == GetCurrentProcessId()) return TRUE;
    if (std::any_of(list.begin(), list.end(), [pid](const Process& p) { return p.pid == pid; })) return TRUE;

    UniqueHandle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    wchar_t path[1024];
    DWORD size = 1024;
    if (!process || !QueryFullProcessImageNameW(process.get(), 0, path, &size)) return TRUE;
    Process p;
    p.pid = pid;
    p.window = hwnd;
    p.title = to_utf8(std::wstring(title, length));
    const fs::path exe(std::wstring(path, size));
    p.name = to_utf8(exe.filename().wstring());
    USHORT machine = 0, native = 0;
    p.x86 = IsWow64Process2(process.get(), &machine, &native) && machine == IMAGE_FILE_MACHINE_I386;
    p.path = exe;
    const Kind kind = inspect_files(exe);
    p.engine = kind.engine;
    p.anti_cheat = kind.anti_cheat;
    p.injected = p.engine != Engine::Other && lens::alive::check(pid);
    list.push_back(std::move(p));
    return TRUE;
}

}  // namespace

std::string to_utf8(const std::wstring& text) {
    std::string out(WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), static_cast<int>(out.size()), nullptr, nullptr);
    return out;
}

std::wstring from_utf8(const std::string& text) {
    std::wstring out(MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), static_cast<int>(out.size()));
    return out;
}

std::wstring path_of(DWORD pid) {
    const UniqueHandle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    wchar_t path[1024];
    DWORD size = 1024;
    return process && QueryFullProcessImageNameW(process.get(), 0, path, &size) ? std::wstring(path, size) : std::wstring();
}

bool has_window(DWORD pid) {
    struct Search { DWORD pid; bool found; } search{pid, false};
    EnumWindows([](HWND hwnd, LPARAM at) -> BOOL {
        auto& s = *reinterpret_cast<Search*>(at);
        DWORD owner = 0;
        GetWindowThreadProcessId(hwnd, &owner);
        s.found = owner == s.pid && is_main(hwnd) && GetWindowTextLengthW(hwnd) > 0;
        return !s.found;
    }, reinterpret_cast<LPARAM>(&search));
    return search.found;
}

std::vector<Process> list_processes() {
    std::vector<Process> list;
    EnumWindows(add_window, reinterpret_cast<LPARAM>(&list));
    const auto rank = [](const Process& p) { return p.engine == Engine::Other ? 1 : 0; };
    std::sort(list.begin(), list.end(), [&](const Process& a, const Process& b) {
        if (rank(a) != rank(b)) return rank(a) < rank(b);
        const int order = _stricmp(a.name.c_str(), b.name.c_str());
        return order ? order < 0 : a.pid < b.pid;
    });
    return list;
}

}  // namespace launcher
