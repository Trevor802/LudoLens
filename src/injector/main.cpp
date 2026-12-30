// ludolens-inject-<arch>.exe <pid | process.exe> [class to open | --selftest | --selftest-assets | --starting]
// Loads the agent DLL that sits next to this executable into the target process. With --starting the game has only just begun, and the agent waits for its engine.
// ludolens-inject-<arch>.exe --import <folder>
// Asks the user for files and copies them there; the panel starts this. FBX files become GLB files on the way.
// ludolens-inject-<arch>.exe --unpack <folder>
// Asks the user for the zip of a mod and unpacks it to <folder>/files; <folder>/result.json has its name, or the error. The panel does the rest.
// ludolens-inject-<arch>.exe --pack <folder of a mod> <name of the zip> <folder>
// Asks the user where to put a zip of the mod and makes it; <folder>/result.json has its path, or the error.
// ludolens-inject-<arch>.exe --convert <model.fbx> <model.glb>
#include <windows.h>
#include <commdlg.h>
#include <objbase.h>
#include <shellapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "common/alive.h"
#include "common/anti_cheat.h"
#include "common/inject_result.h"
#include "common/language.h"
#include "common/obj_files.h"
#include "injector/fbx.h"
#include "injector/zip.h"
#include "common/json.h"
#include "script/files.h"

namespace {

struct HandleCloser {
    void operator()(void* h) const { if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h); }
};
using UniqueHandle = std::unique_ptr<void, HandleCloser>;

int fail(const wchar_t* what, InjectResult result = kFailed) {
    std::fwprintf(stderr, L"error: %ls (win32 %lu)\n", what, GetLastError());
    return result;
}

// Returns 0 if nothing matches, and refuses to guess between several matches.
DWORD find_process(const wchar_t* arg) {
    wchar_t* end = nullptr;
    const unsigned long pid = std::wcstoul(arg, &end, 10);
    if (end && *end == 0) return pid;
    UniqueHandle snap(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    DWORD found = 0;
    for (BOOL ok = Process32FirstW(snap.get(), &entry); ok; ok = Process32NextW(snap.get(), &entry)) {
        if (_wcsicmp(entry.szExeFile, arg) != 0) continue;
        if (found) {
            std::fwprintf(stderr, L"several processes are named %ls; pass a pid instead\n", arg);
            return 0;
        }
        found = entry.th32ProcessID;
    }
    return found;
}

// Loading the same DLL again would start nothing and only keep it from unloading later.
bool is_loaded(DWORD pid, const std::wstring& dll) {
    UniqueHandle snap(CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, pid));
    MODULEENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL ok = Module32FirstW(snap.get(), &entry); ok; ok = Module32NextW(snap.get(), &entry))
        if (_wcsicmp(entry.szExePath, dll.c_str()) == 0) return true;
    return false;
}

std::wstring wide(const std::string& text) {
    std::wstring out(MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0), 0);
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), static_cast<int>(out.size()));
    return out;
}

// What went wrong with a model, or an empty text.
std::wstring problems(const std::filesystem::path& file, const lens::Converted& result) {
    if (!result.error.empty()) return file.filename().wstring() + L"\n" + wide(result.error) + L"\n\n";
    if (result.pictures.empty()) return {};
    std::wstring out = file.filename().wstring() + L"\n" +
                       wide(lens::tr("Imported, but these pictures were not found next to it or cannot be read. Put them into the same folder as the FBX file and import it again:", "已导入，但下面的图片在旁边找不到，或无法读取。把它们放到 FBX 文件所在的文件夹里，再导入一次：")) + L"\n";
    for (const std::string& p : result.pictures) out += L"  " + wide(p) + L"\n";
    return out + L"\n";
}

