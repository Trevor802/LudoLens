#include "agent/gamepad.h"

#include <xinput.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <memory>
#include <mutex>
#include <utility>

#include "hook/hook.h"

namespace lens::gamepad {
namespace {

using GetState = DWORD(WINAPI*)(DWORD user, XINPUT_STATE* state);

constexpr std::uint32_t bit(int key) { return 1u << (key - VK_GAMEPAD_A); }
constexpr std::pair<WORD, int> kButtons[] = {
    {XINPUT_GAMEPAD_A, VK_GAMEPAD_A}, {XINPUT_GAMEPAD_B, VK_GAMEPAD_B}, {XINPUT_GAMEPAD_X, VK_GAMEPAD_X}, {XINPUT_GAMEPAD_Y, VK_GAMEPAD_Y},
    {XINPUT_GAMEPAD_LEFT_SHOULDER, VK_GAMEPAD_LEFT_SHOULDER}, {XINPUT_GAMEPAD_RIGHT_SHOULDER, VK_GAMEPAD_RIGHT_SHOULDER},
    {XINPUT_GAMEPAD_DPAD_UP, VK_GAMEPAD_DPAD_UP}, {XINPUT_GAMEPAD_DPAD_DOWN, VK_GAMEPAD_DPAD_DOWN},
    {XINPUT_GAMEPAD_DPAD_LEFT, VK_GAMEPAD_DPAD_LEFT}, {XINPUT_GAMEPAD_DPAD_RIGHT, VK_GAMEPAD_DPAD_RIGHT},
    {XINPUT_GAMEPAD_START, VK_GAMEPAD_MENU}, {XINPUT_GAMEPAD_BACK, VK_GAMEPAD_VIEW},
    {XINPUT_GAMEPAD_LEFT_THUMB, VK_GAMEPAD_LEFT_THUMBSTICK_BUTTON}, {XINPUT_GAMEPAD_RIGHT_THUMB, VK_GAMEPAD_RIGHT_THUMBSTICK_BUTTON}};

std::atomic<std::uint32_t> g_hidden{0};

// ---- what the game is told ----
struct Place { const wchar_t* module; const char* name; };
// Each of these is a library of its own. The one without a name also tells of the button in the middle.
const char* const kUnnamed = MAKEINTRESOURCEA(100);
const Place kPlaces[] = {{L"xinput1_4.dll", "XInputGetState"}, {L"xinput1_4.dll", kUnnamed}, {L"xinput1_3.dll", "XInputGetState"}, {L"xinput1_3.dll", kUnnamed},
                         {L"xinput9_1_0.dll", "XInputGetState"}, {L"xinput1_2.dll", "XInputGetState"}, {L"xinput1_1.dll", "XInputGetState"}};
constexpr int kCount = static_cast<int>(std::size(kPlaces));
GetState g_original[kCount]{};
thread_local bool t_ours = false;

void take_out(XINPUT_GAMEPAD& pad, std::uint32_t hidden) {
    for (const auto& [button, key] : kButtons)
        if (hidden & bit(key)) pad.wButtons &= ~button;
    if (hidden & bit(VK_GAMEPAD_LEFT_TRIGGER)) pad.bLeftTrigger = 0;
    if (hidden & bit(VK_GAMEPAD_RIGHT_TRIGGER)) pad.bRightTrigger = 0;
    const auto axis = [&](SHORT& value, int more, int less) {
        if (value > 0 ? hidden & bit(more) : hidden & bit(less)) value = 0;
    };
    axis(pad.sThumbLX, VK_GAMEPAD_LEFT_THUMBSTICK_RIGHT, VK_GAMEPAD_LEFT_THUMBSTICK_LEFT);
    axis(pad.sThumbLY, VK_GAMEPAD_LEFT_THUMBSTICK_UP, VK_GAMEPAD_LEFT_THUMBSTICK_DOWN);
    axis(pad.sThumbRX, VK_GAMEPAD_RIGHT_THUMBSTICK_RIGHT, VK_GAMEPAD_RIGHT_THUMBSTICK_LEFT);
    axis(pad.sThumbRY, VK_GAMEPAD_RIGHT_THUMBSTICK_UP, VK_GAMEPAD_RIGHT_THUMBSTICK_DOWN);
}

template <int I> DWORD WINAPI get_state(DWORD user, XINPUT_STATE* state) {
    const DWORD result = g_original[I](user, state);
    if (const std::uint32_t hidden = g_hidden; hidden && !t_ours && result == ERROR_SUCCESS && state) take_out(state->Gamepad, hidden);
    return result;
}
template <int... I> constexpr auto replacements(std::integer_sequence<int, I...>) { return std::array<GetState, sizeof...(I)>{&get_state<I>...}; }
constexpr auto kReplacements = replacements(std::make_integer_sequence<int, kCount>{});

std::mutex g_mutex;  // for the rest
std::unique_ptr<hook::Replacement> g_replaced[kCount];
bool g_started = false, g_failed[kCount]{};

// Only once a script wants to keep something from the game. The game may load its library later, so this is repeated.
void replace() {
    for (int i = 0; i < kCount; ++i) {
        if (g_replaced[i] || g_failed[i]) continue;
        const HMODULE module = GetModuleHandleW(kPlaces[i].module);
        void* const target = module ? reinterpret_cast<void*>(GetProcAddress(module, kPlaces[i].name)) : nullptr;
        if (!target) continue;
        if (!std::exchange(g_started, true)) hook::startup();
        g_replaced[i] = hook::Replacement::install(target, reinterpret_cast<void*>(kReplacements[i]), reinterpret_cast<void**>(&g_original[i]));
        g_failed[i] = !g_replaced[i];
    }
}

// ---- what scripts are told ----
struct Pad {
    bool there = false;
    ULONGLONG next = 0;  // when to look again whether there is one, as that takes long
    XINPUT_GAMEPAD state{};
    std::uint32_t down = 0;
};
Pad g_pads[XUSER_MAX_COUNT];
GetState g_read = nullptr;
bool g_sought = false;
LONGLONG g_when = 0;
ULONGLONG g_next_replace = 0;

GetState find() {
    // The game's own is best: it may be one that somebody has put beside the game to translate other gamepads.
    for (const Place& p : kPlaces)
        if (const HMODULE m = GetModuleHandleW(p.module))
            if (const auto f = GetProcAddress(m, "XInputGetState")) return reinterpret_cast<GetState>(f);
    for (const wchar_t* name : {L"xinput1_4.dll", L"xinput9_1_0.dll"})
        if (const HMODULE m = LoadLibraryExW(name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32))
            if (const auto f = GetProcAddress(m, "XInputGetState")) return reinterpret_cast<GetState>(f);
    return nullptr;
}

// A trigger or stick has to go back some way before it counts as let go of, so that it does not flutter.
std::uint32_t keys_of(const XINPUT_GAMEPAD& pad, std::uint32_t before) {
    std::uint32_t down = 0;
    for (const auto& [button, key] : kButtons)
        if (pad.wButtons & button) down |= bit(key);
    const auto far_enough = [&](int value, int press, int release, int key) {
        if (value >= (before & bit(key) ? release : press)) down |= bit(key);
    };
    far_enough(pad.bLeftTrigger, 100, 60, VK_GAMEPAD_LEFT_TRIGGER);
    far_enough(pad.bRightTrigger, 100, 60, VK_GAMEPAD_RIGHT_TRIGGER);
    const auto axis = [&](int value, int more, int less) {
        far_enough(value, 18000, 13000, more);
        far_enough(-value, 18000, 13000, less);
    };
    axis(pad.sThumbLX, VK_GAMEPAD_LEFT_THUMBSTICK_RIGHT, VK_GAMEPAD_LEFT_THUMBSTICK_LEFT);
    axis(pad.sThumbLY, VK_GAMEPAD_LEFT_THUMBSTICK_UP, VK_GAMEPAD_LEFT_THUMBSTICK_DOWN);
    axis(pad.sThumbRX, VK_GAMEPAD_RIGHT_THUMBSTICK_RIGHT, VK_GAMEPAD_RIGHT_THUMBSTICK_LEFT);
    axis(pad.sThumbRY, VK_GAMEPAD_RIGHT_THUMBSTICK_UP, VK_GAMEPAD_RIGHT_THUMBSTICK_DOWN);
    return down;
}

// Many scripts may ask for many keys at once, so what was read counts for some milliseconds.
void refresh() {
    LARGE_INTEGER now, second;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&second);
    if (g_when && now.QuadPart - g_when < second.QuadPart / 200) return;
    g_when = now.QuadPart;
    const ULONGLONG time = GetTickCount64();
    if (g_hidden && time >= g_next_replace) replace(), g_next_replace = time + 500;
    if (!std::exchange(g_sought, true)) g_read = find();
    if (!g_read) return;
    t_ours = true;
    for (DWORD i = 0; i < XUSER_MAX_COUNT; ++i) {
        Pad& pad = g_pads[i];
        if (!pad.there && time < pad.next) continue;
        XINPUT_STATE state{};
        const bool first = !pad.next;
        pad.there = g_read(i, &state) == ERROR_SUCCESS;
        if (!pad.there) pad.next = time + (first ? 500 * (i + 1) : 2000);  // not all of them at the same time
        pad.state = state.Gamepad;
        pad.down = keys_of(state.Gamepad, pad.down);
    }
    t_ours = false;
}

float part(int value, int dead, int most) {
    const int size = std::abs(value);
    if (size <= dead) return 0;
    const float far_out = (std::min)(1.0f, static_cast<float>(size - dead) / static_cast<float>(most - dead));
    return value < 0 ? -far_out : far_out;
}

}  // namespace

