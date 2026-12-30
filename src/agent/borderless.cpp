#include "agent/borderless.h"

#include <d3d11.h>
#include <shellapi.h>
#include <wrl/client.h>

#include <atomic>
#include <mutex>

#include "agent/main_thread.h"

namespace lens {
namespace {

using Microsoft::WRL::ComPtr;

using Present = HRESULT(WINAPI*)(IDXGISwapChain*, UINT, UINT);
using SetFullscreen = HRESULT(WINAPI*)(IDXGISwapChain*, BOOL, IDXGIOutput*);
using GetFullscreen = HRESULT(WINAPI*)(IDXGISwapChain*, BOOL*, IDXGIOutput**);

// Places in the table of IDXGISwapChain. All swap chains share one table, so its entries are replaced, not code.
constexpr int kPresent = 8, kSetFullscreen = 10, kGetFullscreen = 11;

void** g_table = nullptr;
Present g_present = nullptr;
SetFullscreen g_set = nullptr;
GetFullscreen g_get = nullptr;

std::atomic<IDXGISwapChain*> g_chain{nullptr};  // the game's; not owned
std::atomic<ULONGLONG> g_drawn{0};              // when it was last shown, so that it still exists
std::atomic<UINT> g_width{0}, g_height{0};      // of its picture
std::atomic<bool> g_flips{false};               // the newer kind, whose buffers depend on the mode
std::atomic<bool> g_wanted{false};              // whether the game believes to be in exclusive fullscreen
// From a change of the mode until the game draws again. Its first picture may be refused, because the buffers have to
// be made anew. Unreal takes that for the loss of fullscreen and switches it off along with making them.
std::atomic<bool> g_settling{false};
std::atomic<int> g_inside{0};                   // calls running in the functions below
std::atomic<bool> g_removed{true};

std::mutex g_resolution;

// Holds the thread that draws while the main thread changes the mode: the drawing context is not made for two.
std::atomic<bool> g_park{false};
HANDLE g_parked = nullptr, g_resume = nullptr;

struct Inside {
    Inside() { ++g_inside; }
    ~Inside() { --g_inside; }
};

bool is_game(IDXGISwapChain* chain) {
    DXGI_SWAP_CHAIN_DESC desc{};
    if (FAILED(chain->GetDesc(&desc)) || !desc.OutputWindow || desc.OutputWindow != main_thread::game_window()) return false;
    g_chain = chain;
    g_width = desc.BufferDesc.Width;
    g_height = desc.BufferDesc.Height;
    g_flips = desc.SwapEffect >= DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    g_drawn = GetTickCount64();
    return true;
}

bool is_exclusive(IDXGISwapChain* chain) {
    BOOL full = FALSE;
    return SUCCEEDED(g_get(chain, &full, nullptr)) && full;
}

MONITORINFOEXW monitor_of(HWND window) {
    MONITORINFOEXW monitor{};
    monitor.cbSize = sizeof(monitor);
    GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor);
    return monitor;
}

void cover_screen(HWND window) {
    const MONITORINFOEXW monitor = monitor_of(window);
    if (!*monitor.szDevice) return;
    const RECT& to = monitor.rcMonitor;
    const LONG_PTR style = GetWindowLongPtrW(window, GWL_STYLE);
    if (style & (WS_CAPTION | WS_THICKFRAME)) SetWindowLongPtrW(window, GWL_STYLE, (style & ~static_cast<LONG_PTR>(WS_CAPTION | WS_THICKFRAME)) | WS_POPUP);
    const UINT elsewhere = GetWindowThreadProcessId(window, nullptr) == GetCurrentThreadId() ? 0 : SWP_ASYNCWINDOWPOS;
    SetWindowPos(window, HWND_NOTOPMOST, to.left, to.top, to.right - to.left, to.bottom - to.top, SWP_NOACTIVATE | SWP_FRAMECHANGED | elsewhere);
}

// Exclusive fullscreen also gives the screen the game's resolution. Without that, the picture would not fill the
// window or the mouse would be off. Other programs get the usual resolution back.
void match_resolution(bool match) {
    static wchar_t screen[CCHDEVICENAME] = {};  // the one whose resolution was changed
    static SIZE refused{};
    // Never waits: whoever holds this may be sending messages to the windows of the other thread.
    const std::unique_lock lock(g_resolution, std::try_to_lock);
    if (!lock) return;
    const HWND window = main_thread::game_window();
    if (!match) {
        if (*screen) g_settling = true;
        if (*screen) ChangeDisplaySettingsExW(screen, nullptr, nullptr, 0, nullptr);
        *screen = 0;
        refused = {};
        return;
    }
    const MONITORINFOEXW monitor = monitor_of(window);
    const SIZE have{monitor.rcMonitor.right - monitor.rcMonitor.left, monitor.rcMonitor.bottom - monitor.rcMonitor.top};
    const SIZE want{static_cast<LONG>(g_width), static_cast<LONG>(g_height)};
    const auto same = [](SIZE a, SIZE b) { return a.cx == b.cx && a.cy == b.cy; };
    if (!*monitor.szDevice || !want.cx || same(have, want) || same(refused, want)) return;
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    mode.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT;
    mode.dmPelsWidth = want.cx;
    mode.dmPelsHeight = want.cy;
    g_settling = true;
    // CDS_FULLSCREEN: Windows undoes it when the game ends.
    if (ChangeDisplaySettingsExW(monitor.szDevice, &mode, nullptr, CDS_FULLSCREEN, nullptr) == DISP_CHANGE_SUCCESSFUL) wcscpy_s(screen, monitor.szDevice);
    else refused = want;  // for example a window of any size, or a picture larger than the screen
    cover_screen(window);
}

// Changing the mode takes the window through other sizes before it is back at the same one. A game that hears of
// them may give up fullscreen by itself, so it is told only if the size is different in the end.
class QuietWindow {
public:
    explicit QuietWindow(HWND window) : window_(window) {
        GetClientRect(window, &before_);
        original_ = reinterpret_cast<WNDPROC>(set(reinterpret_cast<LONG_PTR>(&proc)));
    }
    ~QuietWindow() {
        if (!original_) return;
        set(reinterpret_cast<LONG_PTR>(original_));
        original_ = nullptr;
        RECT now{};
        GetClientRect(window_, &now);
        if (!EqualRect(&now, &before_)) SendMessageW(window_, WM_SIZE, SIZE_RESTORED, MAKELPARAM(now.right, now.bottom));
    }
    QuietWindow(const QuietWindow&) = delete;

private:
    LONG_PTR set(LONG_PTR proc) {
        return IsWindowUnicode(window_) ? SetWindowLongPtrW(window_, GWLP_WNDPROC, proc) : SetWindowLongPtrA(window_, GWLP_WNDPROC, proc);
    }
    static LRESULT CALLBACK proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
        const bool unicode = IsWindowUnicode(window) != FALSE;
        switch (message) {
            case WM_SIZE: case WM_MOVE: case WM_WINDOWPOSCHANGING: case WM_WINDOWPOSCHANGED: case WM_GETMINMAXINFO: case WM_DISPLAYCHANGE:
                return unicode ? DefWindowProcW(window, message, wparam, lparam) : DefWindowProcA(window, message, wparam, lparam);
        }
        if (!original_) return unicode ? DefWindowProcW(window, message, wparam, lparam) : DefWindowProcA(window, message, wparam, lparam);
        return unicode ? CallWindowProcW(original_, window, message, wparam, lparam) : CallWindowProcA(original_, window, message, wparam, lparam);
    }

