#include "agent/mouse.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>

#include "agent/gamepad.h"
#include "hook/hook.h"

namespace lens::mouse {
namespace {

decltype(&::ClipCursor) g_clip = nullptr;
decltype(&::SetCursorPos) g_set = nullptr;
decltype(&::GetCursorPos) g_get = nullptr;
#ifdef _WIN64
// In newer versions of Windows, GetCursorPos is too short to be replaced. All that it does is call this, with 1.
BOOL(WINAPI* g_nt_get)(POINT*, UINT_PTR) = nullptr;
#endif
decltype(&::GetRawInputData) g_data = nullptr;
decltype(&::GetRawInputBuffer) g_buffer = nullptr;
decltype(&::GetAsyncKeyState) g_async = nullptr;
decltype(&::GetKeyState) g_key = nullptr;
decltype(&::GetKeyboardState) g_keyboard = nullptr;

std::unique_ptr<hook::Replacement> g_replaced[8];
std::atomic<DWORD> g_ours{0};
std::atomic<bool> g_free{false}, g_locked{false};
std::atomic<HRAWINPUT> g_hidden{nullptr};
std::mutex g_mutex;    // for the rest
bool g_pinned = false;  // the game wants the cursor to stay in g_wanted, which is as small as a pixel
RECT g_wanted{};
POINT g_place{};  // where the game believes the cursor to be
bool g_moved = false;  // it has put the cursor there since it lost it

bool is_tiny(const RECT& r) { return r.right - r.left <= 2 && r.bottom - r.top <= 2; }
bool is_ours() { return GetCurrentThreadId() == g_ours; }
BOOL real_get(POINT* at) {
#ifdef _WIN64
    if (const auto nt = g_nt_get) return nt(at, 1);
#endif
    return g_get ? g_get(at) : ::GetCursorPos(at);
}
BOOL real_set(int x, int y) { return g_set ? g_set(x, y) : ::SetCursorPos(x, y); }
BOOL real_clip(const RECT* r) { return g_clip ? g_clip(r) : ::ClipCursor(r); }

BOOL WINAPI clip_cursor(const RECT* wanted) {
    if (is_ours()) return real_clip(wanted);
    std::lock_guard lock(g_mutex);
    g_pinned = wanted && is_tiny(*wanted);
    if (g_pinned) g_wanted = *wanted;
    return g_free && g_pinned ? TRUE : real_clip(wanted);
}

BOOL WINAPI set_cursor_pos(int x, int y) {
    if (is_ours() || !g_free) return real_set(x, y);
    std::lock_guard lock(g_mutex);
    g_place = {x, y};
    g_moved = true;
    return TRUE;
}

BOOL WINAPI get_cursor_pos(POINT* at) {
    if (is_ours() || !g_free || !at) return real_get(at);
    std::lock_guard lock(g_mutex);
    *at = g_place;
    return TRUE;
}

#ifdef _WIN64
BOOL WINAPI nt_get_cursor_pos(POINT* at, UINT_PTR kind) {
    if (is_ours() || !g_free || !at) return g_nt_get(at, kind);
    std::lock_guard lock(g_mutex);
    *at = g_place;
    return TRUE;
}
#endif

SHORT WINAPI get_async_key_state(int key) { return is_ours() || !g_free ? g_async(key) : 0; }
// The lowest bit tells whether a key like Caps Lock is on.
SHORT WINAPI get_key_state(int key) { return is_ours() || !g_free ? g_key(key) : static_cast<SHORT>(g_key(key) & 1); }

BOOL WINAPI get_keyboard_state(BYTE* keys) {
    const BOOL ok = g_keyboard(keys);
    if (ok && keys && g_free && !is_ours())
        for (int i = 0; i < 256; ++i) keys[i] &= 1;
    return ok;
}

// Takes from a record what the game must not know. Releases stay, for what was pressed before.
void silence(RAWMOUSE& m) {
    m.usFlags &= ~(MOUSE_MOVE_ABSOLUTE | MOUSE_VIRTUAL_DESKTOP);
    m.lLastX = m.lLastY = 0;
    if (m.usButtonFlags & (RI_MOUSE_WHEEL | RI_MOUSE_HWHEEL)) m.usButtonData = 0;
    m.usButtonFlags &= RI_MOUSE_LEFT_BUTTON_UP | RI_MOUSE_RIGHT_BUTTON_UP | RI_MOUSE_MIDDLE_BUTTON_UP | RI_MOUSE_BUTTON_4_UP | RI_MOUSE_BUTTON_5_UP;
}
void silence(RAWKEYBOARD& k) {
    k.Flags |= RI_KEY_BREAK;
    if (k.Message == WM_KEYDOWN) k.Message = WM_KEYUP;
    if (k.Message == WM_SYSKEYDOWN) k.Message = WM_SYSKEYUP;
}

UINT WINAPI get_raw_input_data(HRAWINPUT input, UINT command, void* data, UINT* size, UINT header) {
    const UINT result = g_data(input, command, data, size, header);
    if (is_ours() || (!g_free && input != g_hidden) || command != RID_INPUT || !data || result == static_cast<UINT>(-1)) return result;
    auto& raw = *static_cast<RAWINPUT*>(data);
    if (raw.header.dwType == RIM_TYPEMOUSE && result >= sizeof(RAWINPUTHEADER) + sizeof(RAWMOUSE)) silence(raw.data.mouse);
    if (raw.header.dwType == RIM_TYPEKEYBOARD && result >= sizeof(RAWINPUTHEADER) + sizeof(RAWKEYBOARD)) silence(raw.data.keyboard);
    return result;
}

UINT WINAPI get_raw_input_buffer(RAWINPUT* data, UINT* size, UINT header) {
    const UINT count = g_buffer(data, size, header);
    if (is_ours() || !g_free || !data || count == static_cast<UINT>(-1)) return count;
    // A 32-bit game on a 64-bit Windows gets the records in the 64-bit form, whose header is larger by 8.
    static const std::size_t start = [] {
        BOOL wow = FALSE;
        IsWow64Process(GetCurrentProcess(), &wow);
        return sizeof(void*) == 8 || wow ? std::size_t{24} : sizeof(RAWINPUTHEADER);
    }();
    auto* at = reinterpret_cast<std::uint8_t*>(data);
    for (UINT i = 0; i < count; ++i) {
        const auto& h = *reinterpret_cast<const RAWINPUTHEADER*>(at);
        if (h.dwType == RIM_TYPEMOUSE) silence(*reinterpret_cast<RAWMOUSE*>(at + start));
        if (h.dwType == RIM_TYPEKEYBOARD) silence(*reinterpret_cast<RAWKEYBOARD*>(at + start));
        const std::size_t align = start == 24 ? 8 : 4;
        at += (h.dwSize + align - 1) & ~(align - 1);
    }
    return count;
}

template <class F> void replace(int index, const char* name, F* replacement, F*& original, const wchar_t* module = L"user32.dll") {
    const HMODULE user = GetModuleHandleW(module);
    void* target = user ? reinterpret_cast<void*>(GetProcAddress(user, name)) : nullptr;
    if (target) g_replaced[index] = hook::Replacement::install(target, reinterpret_cast<void*>(replacement), reinterpret_cast<void**>(&original));
}

}  // namespace

void install() {
    g_ours = GetCurrentThreadId();
    RECT now;
    if (GetClipCursor(&now) && is_tiny(now)) g_pinned = true, g_wanted = now;
    hook::startup();
    replace(0, "ClipCursor", &clip_cursor, g_clip);
    replace(1, "SetCursorPos", &set_cursor_pos, g_set);
    replace(2, "GetCursorPos", &get_cursor_pos, g_get);
#ifdef _WIN64
    if (!g_replaced[2]) replace(2, "NtUserGetCursorPos", &nt_get_cursor_pos, g_nt_get, L"win32u.dll");
#endif
    replace(3, "GetRawInputData", &get_raw_input_data, g_data);
    replace(4, "GetRawInputBuffer", &get_raw_input_buffer, g_buffer);
    replace(5, "GetAsyncKeyState", &get_async_key_state, g_async);
    replace(6, "GetKeyState", &get_key_state, g_key);
    replace(7, "GetKeyboardState", &get_keyboard_state, g_keyboard);
}

void uninstall() {
    set_free(false, false);
    for (auto& r : g_replaced) r.reset();
    Sleep(50);  // calls that are under way still use the originals
#ifdef _WIN64
    g_nt_get = nullptr;
#endif
    g_clip = nullptr, g_set = nullptr, g_get = nullptr, g_data = nullptr, g_async = nullptr;
    hook::shutdown();
}

void set_free(bool free, bool restore) {
    std::lock_guard lock(g_mutex);
    if (g_free == free) return;
    if (free) {
        real_get(&g_place);
        g_moved = false;
        if (g_pinned) real_clip(nullptr);
        g_free = true;
        return;
    }
    g_free = false;
    // In a menu the cursor stays where the user has it.
    if (!restore || !(g_pinned || g_locked || (g_moved && is_hidden()))) return;
    real_set(g_place.x, g_place.y);
    if (g_pinned) real_clip(&g_wanted);
}

void tell_locked(bool locked) { g_locked = locked; }

bool is_withheld() {
    std::lock_guard lock(g_mutex);
    return g_free && (g_pinned || g_locked);
}

bool is_hidden() {
    CURSORINFO info{sizeof(info)};
    return GetCursorInfo(&info) && (!(info.flags & CURSOR_SHOWING) || !info.hCursor);
}

void position(POINT& at) { real_get(&at); }

short key_state(int key) {
    if (gamepad::is_key(key)) return gamepad::is_down(key) ? static_cast<short>(0x8000) : short{0};
    const auto real = g_async;
    return real ? real(key) : ::GetAsyncKeyState(key);
}
bool is_down(int key) { return key_state(key) < 0; }

bool raw_input(HRAWINPUT input, RAWINPUT& out) {
    const auto real = g_data;
    UINT size = sizeof(out);
    return (real ? real : &::GetRawInputData)(input, RID_INPUT, &out, &size, sizeof(RAWINPUTHEADER)) != static_cast<UINT>(-1);
}

void hide_input(HRAWINPUT input) { g_hidden = input; }

}  // namespace lens::mouse
