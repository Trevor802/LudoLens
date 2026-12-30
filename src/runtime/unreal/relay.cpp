#include "runtime/unreal/relay.h"

#include <windows.h>

#include <cstring>
#include <mutex>

namespace lens::unreal {
namespace {

using Enter = void(__cdecl*)(void* hook, std::uintptr_t* slots, std::uint8_t* vectors);
using Leave = void(__cdecl*)(void* hook, std::uintptr_t* slots, void* result);

#if defined(_M_IX86)
using Function = void(__thiscall*)(void*, void*, void*);
#else
using Function = void (*)(void*, void*, void*);
#endif

void pass_on(void* context, void* stack, void* result, const hook::Detour& to) {
    const std::uint8_t* code = nullptr;
    std::memcpy(&code, static_cast<const std::uint8_t*>(stack) + kCode, sizeof(code));
    std::uintptr_t slots[Slots + 1] = {reinterpret_cast<std::uintptr_t>(&context), reinterpret_cast<std::uintptr_t>(&stack), reinterpret_cast<std::uintptr_t>(&result),
                                       reinterpret_cast<std::uintptr_t>(&code)};
    reinterpret_cast<Enter>(to.enter)(to.hook, slots, nullptr);
    reinterpret_cast<Function>(*to.original)(context, stack, result);
    reinterpret_cast<Leave>(to.leave)(to.hook, slots, slots);
}

// Each hook has a few instructions of its own that add `to` in a register the call does not use.
#if defined(_M_IX86)
void __fastcall enter_relay(void* context, const hook::Detour* to, void* stack, void* result) { pass_on(context, stack, result, *to); }
constexpr std::size_t kSize = 16;  // mov edx, to; mov eax, enter_relay; jmp eax

void __fastcall enter_member(void* object, const hook::Detour* to, void* a, void* b, void* c) {
    std::uintptr_t slots[] = {reinterpret_cast<std::uintptr_t>(&a), reinterpret_cast<std::uintptr_t>(&b), reinterpret_cast<std::uintptr_t>(&c),
                              reinterpret_cast<std::uintptr_t>(&object), 0};
    reinterpret_cast<Enter>(to->enter)(to->hook, slots, nullptr);
    reinterpret_cast<void(__thiscall*)(void*, void*, void*, void*)>(*to->original)(object, a, b, c);
    reinterpret_cast<Leave>(to->leave)(to->hook, slots, slots);
}
#else
void enter_relay(void* context, void* stack, void* result, const hook::Detour* to) { pass_on(context, stack, result, *to); }
constexpr std::size_t kSize = 32;  // mov r9, to; mov rax, enter_relay; jmp rax
#endif

// These stay: a thread may be about to leave one.
void* make(const void* entry, const hook::Detour& detour, std::string& error) {
    static std::mutex mutex;
    static std::uint8_t *next = nullptr, *end = nullptr;
    const std::lock_guard lock(mutex);
    if (next == end) {
        constexpr std::size_t kPage = 4096;
        next = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, kPage, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
        end = next ? next + kPage : nullptr;
    }
    if (!next) {
        error = "VirtualAlloc";
        return nullptr;
    }
    std::uint8_t* const out = next;
    next += kSize;
    std::uint8_t* p = out;
    const auto put = [&](std::initializer_list<std::uint8_t> bytes, const void* value) {
        for (const auto b : bytes) *p++ = b;
        std::memcpy(p, &value, sizeof(value));
        p += sizeof(value);
    };
    const void* to = new hook::Detour(detour);
#if defined(_M_IX86)
    put({0xBA}, to);
    put({0xB8}, entry);
#else
    put({0x49, 0xB9}, to);
    put({0x48, 0xB8}, entry);
#endif
    *p++ = 0xFF;
    *p++ = 0xE0;
    FlushInstructionCache(GetCurrentProcess(), out, kSize);
    return out;
}

}  // namespace

hook::MakeDetour relay() {
    return [](const hook::Detour& detour, std::string& error) { return make(reinterpret_cast<const void*>(&enter_relay), detour, error); };
}
hook::MakeDetour member_relay() {
#if defined(_M_IX86)
    return [](const hook::Detour& detour, std::string& error) { return make(reinterpret_cast<const void*>(&enter_member), detour, error); };
#else
    return {};
#endif
}

}  // namespace lens::unreal