    static inline WNDPROC original_ = nullptr;  // one at a time, on the main thread
    HWND window_;
    RECT before_{};
};

HRESULT WINAPI on_present(IDXGISwapChain* chain, UINT interval, UINT flags) {
    const Inside inside;
    const bool game = is_game(chain);
    if (game && g_park && !main_thread::is_current()) {
        SetEvent(g_parked);
        WaitForSingleObject(g_resume, 3000);
    }
    const HRESULT result = g_present(chain, interval, flags);
    if (game && SUCCEEDED(result) && !g_park) g_settling = false;
    return result;
}

// Unreal also leaves fullscreen when it loses the keyboard. It did not lose it to another program.
bool panel_in_front() {
    const HWND front = GetForegroundWindow();
    DWORD process = 0;
    if (front) GetWindowThreadProcessId(front, &process);
    return process == GetCurrentProcessId() && front != main_thread::game_window();
}

HRESULT WINAPI on_set_fullscreen(IDXGISwapChain* chain, BOOL full, IDXGIOutput* output) {
    const Inside inside;
    if (!is_game(chain)) return g_set(chain, full, output);
    if (!full && g_wanted && (g_settling || panel_in_front())) return S_OK;
    g_wanted = full != FALSE;
    if (!full) return g_set(chain, FALSE, nullptr);
    if (is_exclusive(chain)) g_set(chain, FALSE, nullptr);
    if (main_thread::is_current()) match_resolution(true);  // otherwise update() does it
    cover_screen(main_thread::game_window());
    return S_OK;
}

