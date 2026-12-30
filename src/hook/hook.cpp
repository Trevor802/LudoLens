#include "hook/hook.h"

#include <windows.h>

#include <cstring>
#include <mutex>

#include "common/language.h"

#pragma warning(push, 0)
#include "frida-gum.h"
#pragma warning(pop)

namespace lens::hook {
namespace {

#ifdef _WIN64
constexpr bool k64 = true;
#else
constexpr bool k64 = false;
#endif

// Other sizes travel through a pointer: results on both architectures, arguments on x64.
bool fits_register(const Shape& s) { return s.size == 1 || s.size == 2 || s.size == 4 || s.size == 8; }

class Code {
public:
    Code& bytes(std::initializer_list<int> list) {
        for (const int b : list) data.push_back(static_cast<std::uint8_t>(b));
        return *this;
    }
    template <class T> Code& value(T v) {
        const auto* p = reinterpret_cast<const std::uint8_t*>(&v);
        data.insert(data.end(), p, p + sizeof(T));
        return *this;
    }
    std::vector<std::uint8_t> data;
};

// Prefers memory within reach of a 5-byte jump, so that short functions can be patched on x64 too.
void* allocate_near([[maybe_unused]] const void* target, std::size_t size) {
#ifdef _WIN64
    SYSTEM_INFO info;
    GetSystemInfo(&info);
    const std::uintptr_t step = info.dwAllocationGranularity, reach = 0x70000000;
    const std::uintptr_t home = reinterpret_cast<std::uintptr_t>(target) & ~(step - 1);
    for (const bool up : {false, true}) {
        std::uintptr_t at = home;
        while (up ? at - home < reach : home - at < reach) {
            MEMORY_BASIC_INFORMATION region;
            if (!VirtualQuery(reinterpret_cast<void*>(at), &region, sizeof(region))) break;
            const auto base = reinterpret_cast<std::uintptr_t>(region.BaseAddress);
            if (region.State == MEM_FREE) {
                const std::uintptr_t fit = up ? (base + step - 1) & ~(step - 1) : (base + region.RegionSize - size) & ~(step - 1);
                if (fit >= base && fit + size <= base + region.RegionSize)
                    if (void* p = VirtualAlloc(reinterpret_cast<void*>(fit), size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE)) return p;
            }
            if (up) at = base + region.RegionSize;
            else {
                // BaseAddress is only the queried page; skip the whole allocation at once.
                const auto start = region.State == MEM_FREE ? base : reinterpret_cast<std::uintptr_t>(region.AllocationBase);
                if (start < step) break;
                at = start - 1;
            }
        }
    }
#endif
    return VirtualAlloc(nullptr, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
}

// Nothing but a return, possibly around an empty stack frame.
bool is_empty(const void* target) {
    const auto* p = static_cast<const std::uint8_t*>(target);
    constexpr std::uint8_t open[] = {0x48, 0x83, 0xEC}, close[] = {0x48, 0x83, 0xC4};  // sub rsp, n; add rsp, n
    if (k64 && !std::memcmp(p, open, 3) && !std::memcmp(p + 4, close, 3) && p[3] == p[7]) p += 8;
    return p[0] == 0xC3 || p[0] == 0xC2;
}

}  // namespace

void* Frame::argument(std::size_t index) const {
    if (hook->detour_) return reinterpret_cast<void*>(slots[index]);
    const Shape& shape = hook->signature_.args[index];
    const std::size_t slot = hook->offsets_[index];
    if (k64 && shape.real && slot < 4) return vectors + slot * 16;
    if (k64 && !fits_register(shape)) return reinterpret_cast<void*>(slots[slot]);
    return slots + slot;
}

const void* Frame::returned(std::uintptr_t& scratch) const {
    if (hook->detour_) return reinterpret_cast<const void*>(slots[hook->signature_.args.size()]);
    const Shape& shape = hook->signature_.result;
    if (shape.real) {
        if (k64 || shape.size == 8) return result->real;
        // x86 returns floats in ST0, which the stub stored as a double.
        const float narrow = static_cast<float>(result->real[0]);
        std::memcpy(&scratch, &narrow, sizeof(narrow));
        return &scratch;
    }
    return fits_register(shape) ? static_cast<const void*>(&result->low) : reinterpret_cast<const void*>(result->low);
}

void Frame::set_returned(const void* value) const {
    const Shape& shape = hook->signature_.result;
    if (hook->detour_) {
        std::memcpy(reinterpret_cast<void*>(slots[hook->signature_.args.size()]), value, shape.size);
    } else if (!shape.real) {
        std::memcpy(fits_register(shape) ? static_cast<void*>(&result->low) : reinterpret_cast<void*>(result->low), value, shape.size);
    } else if (k64 || shape.size == 8) {
        std::memcpy(result->real, value, shape.size);
    } else {
        float narrow;
        std::memcpy(&narrow, value, sizeof(narrow));
        result->real[0] = narrow;
    }
}

void __cdecl Hook::on_enter(Hook* self, std::uintptr_t* slots, std::uint8_t* vectors) {
    const DWORD error = GetLastError();
    self->enter_(self->user_, Frame{self, slots, vectors, nullptr});
    SetLastError(error);
}

void __cdecl Hook::on_leave(Hook* self, std::uintptr_t* slots, Result* result) {
    const DWORD error = GetLastError();
    self->leave_(self->user_, Frame{self, slots, nullptr, result});
    SetLastError(error);
}

#ifdef _WIN64

// Saves the register arguments, reports them, repeats the call with a copy of the stack arguments,
// then reports the result. The unwind data lets exceptions pass through.
bool Hook::build_stub() {
    const std::size_t extra = slot_count_ > 4 ? slot_count_ - 4 : 0;
    const std::uint32_t frame = static_cast<std::uint32_t>(((32 + 8 * extra + 15) & ~std::size_t{15}) + 96);
    Code c;
    c.bytes({0x55, 0x48, 0x89, 0xE5, 0x48, 0x81, 0xEC}).value(frame);  // push rbp; mov rbp, rsp; sub rsp, frame
    const std::uint8_t prolog = static_cast<std::uint8_t>(c.data.size());
    c.bytes({0x48, 0x89, 0x4D, 0x10, 0x48, 0x89, 0x55, 0x18, 0x4C, 0x89, 0x45, 0x20, 0x4C, 0x89, 0x4D, 0x28});  // home rcx, rdx, r8, r9
    c.bytes({0x0F, 0x11, 0x45, 0xC0, 0x0F, 0x11, 0x4D, 0xD0, 0x0F, 0x11, 0x55, 0xE0, 0x0F, 0x11, 0x5D, 0xF0});  // [rbp-64] = xmm0-3
    c.bytes({0x48, 0xB9}).value(this).bytes({0x48, 0x8D, 0x55, 0x10, 0x4C, 0x8D, 0x45, 0xC0});                  // on_enter(this, rbp+16, rbp-64)
    c.bytes({0x48, 0xB8}).value(&Hook::on_enter).bytes({0xFF, 0xD0});
    for (std::size_t i = 0; i < extra; ++i) {
        c.bytes({0x48, 0x8B, 0x85}).value(static_cast<std::uint32_t>(48 + 8 * i));        // mov rax, [rbp+48+8i]
        c.bytes({0x48, 0x89, 0x84, 0x24}).value(static_cast<std::uint32_t>(32 + 8 * i));  // mov [rsp+32+8i], rax
    }
    c.bytes({0x48, 0x8B, 0x4D, 0x10, 0x48, 0x8B, 0x55, 0x18, 0x4C, 0x8B, 0x45, 0x20, 0x4C, 0x8B, 0x4D, 0x28});
    c.bytes({0x0F, 0x10, 0x45, 0xC0, 0x0F, 0x10, 0x4D, 0xD0, 0x0F, 0x10, 0x55, 0xE0, 0x0F, 0x10, 0x5D, 0xF0});
    c.bytes({0x48, 0xB8}).value(&original_).bytes({0x48, 0x8B, 0x00, 0xFF, 0xD0});  // call original_
    c.bytes({0x48, 0x89, 0x45, 0xA0, 0x0F, 0x11, 0x45, 0xB0});                      // Result at [rbp-96]
    c.bytes({0x48, 0xB9}).value(this).bytes({0x48, 0x8D, 0x55, 0x10, 0x4C, 0x8D, 0x45, 0xA0});
    c.bytes({0x48, 0xB8}).value(&Hook::on_leave).bytes({0xFF, 0xD0});
    c.bytes({0x48, 0x8B, 0x45, 0xA0, 0x0F, 0x10, 0x45, 0xB0});
    c.bytes({0x48, 0x81, 0xC4}).value(frame).bytes({0x5D, 0xC3});  // add rsp, frame; pop rbp; ret

    const DWORD end = static_cast<DWORD>(c.data.size());
    while (c.data.size() % 4) c.bytes({0xCC});
    const DWORD unwind = static_cast<DWORD>(c.data.size());
    c.bytes({1, prolog, 3, 0});                                                          // version, prolog size, code count, no frame register
    c.bytes({prolog, 0x01}).value(static_cast<std::uint16_t>(frame / 8));                // UWOP_ALLOC_LARGE
    c.bytes({1, 0x50, 0, 0});                                                            // UWOP_PUSH_NONVOL rbp, padding
    const DWORD table = static_cast<DWORD>(c.data.size());
    c.value(RUNTIME_FUNCTION{0, end, {unwind}});

    stub_ = allocate_near(target_, c.data.size());
    if (!stub_) return false;
    std::memcpy(stub_, c.data.data(), c.data.size());
    auto* base = static_cast<std::uint8_t*>(stub_);
    DWORD old = 0;
    return VirtualProtect(stub_, c.data.size(), PAGE_EXECUTE_READ, &old) &&
           RtlAddFunctionTable(reinterpret_cast<PRUNTIME_FUNCTION>(base + table), 1, reinterpret_cast<DWORD64>(base));
}

#else

// cdecl: every argument is on the stack, so the stub repeats the call with a copy of them.
// Exceptions need no help here, because x86 does not unwind by return address.
bool Hook::build_stub() {
    Code c;
    c.bytes({0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x18});                                   // push ebp; mov ebp, esp; sub esp, sizeof(Result)
    c.bytes({0x6A, 0x00, 0x8D, 0x45, 0x08, 0x50, 0x68}).value(this);                 // on_enter(this, ebp+8, null)
    c.bytes({0xB8}).value(&Hook::on_enter).bytes({0xFF, 0xD0, 0x83, 0xC4, 0x0C});
    for (std::size_t i = slot_count_; i-- > 0;) c.bytes({0xFF, 0xB5}).value(static_cast<std::uint32_t>(8 + 4 * i));  // push [ebp+8+4i]
    c.bytes({0xA1}).value(&original_).bytes({0xFF, 0xD0});                           // call original_
    c.bytes({0x81, 0xC4}).value(static_cast<std::uint32_t>(4 * slot_count_));
    c.bytes({0x89, 0x45, 0xE8, 0x89, 0x55, 0xEC});                                   // Result at [ebp-24]
    const bool real = signature_.returns && signature_.result.real;
    if (real) c.bytes({0xDD, 0x5D, 0xF0});                                           // fstp qword [ebp-16]
    c.bytes({0x8D, 0x45, 0xE8, 0x50, 0x8D, 0x45, 0x08, 0x50, 0x68}).value(this);     // on_leave(this, ebp+8, ebp-24)
    c.bytes({0xB8}).value(&Hook::on_leave).bytes({0xFF, 0xD0, 0x83, 0xC4, 0x0C});
    c.bytes({0x8B, 0x45, 0xE8, 0x8B, 0x55, 0xEC});
    if (real) c.bytes({0xDD, 0x45, 0xF0});
    c.bytes({0xC9, 0xC3});

    stub_ = allocate_near(target_, c.data.size());
    if (!stub_) return false;
    std::memcpy(stub_, c.data.data(), c.data.size());
    DWORD old = 0;
    return VirtualProtect(stub_, c.data.size(), PAGE_EXECUTE_READ, &old) != 0;
}

#endif

// A jump to the function, within reach of the short patch.
bool Hook::use_detour(void* function) {
    detour_ = true;
    Code c;
    if (k64) c.bytes({0xFF, 0x25, 0, 0, 0, 0}).value(function);  // jmp [rip]
    else c.bytes({0xB8}).value(function).bytes({0xFF, 0xE0});    // mov eax, function; jmp eax
    stub_ = allocate_near(target_, c.data.size());
    if (!stub_) return false;
    std::memcpy(stub_, c.data.data(), c.data.size());
    DWORD old = 0;
    return VirtualProtect(stub_, c.data.size(), PAGE_EXECUTE_READ, &old) != 0;
}

std::unique_ptr<Hook> Hook::install(void* target, Signature signature, void* user, Callback enter, Callback leave, std::string& error, const MakeDetour& detour, bool pointer) {
    std::unique_ptr<Hook> hook(new Hook);
    hook->target_ = target;
    hook->user_ = user;
    hook->enter_ = enter;
    hook->leave_ = leave;
    std::size_t slot = signature.returns && !fits_register(signature.result) ? 1 : 0;  // hidden pointer to the result
    for (const Shape& s : signature.args) {
        hook->offsets_.push_back(slot);
        slot += k64 ? 1 : (s.size + 3) / 4;
    }
    hook->slot_count_ = slot;
    hook->signature_ = std::move(signature);
    void* function = nullptr;
    if (detour) {
        function = detour({hook.get(), reinterpret_cast<void*>(&Hook::on_enter), reinterpret_cast<void*>(&Hook::on_leave), &hook->original_}, error);
        if (!function) return nullptr;
    }
    if (pointer) {
        auto* const variable = static_cast<void* volatile*>(target);
        hook->detour_ = hook->pointer_ = hook->active_ = true;
        hook->stub_ = function;
        hook->original_ = *variable;
        InterlockedExchangePointer(variable, function);
        return hook;
    }
    if (!(function ? hook->use_detour(function) : hook->build_stub())) {
        error = tr("Cannot allocate executable memory", "无法分配可执行内存");
        return nullptr;
    }
    // The patch goes live when the transaction ends, after original_ has been filled in.
    GumInterceptor* interceptor = gum_interceptor_obtain();
    gum_interceptor_begin_transaction(interceptor);
    const GumReplaceReturn result = gum_interceptor_replace_fast(interceptor, target, hook->stub_, &hook->original_, nullptr);
    gum_interceptor_end_transaction(interceptor);
    g_object_unref(interceptor);
    if (result != GUM_REPLACE_OK) {
        error = result == GUM_REPLACE_ALREADY_REPLACED ? tr("Another method with the same machine code is already monitored", "机器码相同的另一个方法已在监听中")
             : is_empty(target) ? tr("This method is empty: there is nothing to monitor", "这是个空方法，没有可监听的内容")
                                                       : tr("The method is too short to be monitored", "方法太短，无法监听");
        return nullptr;
    }
    hook->active_ = true;
    return hook;
}

void Hook::remove() {
    if (!active_) return;
    active_ = false;
    if (pointer_) {
        InterlockedCompareExchangePointer(static_cast<void* volatile*>(target_), original_, stub_);
        return;
    }
    GumInterceptor* interceptor = gum_interceptor_obtain();
    gum_interceptor_revert(interceptor, target_);
    g_object_unref(interceptor);
}

// The stub stays allocated: a thread may be a few instructions away from leaving it.
Hook::~Hook() { remove(); }

std::unique_ptr<Replacement> Replacement::install(void* target, void* function, void** original) {
    GumInterceptor* interceptor = gum_interceptor_obtain();
    gum_interceptor_begin_transaction(interceptor);
    const GumReplaceReturn result = gum_interceptor_replace_fast(interceptor, target, function, original, nullptr);
    gum_interceptor_end_transaction(interceptor);
    g_object_unref(interceptor);
    if (result != GUM_REPLACE_OK) return nullptr;
    std::unique_ptr<Replacement> made(new Replacement);
    made->target_ = target;
    return made;
}

Replacement::~Replacement() {
    GumInterceptor* interceptor = gum_interceptor_obtain();
    gum_interceptor_revert(interceptor, target_);
    g_object_unref(interceptor);
}

static std::mutex g_users_mutex;
static int g_users = 0;

void startup() {
    std::lock_guard lock(g_users_mutex);
    if (g_users++ == 0) gum_init_embedded();
}

void shutdown() {
    std::lock_guard lock(g_users_mutex);
    if (--g_users) return;
    GumInterceptor* interceptor = gum_interceptor_obtain();
    for (int i = 0; i < 50 && !gum_interceptor_flush(interceptor); ++i) Sleep(10);
    g_object_unref(interceptor);
    gum_deinit_embedded();
}

}  // namespace lens::hook
