#pragma once
#include <windows.h>

#include <charconv>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "hook/hook.h"
#include "runtime/runtime.h"

// What IL2CPP and Mono have in common is implemented once, in managed_runtime.cpp. This is what each of them supplies.
namespace lens {

// The C functions both runtimes offer, named and behaving like IL2CPP's (cdecl on x86).
#define LENS_MANAGED_API(X)                                       \
    X(const char*, image_get_name, (void*))                       \
    X(size_t, image_get_class_count, (void*))                     \
    X(void*, image_get_class, (void*, size_t))                    \
    X(void*, class_get_image, (void*))                            \
    X(const char*, class_get_name, (void*))                       \
    X(const char*, class_get_namespace, (void*))                  \
    X(void*, class_get_parent, (void*))                           \
    X(void*, class_get_type, (void*))                             \
    X(void*, class_get_element_class, (void*))                    \
    X(void*, class_enum_basetype, (void*))                        \
    X(bool, class_is_enum, (void*))                               \
    X(bool, class_is_valuetype, (void*))                          \
    X(std::int32_t, class_value_size, (void*, std::uint32_t*))    \
    X(void*, class_get_fields, (void*, void**))                   \
    X(void*, class_get_methods, (void*, void**))                  \
    X(void, runtime_class_init, (void*))                          \
    X(const char*, field_get_name, (void*))                       \
    X(void*, field_get_type, (void*))                             \
    X(size_t, field_get_offset, (void*))                          \
    X(int, field_get_flags, (void*))                              \
    X(void*, field_get_parent, (void*))                           \
    X(void, field_set_value, (void*, void*, void*))               \
    X(void, field_static_get_value, (void*, void*))               \
    X(void, field_static_set_value, (void*, void*))               \
    X(const char*, method_get_name, (void*))                      \
    X(void*, method_get_class, (void*))                           \
    X(void*, method_get_return_type, (void*))                     \
    X(std::uint32_t, method_get_param_count, (void*))             \
    X(void*, method_get_param, (void*, std::uint32_t))            \
    X(const char*, method_get_param_name, (void*, std::uint32_t)) \
    X(std::uint32_t, method_get_flags, (void*, std::uint32_t*))   \
    X(char*, type_get_name, (void*))                              \
    X(int, type_get_type, (void*))                                \
    X(void*, type_get_object, (void*))                            \
    X(void*, class_from_type, (void*))                            \
    X(void*, object_get_class, (void*))                           \
    X(void*, object_unbox, (void*))                               \
    X(void*, object_get_virtual_method, (void*, void*))           \
    X(void*, runtime_invoke, (void*, void*, void**, void**))      \
    X(void, format_exception, (void*, char*, int))                \
    X(void*, string_new, (const char*))                           \
    X(wchar_t*, string_chars, (void*))                            \
    X(std::int32_t, string_length, (void*))                       \
    X(std::uint32_t, array_length, (void*))                       \
    X(void*, array_new, (void*, std::uintptr_t))                  \
    X(std::uintptr_t, gchandle_new_weakref, (void*, bool))        \
    X(void*, gchandle_get_target, (std::uintptr_t))               \
    X(void, gchandle_free, (std::uintptr_t))                      \
    X(std::uintptr_t, gchandle_new, (void*, bool))                \
    X(void*, object_new, (void*))                                 \
    X(void*, value_box, (void*, void*))                           \
    X(void*, get_corlib, ())                                      \
    X(void*, class_from_name, (void*, const char*, const char*))  \
    X(bool, class_is_assignable_from, (void*, void*))             \
    X(void, free, (void*))

struct Api {
#define X(ret, name, args) ret(__cdecl* name) args = nullptr;
    LENS_MANAGED_API(X)
#undef X
};

// What the two do in different ways.
class Engine {
public:
    virtual ~Engine() = default;
    virtual const char* name() const = 0;
    virtual std::vector<void*> images() = 0;

    // ---- machine code ----
    virtual bool has_code(void* method) = 0;     // false for abstract, stripped and open generic methods
    virtual void* known_code(void* method) = 0;  // null while there is none yet
    // Where calls of the method arrive. Compiles it if need be. Null, and an error, if it cannot be hooked.
    virtual void* code(void* method, std::string& error) = 0;
    virtual void prepare_hooks() {}  // called before a method is monitored
    virtual int methods_at(const void* /*code*/) { return 1; }  // how many methods share this code
    virtual bool static_takes_this() { return false; }
    virtual bool passes_method() { return false; }  // as a hidden last argument
    // Makes the function that runs in place of a hooked one. Empty: the hook makes its own.
    virtual hook::MakeDetour detour(void* /*method*/) { return {}; }
    // The calls that led to this one, nearest first, in whatever form is quick to collect. Any thread, like the next.
    virtual std::vector<const void*> callers(const hook::Frame& frame) = 0;
    virtual std::vector<std::string> describe_callers(const std::vector<const void*>& callers) = 0;  // never empty

    // ---- the rest ----
    virtual void store_reference(void* owner, void** at, void* value) = 0;
    virtual std::uint32_t type_attributes(void* type) = 0;
    virtual void* engine_function(const char* name) = 0;  // a function inside Unity that C# can call, or null
};

std::unique_ptr<IRuntime> make_managed_runtime(const Api& api, std::unique_ptr<Engine> engine);

inline std::string str(const char* s) { return s ? s : ""; }

inline std::string to_utf8(const wchar_t* s, int n) {
    if (n <= 0) return {};
    std::string out(WideCharToMultiByte(CP_UTF8, 0, s, n, nullptr, 0, nullptr, nullptr), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s, n, out.data(), static_cast<int>(out.size()), nullptr, nullptr);
    return out;
}

template <class T> T load(const void* p) { T v; std::memcpy(&v, p, sizeof(T)); return v; }

inline std::string hex(std::uintptr_t v) {
    char buf[32];
    const auto r = std::to_chars(buf, buf + sizeof(buf), v, 16);
    return "0x" + std::string(buf, r.ptr);
}

}  // namespace lens
