#include <algorithm>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <utility>

#include "common/language.h"
#include "runtime/managed_runtime.h"

namespace lens {
namespace {

constexpr std::uint32_t kStatic = 0x0010;  // METHOD_ATTRIBUTE_STATIC
constexpr DWORD kMaxCallers = 100;

class Il2CppEngine final : public Engine {
public:
    Il2CppEngine(const Api& api, HMODULE module) : api_(api) {
        find(module, "il2cpp_domain_get", domain_get_);
        find(module, "il2cpp_domain_get_assemblies", get_assemblies_);
        find(module, "il2cpp_assembly_get_image", get_image_);
        find(module, "il2cpp_method_get_token", token_);
        find(module, "il2cpp_type_get_attrs", type_attributes_);
        find(module, "il2cpp_gc_wbarrier_set_field", write_barrier_);
        find(module, "il2cpp_resolve_icall", resolve_);
    }
    bool ready() const { return domain_get_ && get_assemblies_ && get_image_ && domain_get_(); }

    const char* name() const override { return "IL2CPP"; }

    std::vector<void*> images() override {
        size_t count = 0;
        void** assemblies = get_assemblies_(domain_get_(), &count);
        std::vector<void*> out;
        for (size_t i = 0; i < count; ++i) out.push_back(get_image_(assemblies[i]));
        return out;
    }

    bool has_code(void* m) override { return *static_cast<void**>(m) != nullptr; }  // MethodInfo::methodPointer is the first member
    void* known_code(void* m) override {
        void* const pointer = *static_cast<void**>(m);
        void* const code = pointer ? code_of(m) : nullptr;
        return code ? code : pointer;
    }
    void* code(void* m, std::string& error) override {
        if (!has_code(m)) error = tr("This method has no executable code", "该方法没有可执行的代码");
        else if (void* code = code_of(m)) return code;
        else error = tr("The code of this struct method cannot be found", "找不到这个结构体方法的实际代码");
        return nullptr;
    }
    void prepare_hooks() override { index_code(); }

    std::vector<const void*> callers(const hook::Frame& frame) override {
        std::vector<const void*> out{frame.return_address()};
        ULONG_PTR low = 0, high = 0;
        GetCurrentThreadStackLimits(&low, &high);
#ifdef _WIN64
        // RtlCaptureStackBackTrace stops at generated code, such as the stub that brought us here.
        CONTEXT at;
        RtlCaptureContext(&at);
        bool outside = false;  // our own code comes first
        for (DWORD n = 0; n < kMaxCallers + 30 && out.size() < kMaxCallers; ++n) {
            DWORD64 base = 0, frame_start = 0;
            void* handler_data = nullptr;
            if (auto* entry = RtlLookupFunctionEntry(at.Rip, &base, nullptr)) {
                RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, at.Rip, entry, &at, &handler_data, &frame_start, nullptr);
            } else {
                if (at.Rsp < low || at.Rsp + 8 > high) break;
                at.Rip = *reinterpret_cast<DWORD64*>(at.Rsp);
                at.Rsp += 8;
            }
            if (!at.Rip || at.Rsp < low || at.Rsp >= high) break;
            const void* address = reinterpret_cast<void*>(at.Rip);
            if (outside) out.push_back(address);
            outside |= address == out[0];
        }
#else
        // Without unwind data there is only the chain of saved frame pointers. It ends early, or skips a call, where the
        // compiler used the register for something else.
        auto* link = frame.slots - 2;
        while (out.size() < kMaxCallers) {
            const auto next = *link;
            if (next % sizeof(void*) || next <= reinterpret_cast<ULONG_PTR>(link) || next + 2 * sizeof(void*) > high) break;
            link = reinterpret_cast<std::uintptr_t*>(next);
            if (!link[1]) break;
            out.push_back(reinterpret_cast<void*>(link[1]));
        }
#endif
        return out;
    }

    std::vector<std::string> describe_callers(const std::vector<const void*>& callers) override {
        const std::string engine = tr("the engine", "引擎");
        std::vector<std::string> out, unknown;
        for (const void* address : callers) {
            const auto [kind, name] = place_of(address);
            if (out.empty()) {
                out.push_back(name);
            } else if (kind == Place::Engine) {
                unknown.clear();  // il2cpp's own functions, on the way from the engine to a method
                if (out.back() != engine) out.push_back(engine);
            } else if (kind == Place::Unknown) {
                if (out.back() != engine) unknown.push_back(name);
            } else if (kind == Place::Method) {
                out.insert(out.end(), unknown.begin(), unknown.end());
                unknown.clear();
                out.push_back(name);
            }
        }
        return out;
    }

