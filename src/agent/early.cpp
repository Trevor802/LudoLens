#include "agent/early.h"

#include <windows.h>

#include <atomic>
#include <cstring>

#include "agent/main_thread.h"
#include "common/language.h"
#include "hook/hook.h"
#include "runtime/runtime.h"

namespace lens {
namespace {

constexpr ULONGLONG kPatience = 180'000;  // until there is a window: some games compile shaders first
constexpr ULONGLONG kFallback = 5'000;    // after the first managed call, if the one we wait for does not come
constexpr DWORD kLongestStop = 20'000;    // a mod that hangs must not keep the game from starting

using Invoke = void*(__cdecl*)(void* method, void* object, void** arguments, void** exception);
Invoke g_invoke = nullptr;
const char*(__cdecl* g_method_name)(void*) = nullptr;
void*(__cdecl* g_method_class)(void*) = nullptr;
const char*(__cdecl* g_class_name)(void*) = nullptr;
std::unique_ptr<hook::Replacement> g_hook;
std::atomic<int> g_inside{0};
std::atomic<ULONGLONG> g_first_call{0};
std::atomic<bool> g_reached{false}, g_done{false};
bool g_used = false;

void reached() {
    if (!g_reached.exchange(true)) main_thread::hold(kLongestStop);
}

__declspec(noinline) void* __cdecl watch(void* method, void* object, void** arguments, void** exception) {
    ++g_inside;
    if (ULONGLONG none = 0; !g_first_call) g_first_call.compare_exchange_strong(none, GetTickCount64());
    if (!g_reached && std::strcmp(g_method_name(method), "Internal_ActiveSceneChanged") == 0 &&
        std::strcmp(g_class_name(g_method_class(method)), "SceneManager") == 0 && main_thread::is_current())
        reached();
    void* const result = g_invoke(method, object, arguments, exception);
    --g_inside;
    return result;
}

// Some of these calls last as long as the thread they run on. Once we are done, the compiler's tail call leaves nothing of
// ours on their stack, so the DLL can be unloaded. Removing the hook at that point instead would free the code that
// g_invoke points to while others are on their way through it.
void* __cdecl on_invoke(void* method, void* object, void** arguments, void** exception) {
    return (g_done ? g_invoke : &watch)(method, object, arguments, exception);
}

// Unity asks for this function by name as well, so everything it runs passes here.
bool hook_unity() {
    HMODULE module = GetModuleHandleW(L"GameAssembly.dll");
    const std::string prefix = module ? "il2cpp_" : "mono_";
    for (const wchar_t* file : {L"mono-2.0-bdwgc.dll", L"mono-2.0-sgen.dll", L"mono-2.0-boehm.dll", L"mono.dll"})
        if (!module) module = GetModuleHandleW(file);
    if (!module) return false;
    const auto find = [&](const char* name) { return reinterpret_cast<void*>(GetProcAddress(module, (prefix + name).c_str())); };
    g_method_name = reinterpret_cast<decltype(g_method_name)>(find("method_get_name"));
    g_method_class = reinterpret_cast<decltype(g_method_class)>(find("method_get_class"));
    g_class_name = reinterpret_cast<decltype(g_class_name)>(find("class_get_name"));
    if (void* const invoke = find("runtime_invoke"); invoke && g_method_name && g_method_class && g_class_name)
        g_hook = hook::Replacement::install(invoke, reinterpret_cast<void*>(&on_invoke), reinterpret_cast<void**>(&g_invoke));
    return true;
}

}  // namespace

bool EarlyStart::wait(std::string& error) {
    hook::startup();
    g_used = true;
    const ULONGLONG begin = GetTickCount64();
    bool unity = false, window = false;
    ULONGLONG asked = 0;
    for (;; Sleep(1)) {
        const ULONGLONG now = GetTickCount64();
        if (!unity && !window) unity = hook_unity();
        if (!window) window = main_thread::install(error);
        if (g_reached) return true;
        if (!window) {
            if (now - begin > kPatience) return false;
            continue;
        }
        // The queue is emptied when the game reads its messages. In Unity that is too early, or too late, unless the call never comes.
        const ULONGLONG first = g_first_call;
        const bool ask = !unity || (g_hook ? first && now - first > kFallback : now - begin > kFallback);
        if (ask && !asked) {
            asked = now;
            main_thread::post(reached);
        }
        if (now - begin > 2 * kPatience) {
            error = tr("The game does not finish starting", "游戏一直没有启动完");
            return false;
        }
    }
}

void EarlyStart::let_go() {
    g_done = true;
    main_thread::release();
}

bool EarlyStart::finished() {
    if (!g_used) return true;
    g_hook.reset();
    Sleep(50);
    hook::shutdown();
    for (int i = 0; i < 100 && g_inside; ++i) Sleep(10);
    return !g_inside;
}

}  // namespace lens