bool is_down(int key) {
    if (!is_key(key)) return false;
    std::lock_guard lock(g_mutex);
    refresh();
    return std::any_of(std::begin(g_pads), std::end(g_pads), [&](const Pad& p) { return (p.down & bit(key)) != 0; });
}

bool sticks(Sticks& out) {
    std::lock_guard lock(g_mutex);
    refresh();
    const auto pad = std::find_if(std::begin(g_pads), std::end(g_pads), [](const Pad& p) { return p.there; });
    if (pad == std::end(g_pads)) return false;
    const XINPUT_GAMEPAD& s = pad->state;
    constexpr int kLeft = XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE, kRight = XINPUT_GAMEPAD_RIGHT_THUMB_DEADZONE, kTrigger = XINPUT_GAMEPAD_TRIGGER_THRESHOLD;
    out = {part(s.sThumbLX, kLeft, 32767), part(s.sThumbLY, kLeft, 32767), part(s.sThumbRX, kRight, 32767), part(s.sThumbRY, kRight, 32767),
           part(s.bLeftTrigger, kTrigger, 255), part(s.bRightTrigger, kTrigger, 255)};
    return true;
}

void hide(int key, bool on) {
    if (!is_key(key)) return;
    std::lock_guard lock(g_mutex);
    if (on) g_hidden |= bit(key), replace();
    else g_hidden &= ~bit(key);
}

void uninstall() {
    std::lock_guard lock(g_mutex);
    g_hidden = 0;
    for (auto& r : g_replaced) r.reset();
    if (!std::exchange(g_started, false)) return;
    Sleep(50);  // calls that are under way still use the originals
    hook::shutdown();
}

}  // namespace lens::gamepad