    // Before Unity 2018.3, il2cpp passed an unused `this` to static methods as well.
    bool static_takes_this() override {
        static const bool old = [] {
            wchar_t path[MAX_PATH];
            GetModuleFileNameW(GetModuleHandleW(L"UnityPlayer.dll"), path, MAX_PATH);
            std::vector<std::uint8_t> info(GetFileVersionInfoSizeW(path, nullptr));
            VS_FIXEDFILEINFO* fixed = nullptr;
            UINT size = 0;
            if (info.empty() || !GetFileVersionInfoW(path, 0, static_cast<DWORD>(info.size()), info.data()) ||
                !VerQueryValueW(info.data(), L"\\", reinterpret_cast<void**>(&fixed), &size)) return false;
            const DWORD major = HIWORD(fixed->dwFileVersionMS), minor = LOWORD(fixed->dwFileVersionMS);
            return major < 2018 || (major == 2018 && minor < 3);
        }();
        return old;
    }
    bool passes_method() override { return true; }  // a hidden MethodInfo*

    void store_reference(void* owner, void** at, void* value) override {
        if (write_barrier_) write_barrier_(owner, at, value);
        else *at = value;
    }
    std::uint32_t type_attributes(void* type) override { return type_attributes_ ? type_attributes_(type) : 0; }
    void* engine_function(const char* function) override { return resolve_ ? resolve_(function) : nullptr; }

    int methods_at(const void* address) override {
        const auto range = std::equal_range(code_.begin(), code_.end(), std::make_pair(address, static_cast<void*>(nullptr)),
                                            [](const auto& a, const auto& b) { return a.first < b.first; });
        return static_cast<int>(range.second - range.first);
    }

private:
    template <class F> static void find(HMODULE module, const char* export_name, F& out) {
        out = reinterpret_cast<F>(reinterpret_cast<void*>(GetProcAddress(module, export_name)));
    }

    // The table of compiled methods of one assembly: Il2CppCodeGenModule, which starts with these members.
    struct CodeTable {
        const char* name;
        std::uint32_t count;
        void* const* code;
    };

    template <class T> static bool peek(const void* at, T& out) {
        SIZE_T got = 0;
        return ReadProcessMemory(GetCurrentProcess(), at, &out, sizeof(T), &got) && got == sizeof(T);
    }

    std::uint32_t row_of(void* method) { return token_(method) & 0xFFFFFF; }

    // Il2CppImage points at its table, but where depends on the version. The table names its
    // assembly, and for methods of classes it must agree with what il2cpp itself uses.
    const CodeTable* code_table(void* image) {
        std::lock_guard lock(tables_mutex_);  // scripts may ask on any thread
        const auto [it, fresh] = tables_.try_emplace(image, std::nullopt);
        if (!fresh || !token_) return it->second ? &*it->second : nullptr;
        const std::string name = str(api_.image_get_name(image));
        for (size_t slot = 0; slot < 24 && !it->second; ++slot) {
            const void* at = nullptr;
            CodeTable table{};
            char label[256] = {};
            if (!peek(static_cast<void**>(image) + slot, at) || !peek(at, table) || name.size() >= sizeof(label) || !table.count) continue;
            SIZE_T got = 0;
            if (!ReadProcessMemory(GetCurrentProcess(), table.name, label, name.size() + 1, &got) || name != label) continue;
            if (void* last = nullptr; !peek(table.code + table.count - 1, last)) continue;
            if (agrees(image, table)) it->second = table;
        }
        return it->second ? &*it->second : nullptr;
    }

    bool agrees(void* image, const CodeTable& table) {
        int same = 0;
        const size_t n = api_.image_get_class_count(image);
        for (size_t i = 0; i < n && same < 50; ++i) {
            void* cls = api_.image_get_class(image, i);
            if (!cls || api_.class_is_valuetype(cls)) continue;
            void* iter = nullptr;
            while (void* m = api_.class_get_methods(cls, &iter)) {
                void* const code = *static_cast<void**>(m);
                const std::uint32_t row = row_of(m);
                if (!code) continue;
                if (!row || row > table.count) return false;
                if (!table.code[row - 1]) continue;  // not compiled: newer versions hand out a placeholder
                if (table.code[row - 1] != code) return false;
                ++same;
            }
        }
        return same > 0;
    }

    // For instance methods of structs il2cpp may hand out an adapter that skips the header of a boxed
    // object. Compiled code calls the method itself, so that is what has to be hooked. Null if unknown.
    void* code_of(void* m) {
        void* const pointer = *static_cast<void**>(m);
        void* cls = api_.method_get_class(m);
        if (!pointer || (api_.method_get_flags(m, nullptr) & kStatic) || !api_.class_is_valuetype(cls)) return pointer;
        const CodeTable* table = code_table(api_.class_get_image(cls));
        const std::uint32_t row = table ? row_of(m) : 0;
        return row && row <= table->count ? table->code[row - 1] : nullptr;
    }