// Games look here every frame, and minimise themselves or start over if the answer is not what they asked for.
HRESULT WINAPI on_get_fullscreen(IDXGISwapChain* chain, BOOL* full, IDXGIOutput** output) {
    const Inside inside;
    const HRESULT result = g_get(chain, full, output);
    if (SUCCEEDED(result) && g_wanted && is_game(chain)) {
        if (full) *full = TRUE;
        if (output && !*output) chain->GetContainingOutput(output);
    }
    return result;
}

bool replace(int index, void* with) {
    DWORD before;
    if (!VirtualProtect(g_table + index, sizeof(void*), PAGE_READWRITE, &before)) return false;
    InterlockedExchangePointer(g_table + index, with);
    VirtualProtect(g_table + index, sizeof(void*), before, &before);
    return true;
}

// On the main thread, which made the window and handles its messages.
void change(bool exclusive) {
    ResetEvent(g_parked);
    ResetEvent(g_resume);
    g_park = true;
    WaitForSingleObject(g_parked, 150);  // it does not come if there is nothing to draw, and then it is not in the way
    const bool exists = WaitForSingleObject(g_parked, 0) == WAIT_OBJECT_0 || GetTickCount64() - g_drawn < 1000;
    if (IDXGISwapChain* chain = g_chain; chain && exists && is_exclusive(chain) != exclusive) {
        const QuietWindow quiet(main_thread::game_window());
        g_settling = true;
        if (exclusive) {
            g_set(chain, TRUE, nullptr);
        } else {
            g_wanted = true;
            g_set(chain, FALSE, nullptr);
            // At once: a game that sees its window change size with the screen gives up fullscreen by itself.
            match_resolution(true);
            cover_screen(main_thread::game_window());
        }
    }
    g_park = false;
    SetEvent(g_resume);
}

// The game goes back to exclusive fullscreen as it does when the user returns to it. Switching for it is not safe
// with the newer kind of swap chain: the game has to make its buffers anew and leaves fullscreen for that.
void refocus_game() {
    const HWND game = main_thread::game_window();
    if (GetForegroundWindow() != game) return;  // then it happens when the user returns
    const HWND other = CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", L"", WS_POPUP | WS_VISIBLE, 0, 0, 1, 1, nullptr, nullptr, nullptr, nullptr);
    if (!other) return;
    SetForegroundWindow(other);
    for (const ULONGLONG until = GetTickCount64() + 300; GetTickCount64() < until; Sleep(10)) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
    }
    SetForegroundWindow(game);
    DestroyWindow(other);
}

}  // namespace

