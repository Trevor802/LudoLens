#include "launcher/start.h"

#include <objbase.h>
#include <shellapi.h>
#include <tlhelp32.h>

#include <set>

#include "common/inject_result.h"

namespace launcher {
namespace {

constexpr ULONGLONG kPatience = 10 * 60'000;  // for the process: a store may have an update to load first
constexpr ULONGLONG kSettled = 30'000;        // a process without a window for so long is still the game

// The game's processes that are not in `known`. The path is only asked for if the name fits, so this is quick.
DWORD find_new(const std::filesystem::path& exe, std::set<DWORD>& known) {
    const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    const std::wstring name = exe.filename().wstring();
    DWORD found = 0;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL ok = Process32FirstW(snap, &entry); ok && !found; ok = Process32NextW(snap, &entry)) {
        if (_wcsicmp(entry.szExeFile, name.c_str()) != 0 || known.contains(entry.th32ProcessID)) continue;
        const std::wstring path = path_of(entry.th32ProcessID);
        if (path.empty() || same_file(path, exe)) found = entry.th32ProcessID;
        known.insert(entry.th32ProcessID);
    }
    CloseHandle(snap);
    return found;
}

}  // namespace

Start::Start(Game game, Inject inject) : game_(std::move(game)), inject_(std::move(inject)), worker_([this] { run(); }) {}

Start::~Start() {
    stop_ = true;
    worker_.join();
}

void Start::run() {
    std::set<DWORD> known;
    while (find_new(game_.exe, known)) {}  // those that run already
    (void)CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const std::wstring folder = game_.exe.parent_path().wstring();
    const bool address = game_.source == Game::Source::Steam || game_.source == Game::Source::Epic;
    const auto opened = reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", game_.start.c_str(), nullptr, address ? nullptr : folder.c_str(), SW_SHOWNORMAL));
    CoUninitialize();
    if (opened <= 32) {
        state_ = State::NotStarted;
        return;
    }
    const ULONGLONG begin = GetTickCount64();
    HANDLE process = nullptr;
    ULONGLONG injected = 0;
    // Short pauses only while there is no process: every millisecond counts then.
    for (; !stop_; Sleep(process ? 100 : 5)) {
        if (const DWORD pid = find_new(game_.exe, known)) {
            const int result = inject_(pid, game_.x86);
            if (result != kInjected && result != kAlreadyInjected && result != kProcessNotFound) {
                // It may only have ended meanwhile, to be started again by its store.
                const HANDLE failed = OpenProcess(SYNCHRONIZE, FALSE, pid);
                const bool alive = failed && WaitForSingleObject(failed, 1000) == WAIT_TIMEOUT;
                if (failed) CloseHandle(failed);
                if (alive || result == kAccessDenied || result == kAgentMissing) {
                    pid_ = pid;
                    result_ = result;
                    state_ = State::Failed;
                    break;
                }
            } else if (const HANDLE opened_process = OpenProcess(SYNCHRONIZE, FALSE, pid)) {
                if (process) CloseHandle(process);
                process = opened_process;
                injected = GetTickCount64();
                pid_ = pid;
                state_ = State::Injected;
            }
        }
        if (process && WaitForSingleObject(process, 0) == WAIT_OBJECT_0) {
            CloseHandle(process);
            process = nullptr;
            pid_ = 0;
            state_ = State::Waiting;
        }
        if (process && (has_window(pid_) || GetTickCount64() - injected > kSettled)) {
            state_ = State::Ready;
            break;
        }
        // One that ended gets less time than one that has not come yet.
        if (!process && GetTickCount64() - (injected ? injected : begin) > (injected ? kSettled : kPatience)) {
            state_ = State::NoGame;
            break;
        }
    }
    if (process) CloseHandle(process);
}

}  // namespace launcher