    void index_code() {
        if (!code_.empty()) return;
        std::vector<std::pair<const void*, void*>> invokers;
        for (void* image : images()) {
            const size_t n = api_.image_get_class_count(image);
            for (size_t j = 0; j < n; ++j) {
                void* cls = api_.image_get_class(image, j);
                void* iter = nullptr;
                while (void* m = cls ? api_.class_get_methods(cls, &iter) : nullptr) {
                    const auto* pointers = static_cast<void* const*>(m);
                    if (!pointers[0]) continue;
                    code_.emplace_back(pointers[0], m);
                    if (void* code = code_of(m); code && code != pointers[0]) code_.emplace_back(code, m);
                    // The next one or two members are call adapters used by the engine (depends on the version).
                    invokers.emplace_back(pointers[1], nullptr);
                }
            }
        }
        std::sort(code_.begin(), code_.end());
        std::sort(invokers.begin(), invokers.end());
        invokers.erase(std::unique(invokers.begin(), invokers.end()), invokers.end());
        for (const auto& i : invokers)
            if (!methods_at(i.first)) extra_code_.push_back(i.first);
    }

    // Only reads tables that are complete before the first hook exists, so any thread may call it.
    struct Place {
        enum Kind { Method, Engine, Unknown, Nowhere } kind;  // Unknown: a generic method, or a function of il2cpp; Nowhere: a hook
        std::string name;
    };
    Place place_of(const void* address) {
        HMODULE module = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                static_cast<LPCWSTR>(address), &module)) return {Place::Nowhere, "?"};
        wchar_t path[MAX_PATH];
        const std::wstring full(path, GetModuleFileNameW(module, path, MAX_PATH));
        const std::wstring file = full.substr(full.find_last_of(L'\\') + 1);
        const std::string place = to_utf8(file.c_str(), static_cast<int>(file.size())) + "+" +
                                  hex(reinterpret_cast<std::uintptr_t>(address) - reinterpret_cast<std::uintptr_t>(module));
        auto it = std::upper_bound(code_.begin(), code_.end(), address, [](const void* a, const auto& b) { return a < b.first; });
        const auto extra = std::upper_bound(extra_code_.begin(), extra_code_.end(), address);
        if (extra != extra_code_.begin() && (it == code_.begin() || *std::prev(extra) > std::prev(it)->first)) return {Place::Engine, tr("the engine", "引擎")};
        const Place nameless{file == L"GameAssembly.dll" ? Place::Unknown : Place::Engine, place};
        if (it == code_.begin()) return nameless;
        --it;
        if (!same_function(static_cast<const std::uint8_t*>(it->first), static_cast<const std::uint8_t*>(address))) return nameless;
        void* cls = api_.method_get_class(it->second);
        return {Place::Method, str(api_.class_get_name(cls)) + "." + str(api_.method_get_name(it->second))};
    }

    // Helper functions lie between methods too. Do not blame the method before them.
    static bool same_function(const std::uint8_t* start, const std::uint8_t* address) {
#ifdef _WIN64
        DWORD64 base = 0;
        const auto* entry = RtlLookupFunctionEntry(reinterpret_cast<DWORD64>(address), &base, nullptr);
        return entry && reinterpret_cast<const std::uint8_t*>(base + entry->BeginAddress) == start;
#else
        for (; start + 1 < address; ++start)  // the compiler pads between functions with int3
            if (start[0] == 0xCC && start[1] == 0xCC) return false;
        return true;
#endif
    }

    Api api_;
    std::vector<std::pair<const void*, void*>> code_;  // entry point and method, sorted
    std::vector<const void*> extra_code_;
    std::unordered_map<void*, std::optional<CodeTable>> tables_;  // by image
    std::mutex tables_mutex_;
    void*(__cdecl* domain_get_)() = nullptr;
    void**(__cdecl* get_assemblies_)(void*, size_t*) = nullptr;
    void*(__cdecl* get_image_)(void*) = nullptr;
    // Absent in old versions:
    std::uint32_t(__cdecl* token_)(void*) = nullptr;
    std::uint32_t(__cdecl* type_attributes_)(void*) = nullptr;
    void(__cdecl* write_barrier_)(void*, void**, void*) = nullptr;
    void*(__cdecl* resolve_)(const char*) = nullptr;
};

}  // namespace

std::unique_ptr<IRuntime> create_il2cpp_runtime(std::string& error) {
    HMODULE module = GetModuleHandleW(L"GameAssembly.dll");
    if (!module) {
        error = tr("GameAssembly.dll not found: not an IL2CPP game, or it is still starting", "找不到 GameAssembly.dll：不是 IL2CPP 游戏，或游戏还没启动完");
        return nullptr;
    }
    Api api;
#define X(ret, name, args)                                                                    \
    api.name = reinterpret_cast<ret(__cdecl*) args>(GetProcAddress(module, "il2cpp_" #name)); \
    if (!api.name) {                                                                          \
        error = tr("Missing export ", "缺少导出函数 ") + std::string("il2cpp_" #name);             \
        return nullptr;                                                                       \
    }
    LENS_MANAGED_API(X)
#undef X
    auto engine = std::make_unique<Il2CppEngine>(api, module);
    if (!engine->ready()) {
        error = tr("il2cpp is not initialized yet", "il2cpp 尚未初始化");
        return nullptr;
    }
    return make_managed_runtime(api, std::move(engine));
}

}  // namespace lens