int import_files(const wchar_t* folder) {
    lens::language::load();
    std::vector<wchar_t> chosen(1 << 16);  // the folder and the names, or one whole path; ends with an empty name
    OPENFILENAMEW ask{sizeof(ask)};
    const std::wstring filter = lens::file_filter(lens::tr("Pictures, models, sounds, AssetBundles and paks", "图片、模型、声音、AssetBundle 和 pak"), L"*.png, *.jpg, *.glb, *.fbx, *.obj, *.wav, *.mp3, *.bundle, *.pak",
                                                  L"*.wav;*.mp3;*.m4a;*.flac;*.png;*.jpg;*.jpeg;*.glb;*.fbx;*.obj;*.bundle;*.unity3d;*.assetbundle;*.pak;*.utoc;*.ucas") +
                                lens::file_filter(lens::tr("All files", "所有文件"), L"*.*", L"*.*");
    ask.lpstrFilter = filter.c_str();
    const std::wstring title = wide(lens::tr("LudoLens: import assets", "LudoLens：导入资源"));
    ask.lpstrTitle = title.c_str();
    ask.lpstrFile = chosen.data();
    ask.nMaxFile = static_cast<DWORD>(chosen.size() - 1);
    ask.Flags = OFN_EXPLORER | OFN_ALLOWMULTISELECT | OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
    (void)CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);  // for pictures
    if (!GetOpenFileNameW(&ask)) return CommDlgExtendedError() ? kFailed : 0;
    std::vector<std::filesystem::path> files;
    if (ask.nFileOffset && !chosen[ask.nFileOffset - 1]) {
        const std::wstring parent = chosen.data();
        for (const wchar_t* name = chosen.data() + ask.nFileOffset; *name; name += std::wcslen(name) + 1) files.push_back(std::filesystem::path(parent) / name);
    } else files.emplace_back(chosen.data());
    for (std::size_t i = 0, n = files.size(); i < n; ++i)
        if (_wcsicmp(files[i].extension().c_str(), L".obj") == 0)
            for (const auto& other : lens::obj_files(files[i]))
                if (std::find(files.begin(), files.end(), other) == files.end()) files.push_back(other);
    for (std::size_t i = 0, n = files.size(); i < n; ++i)  // since Unreal 5 most of a pak is in two files beside it
        if (_wcsicmp(files[i].extension().c_str(), L".pak") == 0)
            for (const wchar_t* extension : {L".utoc", L".ucas"}) {
                auto other = files[i];
                other.replace_extension(extension);
                if (std::error_code none; std::filesystem::exists(other, none) && std::find(files.begin(), files.end(), other) == files.end()) files.push_back(other);
            }
    std::error_code error;
    const auto made = std::filesystem::temp_directory_path() / (L"ludolens-import-" + std::to_wstring(GetCurrentProcessId()));
    std::wstring wrong;
    for (auto& file : files) {
        if (_wcsicmp(file.extension().c_str(), L".fbx") != 0) continue;
        std::filesystem::create_directories(made, error);
        const auto glb = made / file.filename().replace_extension(L".glb");
        const lens::Converted result = lens::fbx_to_glb(file, glb);
        wrong += problems(file, result);
        if (result.error.empty()) file = glb;
        else file.clear();
    }
    std::erase_if(files, [](const auto& f) { return f.empty(); });
    if (!wrong.empty()) MessageBoxW(nullptr, wrong.c_str(), ask.lpstrTitle, MB_ICONWARNING | MB_SETFOREGROUND);
    if (files.empty()) {
        std::filesystem::remove_all(made, error);
        return kFailed;
    }
    std::wstring from;  // a list, each with its zero
    for (const auto& file : files) from += file.wstring() + L'\0';
    const std::wstring to = std::wstring(folder) + L'\0';
    SHFILEOPSTRUCTW copy{};
    copy.wFunc = FO_COPY;
    copy.pFrom = from.c_str();
    copy.pTo = to.c_str();
    copy.fFlags = FOF_NOCONFIRMMKDIR;  // Windows asks before it replaces a file
    const int failed = SHFileOperationW(&copy);
    std::filesystem::remove_all(made, error);
    return failed ? kFailed : 0;
}

