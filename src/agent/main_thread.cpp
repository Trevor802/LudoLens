#include "agent/main_thread.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <deque>
#include <utility>

#include "agent/gamepad.h"
#include "agent/mouse.h"
#include "common/language.h"

namespace lens::main_thread {
namespace {

std::mutex g_mutex;
std::deque<std::function<void()>> g_jobs;
HHOOK g_hook = nullptr, g_window_hook = nullptr;
DWORD g_thread = 0;
HWND g_window = nullptr;
std::atomic<HWND> g_overlay{nullptr};
UINT g_message = 0;

bool where(POINT& at) {
    at = {};
    mouse::position(at);
    return true;
}

void run_cpp(std::function<void()>* job) {
    try {
        (*job)();
    } catch (...) {
        // IL2CPP reports some failures as C++ exceptions; they must not reach the message loop.
        OutputDebugStringW(L"LudoLens: job threw a C++ exception\n");
    }
}

// Reading a bad pointer should cost us one job, not the user's game.
void run_guarded(std::function<void()>* job) {
    __try {
        run_cpp(job);
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        OutputDebugStringW(L"LudoLens: job hit an access violation\n");
    }
}

bool g_busy = false;  // an invoked method may pump messages itself. Main thread only
std::atomic<bool> g_released{false};

void run_jobs() {
    for (;;) {
        std::function<void()> job;
        {
            std::lock_guard lock(g_mutex);
            if (g_jobs.empty()) break;
            job = std::move(g_jobs.front());
            g_jobs.pop_front();
        }
        run_guarded(&job);
    }
}

void drain() {
    if (g_busy) return;
    g_busy = true;
    run_jobs();
    g_busy = false;
}

std::atomic<bool> g_typing{false}, g_free_cursor{false}, g_click_mode{false};
std::atomic<int> g_held_back[kWheelDown + 1];
std::atomic<unsigned> g_steps[2];  // up and down
int g_turned = 0;  // since the last whole step; some wheels tell of less than one. Main thread only
// What the game knows of each key, from messages and from raw input. Main thread only.
struct Known {
    bool down = false;       // it saw the press, so it must see the release
    bool swallowed = false;  // it did not, so it must not
    LPARAM place = 0;        // of a key on the keyboard, as messages tell it; left and right Shift differ only in this
};
Known g_known[256], g_known_raw[256];

// Whether the game must not see this event.
bool swallow(int key, bool down, Known (&known)[256], LPARAM place = 0) {
    if (key <= 0 || key > 255) return g_free_cursor;
    Known& k = known[key];
    if (!down) {
        k.down = false;
        return std::exchange(k.swallowed, false);
    }
    const bool hide = g_free_cursor || g_held_back[key] > 0;
    // A key that is held repeats its press.
    if (!hide) k = {true, false, place & 0x01FF0000};
    else if (!k.down) k.swallowed = true;
    return hide;
}

// Whether our own window is in front, so that input is meant for the game or the overlay.
bool is_in_front(HWND front) {
    DWORD pid = 0;
    return front && GetWindowThreadProcessId(front, &pid) && pid == GetCurrentProcessId();
}

// Whether the game must not see this turn of the wheel. `count` is false if the same turn is told of in another way, too.
bool turn(int delta, bool count) {
    if (!delta) return g_free_cursor;
    if (count && is_in_front(GetForegroundWindow()) && !over_overlay()) {
        if ((delta > 0) != (g_turned > 0)) g_turned = 0;
        g_turned += delta;
        g_steps[delta < 0] += static_cast<unsigned>(std::abs(g_turned) / WHEEL_DELTA);
        g_turned %= WHEEL_DELTA;
    }
    return g_free_cursor || g_held_back[delta > 0 ? kWheelUp : kWheelDown] > 0;
}

// Whether the game has asked Windows for raw input of the mouse in place of messages like WM_MOUSEWHEEL.
bool only_raw_mouse() {
    RAWINPUTDEVICE devices[32];
    UINT count = 32;
    const UINT got = GetRegisteredRawInputDevices(devices, &count, sizeof(RAWINPUTDEVICE));
    if (got == static_cast<UINT>(-1)) return false;
    return std::any_of(devices, devices + got, [](const RAWINPUTDEVICE& d) { return d.usUsagePage == 1 && d.usUsage == 2 && (d.dwFlags & RIDEV_NOLEGACY) == RIDEV_NOLEGACY; });
}

bool is_held_back(const MSG& msg) {
    const auto side = [&] { return GET_XBUTTON_WPARAM(msg.wParam) == XBUTTON1 ? VK_XBUTTON1 : VK_XBUTTON2; };
    switch (msg.message) {
        case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: return swallow(VK_LBUTTON, true, g_known);
        case WM_LBUTTONUP: return swallow(VK_LBUTTON, false, g_known);
        case WM_RBUTTONDOWN: case WM_RBUTTONDBLCLK: return swallow(VK_RBUTTON, true, g_known);
        case WM_RBUTTONUP: return swallow(VK_RBUTTON, false, g_known);
        case WM_MBUTTONDOWN: case WM_MBUTTONDBLCLK: return swallow(VK_MBUTTON, true, g_known);
        case WM_MBUTTONUP: return swallow(VK_MBUTTON, false, g_known);
        case WM_XBUTTONDOWN: case WM_XBUTTONDBLCLK: return swallow(side(), true, g_known);
        case WM_XBUTTONUP: return swallow(side(), false, g_known);
        case WM_KEYDOWN: case WM_SYSKEYDOWN: return swallow(static_cast<int>(msg.wParam), true, g_known, msg.lParam);
        case WM_KEYUP: case WM_SYSKEYUP: return swallow(static_cast<int>(msg.wParam), false, g_known);
        case WM_MOUSEWHEEL: return turn(GET_WHEEL_DELTA_WPARAM(msg.wParam), true);
        case WM_MOUSEMOVE: case WM_MOUSEHWHEEL: case WM_CHAR: case WM_SYSCHAR: case WM_UNICHAR: return g_free_cursor;
        case WM_INPUT: break;
        default: return false;
    }
    RAWINPUT input;
    if (!mouse::raw_input(reinterpret_cast<HRAWINPUT>(msg.lParam), input)) return false;
    if (input.header.dwType == RIM_TYPEKEYBOARD) return swallow(input.data.keyboard.VKey, !(input.data.keyboard.Flags & RI_KEY_BREAK), g_known_raw);
    if (input.header.dwType != RIM_TYPEMOUSE) return false;
    constexpr int kKeys[] = {VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_XBUTTON1, VK_XBUTTON2};  // down and up of each, from the lowest bit
    bool hide = false, released = false;
    for (int i = 0; i < 5; ++i) {
        if (input.data.mouse.usButtonFlags & (1 << i * 2)) hide |= swallow(kKeys[i], true, g_known_raw);
        if (input.data.mouse.usButtonFlags & (2 << i * 2)) (swallow(kKeys[i], false, g_known_raw) ? hide : released) = true;
    }
    if (input.data.mouse.usButtonFlags & RI_MOUSE_WHEEL) hide |= turn(static_cast<SHORT>(input.data.mouse.usButtonData), only_raw_mouse());
    // What else such a record says is taken out when the game reads it.
    return g_free_cursor ? !released : hide;
}

// The user has taken mouse and keyboard while something was held down. Without this the game would go on with it, for
// example walk, until the user lets go. What it knows from raw input only has to wait for that.
void let_go() {
    if (!g_free_cursor) return;
    POINT at{};
    GetCursorPos(&at);
    ScreenToClient(g_window, &at);
    for (int key = 1; key < 256; ++key) {
        if (!g_known[key].down) continue;
        const auto button = [&](UINT message, WPARAM which = 0) { PostMessageW(g_window, message, which, MAKELPARAM(at.x, at.y)); };
        switch (key) {
            case VK_LBUTTON: button(WM_LBUTTONUP); break;
            case VK_RBUTTON: button(WM_RBUTTONUP); break;
            case VK_MBUTTON: button(WM_MBUTTONUP); break;
            case VK_XBUTTON1: button(WM_XBUTTONUP, MAKEWPARAM(0, XBUTTON1)); break;
            case VK_XBUTTON2: button(WM_XBUTTONUP, MAKEWPARAM(0, XBUTTON2)); break;
            default: PostMessageW(g_window, WM_KEYUP, key, static_cast<LPARAM>(0xC0000001) | g_known[key].place);
        }
    }
}

LRESULT CALLBACK hook_proc(int code, WPARAM wparam, LPARAM lparam) {
    if (code == HC_ACTION && wparam == PM_REMOVE) {
        auto& msg = *reinterpret_cast<MSG*>(lparam);
        if (msg.message == g_message) drain();
        else {
            const bool raw = msg.message == WM_INPUT, hide = is_held_back(msg);
            if (raw) mouse::hide_input(hide ? reinterpret_cast<HRAWINPUT>(msg.lParam) : nullptr);
            // Windows frees the data of raw input afterwards, but only if the message still is what it was; DefWindowProc
            // does not do it. Each takes one of the 10000 handles that a process may have, and once they are used up the
            // game gets no raw input any more. So such a message stays and merely goes to no window.
            if (hide && raw) msg.hwnd = nullptr;
            else if (hide) msg.message = WM_NULL;
        }
    }
    return CallNextHookEx(nullptr, code, wparam, lparam);
}

// Some games in a window that covers the screen minimise themselves when they lose the keyboard, such as Unity's unless
// they are set up otherwise. They must not when it is only a panel that has it now.
LRESULT CALLBACK window_proc(int code, WPARAM wparam, LPARAM lparam) {
    if (code == HCBT_MINMAX && reinterpret_cast<HWND>(wparam) == g_window) {
        const int how = LOWORD(lparam);
        const HWND front = GetForegroundWindow();
        if ((how == SW_SHOWMINIMIZED || how == SW_MINIMIZE || how == SW_SHOWMINNOACTIVE || how == SW_FORCEMINIMIZE) && front != g_window && is_in_front(front)) return 1;
    }
    return CallNextHookEx(nullptr, code, wparam, lparam);
}

BOOL CALLBACK find_window(HWND hwnd, LPARAM out) {
    DWORD pid = 0;
    const DWORD thread = GetWindowThreadProcessId(hwnd, &pid);
    wchar_t name[64];
    if (pid != GetCurrentProcessId() || !GetClassNameW(hwnd, name, 64)) return TRUE;
    if (wcscmp(name, L"UnityWndClass") != 0 && wcscmp(name, L"UnrealWindow") != 0) return TRUE;
    g_window = hwnd;
    *reinterpret_cast<DWORD*>(out) = thread;
    return FALSE;
}

}  // namespace

bool install(std::string& error) {
    EnumWindows(find_window, reinterpret_cast<LPARAM>(&g_thread));
    if (!g_thread) {
        error = tr("Cannot find the game window", "找不到游戏窗口");
        return false;
    }
    g_message = RegisterWindowMessageW(L"LudoLens.RunJobs");
    g_hook = SetWindowsHookExW(WH_GETMESSAGE, hook_proc, nullptr, g_thread);
    if (!g_hook) error = tr("Cannot hook the game's main thread", "无法接入游戏主线程");
    else g_window_hook = SetWindowsHookExW(WH_CBT, window_proc, nullptr, g_thread);  // does without if that fails
    return g_hook != nullptr;
}

void post(std::function<void()> job) {
    {
        std::lock_guard lock(g_mutex);
        g_jobs.push_back(std::move(job));
    }
    PostThreadMessageW(g_thread, g_message, 0, 0);
}

void hold(DWORD milliseconds) {
    const bool outer = std::exchange(g_busy, true);  // this may itself be a job
    for (const ULONGLONG end = GetTickCount64() + milliseconds; !g_released && GetTickCount64() < end; Sleep(1)) run_jobs();
    g_busy = outer;
}
void release() { g_released = true; }

HWND game_window() { return g_window; }
bool is_current() { return GetCurrentThreadId() == g_thread; }
void set_solid_overlay(HWND overlay) { g_overlay = overlay; }
void set_typing(bool typing) { g_typing = typing; }

bool cursor(Cursor& out) {
    RECT client{};
    POINT at{}, origin{};
    if (!GetClientRect(g_window, &client) || client.right <= 0 || client.bottom <= 0 || !ClientToScreen(g_window, &origin) || !where(at)) return false;
    out = {static_cast<int>(at.x - origin.x), static_cast<int>(at.y - origin.y), static_cast<int>(client.right), static_cast<int>(client.bottom)};
    return true;
}

bool over_overlay() {
    const HWND overlay = g_overlay;
    POINT at;
    return overlay && where(at) && GetAncestor(WindowFromPoint(at), GA_ROOT) == overlay;
}
void free_cursor(bool free) {
    if (!g_free_cursor.exchange(free) && free) post(let_go);
}
bool is_cursor_free() { return g_free_cursor; }
void set_click_mode(bool on) { g_click_mode = on; }
bool click_mode() { return g_click_mode; }

bool key_down(int key) {
    if (key <= 0 || key > 255 || !mouse::is_down(key)) return false;
    const HWND front = GetForegroundWindow();
    if (!is_in_front(front)) return false;
    const bool mouse = key <= VK_XBUTTON2 && key != VK_CANCEL;
    if (!mouse) return front == g_window || !g_typing;
    return !over_overlay();
}

unsigned wheel_steps(int key) { return key == kWheelUp || key == kWheelDown ? g_steps[key - kWheelUp].load() : 0; }

void hold_back(int key, bool on) {
    if (key <= 0 || key > kWheelDown) return;
    const int times = g_held_back[key] += on ? 1 : -1;
    gamepad::hide(key, times > 0);
}

bool abandon() {
    if (g_hook) UnhookWindowsHookEx(g_hook);
    if (g_window_hook) UnhookWindowsHookEx(g_window_hook);
    Sleep(250);
    return true;
}

bool gamepad_sticks(gamepad::Sticks& out) {
    if (!gamepad::sticks(out)) return false;
    if (!is_in_front(GetForegroundWindow())) out = {};
    return true;
}

bool uninstall(std::function<void()> last) {
    auto event = std::shared_ptr<void>(CreateEventW(nullptr, TRUE, FALSE, nullptr), CloseHandle);
    post([event, last = std::move(last)] {
        last();
        UnhookWindowsHookEx(g_hook);
        if (g_window_hook) UnhookWindowsHookEx(g_window_hook);
        SetEvent(event.get());
    });
    if (WaitForSingleObject(event.get(), 5000) != WAIT_OBJECT_0) return false;
    gamepad::uninstall();
    Sleep(250);  // let the hook procedure return out of our code before it is unmapped
    return true;
}

}  // namespace lens::main_thread