bool Borderless::removed() { return g_removed; }

bool Borderless::patch() {
    // A swap chain of our own leads to the table.
    const HWND window = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 8, 8, nullptr, nullptr, nullptr, nullptr);
    DXGI_SWAP_CHAIN_DESC desc{};
    desc.BufferDesc.Width = desc.BufferDesc.Height = 8;
    desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 1;
    desc.OutputWindow = window;
    desc.Windowed = TRUE;
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory> factory;
    ComPtr<IDXGISwapChain> chain;
    if (window && SUCCEEDED(device_->QueryInterface(IID_PPV_ARGS(&dxgi))) && SUCCEEDED(dxgi->GetAdapter(&adapter)) &&
        SUCCEEDED(adapter->GetParent(IID_PPV_ARGS(&factory))) && SUCCEEDED(factory->CreateSwapChain(device_, &desc, &chain)))
        g_table = *reinterpret_cast<void***>(chain.Get());
    chain.Reset();
    if (window) DestroyWindow(window);
    if (!g_table) return false;
    if (!g_parked) g_parked = CreateEventW(nullptr, TRUE, FALSE, nullptr), g_resume = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_present = reinterpret_cast<Present>(g_table[kPresent]);
    g_set = reinterpret_cast<SetFullscreen>(g_table[kSetFullscreen]);
    g_get = reinterpret_cast<GetFullscreen>(g_table[kGetFullscreen]);
    g_removed = false;
    return replace(kSetFullscreen, reinterpret_cast<void*>(&on_set_fullscreen)) && replace(kGetFullscreen, reinterpret_cast<void*>(&on_get_fullscreen)) &&
           replace(kPresent, reinterpret_cast<void*>(&on_present));
}

void Borderless::update() {
    const ULONGLONG now = GetTickCount64();
    if (now < next_) return;
    next_ = now + 250;
    DWORD process = 0;
    const HWND front = GetForegroundWindow();
    if (front) GetWindowThreadProcessId(front, &process), in_front_ = process == GetCurrentProcessId();
    if (patched_) match_resolution(g_wanted && in_front_ && !IsIconic(main_thread::game_window()));
    QUERY_USER_NOTIFICATION_STATE state{};
    if (front != main_thread::game_window() || FAILED(SHQueryUserNotificationState(&state)) || state != QUNS_RUNNING_D3D_FULL_SCREEN) return;
    if (!tried_) {
        tried_ = true;
        patched_ = patch();
    } else if (patched_ && g_chain) {  // seen by now, as the game keeps drawing
        main_thread::post([] { change(false); });
        next_ = now + 1500;
    }
}

Borderless::~Borderless() {
    if (g_removed) return;
    const bool wanted = g_wanted;
    match_resolution(false);
    if (wanted && !g_flips) {  // before the game can see that it is not in fullscreen, as it would minimise itself
        Async<bool> job;
        job.start([] {
            change(true);
            return true;
        });
        bool done = false;
        for (int i = 0; i < 300 && !job.take(done); ++i) Sleep(10);
    }
    const auto put_back = [](int index, void* ours, void* original) { return g_table[index] == ours ? replace(index, original) : g_table[index] == original; };
    bool clean = put_back(kPresent, reinterpret_cast<void*>(&on_present), reinterpret_cast<void*>(g_present));
    clean &= put_back(kSetFullscreen, reinterpret_cast<void*>(&on_set_fullscreen), reinterpret_cast<void*>(g_set));
    clean &= put_back(kGetFullscreen, reinterpret_cast<void*>(&on_get_fullscreen), reinterpret_cast<void*>(g_get));
    g_wanted = false;
    for (int i = 0; i < 200 && g_inside; ++i) Sleep(10);
    Sleep(100);  // between reading the table and entering, and between leaving and returning
    g_removed = clean && !g_inside;
    if (wanted && g_flips) refocus_game();
}

}  // namespace lens