int pack_mod(const std::filesystem::path& mod, const std::wstring& name, const std::filesystem::path& folder) {
    lens::language::load();
    std::vector<wchar_t> chosen(1 << 15);
    if (name.size() < chosen.size()) std::copy(name.begin(), name.end(), chosen.begin());
    OPENFILENAMEW ask{sizeof(ask)};
    const std::wstring filter = lens::file_filter(lens::tr("Zip files", "zip 文件"), L"*.zip", L"*.zip");
    ask.lpstrFilter = filter.c_str();
    const std::wstring title = wide(lens::tr("LudoLens: export a mod", "LudoLens：导出 mod"));
    ask.lpstrTitle = title.c_str();
    ask.lpstrDefExt = L"zip";
    ask.lpstrFile = chosen.data();
    ask.nMaxFile = static_cast<DWORD>(chosen.size() - 1);
    ask.Flags = OFN_EXPLORER | OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_HIDEREADONLY;
    if (!GetSaveFileNameW(&ask)) return CommDlgExtendedError() ? kFailed : 0;
    const std::filesystem::path zip = chosen.data();
    const std::string error = lens::make_zip(mod, zip);
    std::error_code ignored;
    std::filesystem::create_directories(folder, ignored);
    std::ofstream out(folder / L"result.json", std::ios::binary);
    out << "{ \"file\": " << lens::Json::quote(lens::script::utf8(zip)) << ", \"error\": " << lens::Json::quote(error) << " }\n";
    out.close();
    return out.fail() ? kFailed : 0;
}

int unpack_mod(const std::filesystem::path& folder) {
    lens::language::load();
    std::vector<wchar_t> chosen(1 << 15);
    OPENFILENAMEW ask{sizeof(ask)};
    const std::wstring filter = lens::file_filter(lens::tr("Zip files", "zip 文件"), L"*.zip", L"*.zip");
    ask.lpstrFilter = filter.c_str();
    const std::wstring title = wide(lens::tr("LudoLens: install a mod", "LudoLens：安装 mod"));
    ask.lpstrTitle = title.c_str();
    ask.lpstrFile = chosen.data();
    ask.nMaxFile = static_cast<DWORD>(chosen.size() - 1);
    ask.Flags = OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR | OFN_HIDEREADONLY;
    if (!GetOpenFileNameW(&ask)) return CommDlgExtendedError() ? kFailed : 0;
    const std::filesystem::path zip = chosen.data();
    std::error_code ignored;
    std::filesystem::create_directories(folder, ignored);
    const std::string error = lens::unzip(zip, folder / L"files");
    std::ofstream out(folder / L"result.json", std::ios::binary);
    out << "{ \"name\": " << lens::Json::quote(lens::script::utf8(zip.stem())) << ", \"error\": " << lens::Json::quote(error) << " }\n";
    out.close();
    return out.fail() ? kFailed : 0;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc == 3 && std::wcscmp(argv[1], L"--import") == 0) return import_files(argv[2]);
    if (argc == 3 && std::wcscmp(argv[1], L"--unpack") == 0) return unpack_mod(argv[2]);
    if (argc == 5 && std::wcscmp(argv[1], L"--pack") == 0) return pack_mod(argv[2], argv[3], argv[4]);
    if (argc == 4 && std::wcscmp(argv[1], L"--convert") == 0) {
        (void)CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        const lens::Converted result = lens::fbx_to_glb(argv[2], argv[3]);
        for (const std::string& p : result.pictures) std::fprintf(stderr, "picture not found or not readable: %s\n", p.c_str());
        if (!result.error.empty()) std::fprintf(stderr, "%s\n", result.error.c_str());
        return result.error.empty() ? 0 : kFailed;
    }
    if (argc != 2 && argc != 3) {
        std::fwprintf(stderr, L"usage: %ls <pid | process.exe> [class to open | --selftest]\n", argv[0]);
        return kBadUsage;
    }
    const DWORD pid = find_process(argv[1]);
    if (!pid) return fail(L"process not found", kProcessNotFound);

    UniqueHandle process(OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION | PROCESS_VM_OPERATION |
                                         PROCESS_VM_WRITE | PROCESS_VM_READ, FALSE, pid));
    if (!process) return fail(L"cannot open the process", GetLastError() == ERROR_ACCESS_DENIED ? kAccessDenied : kProcessNotFound);

    // LoadLibraryW's address is only valid in the target when both sides have the same bitness.
    USHORT target = 0, own = 0, native = 0;
    if (!IsWow64Process2(process.get(), &target, &native) || !IsWow64Process2(GetCurrentProcess(), &own, &native))
        return fail(L"cannot determine the process architecture");
    if (target != own) {
        std::fwprintf(stderr, L"architecture mismatch: use the %ls injector\n", target == IMAGE_FILE_MACHINE_I386 ? L"x86" : L"x64");
        return kWrongArchitecture;
    }

    std::vector<wchar_t> program(1 << 15);
    DWORD length = static_cast<DWORD>(program.size());
    const bool known = QueryFullProcessImageNameW(process.get(), 0, program.data(), &length);
    if (lens::anti_cheat::loaded(pid)) std::fwprintf(stderr, L"warning: the anti-cheat of this game is running; your account may be banned\n");
    else if (known && lens::anti_cheat::beside(program.data())) std::fwprintf(stderr, L"warning: this game has anti-cheat; turn it off and stay offline, or your account may be banned\n");

    wchar_t self[MAX_PATH];
    const DWORD n = GetModuleFileNameW(nullptr, self, MAX_PATH);
    if (n == 0 || n == MAX_PATH) return fail(L"cannot locate the injector");
    std::wstring dll(self, n);
    dll.resize(dll.find_last_of(L'\\') + 1);
    const std::wstring option_path = dll + L"ludolens-start.txt";
    DeleteFileW(option_path.c_str());
    dll += sizeof(void*) == 8 ? L"ludolens-agent-x64.dll" : L"ludolens-agent-x86.dll";
    if (GetFileAttributesW(dll.c_str()) == INVALID_FILE_ATTRIBUTES) return fail(L"agent DLL not found", kAgentMissing);
    if (lens::alive::check(pid)) {
        std::fwprintf(stderr, L"LudoLens is already running in pid %lu\n", pid);
        return kAlreadyInjected;
    }
    if (is_loaded(pid, dll)) {
        std::fwprintf(stderr, L"an earlier agent is still loaded in pid %lu; try again shortly or restart the game\n", pid);
        return kStillLoaded;
    }

    if (argc == 3) {  // the agent reads and deletes this file
        FILE* f = nullptr;
        if (_wfopen_s(&f, option_path.c_str(), L"w, ccs=UTF-8") != 0 || !f) return fail(L"cannot write the start option");
        std::fwprintf(f, L"%ls\n", argv[2]);
        std::fclose(f);
    }

    const SIZE_T bytes = (dll.size() + 1) * sizeof(wchar_t);
    void* remote = VirtualAllocEx(process.get(), nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!remote) return fail(L"remote allocation failed");
    if (!WriteProcessMemory(process.get(), remote, dll.c_str(), bytes, nullptr)) {
        VirtualFreeEx(process.get(), remote, 0, MEM_RELEASE);
        return fail(L"remote write failed");
    }
    const auto load = reinterpret_cast<LPTHREAD_START_ROUTINE>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW")));
    UniqueHandle thread(CreateRemoteThread(process.get(), nullptr, 0, load, remote, 0, nullptr));
    if (!thread) {
        VirtualFreeEx(process.get(), remote, 0, MEM_RELEASE);
        return fail(L"remote thread failed");
    }
    if (WaitForSingleObject(thread.get(), 10000) != WAIT_OBJECT_0) {
        // The remote thread may still read the path, so the buffer is deliberately left allocated.
        std::fwprintf(stderr, L"timed out waiting for the agent to load\n");
        return kTimedOut;
    }
    DWORD result = 0;
    GetExitCodeThread(thread.get(), &result);
    VirtualFreeEx(process.get(), remote, 0, MEM_RELEASE);
    if (!result) {
        std::fwprintf(stderr, L"the target failed to load the agent DLL\n");
        return kAgentRejected;
    }
    std::wprintf(L"agent loaded into pid %lu; switch to the game to see the panel\n", pid);
    return kInjected;
}
