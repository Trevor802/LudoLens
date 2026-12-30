#include <algorithm>
#include <atomic>
#include <mutex>
#include <unordered_map>
#include <utility>

#include "common/language.h"
#include "runtime/managed_runtime.h"
#include "runtime/mono/detour_image.h"

// The names of Mono's own API are used unchanged; https://www.mono-project.com/docs/advanced/embedding/
namespace lens {
namespace {

constexpr std::uint32_t kMethodStatic = 0x0010, kMethodAbstract = 0x0400, kTypeAbstract = 0x0080, kTypeLayout = 0x0018, kFieldStatic = 0x0010;
constexpr std::uint32_t kRuntimeCode = 0x0003, kInternalCall = 0x1000;  // implementation flags
constexpr int kGenericInstance = 0x15, kTypeTable = 2;                  // MONO_TYPE_GENERICINST, MONO_TABLE_TYPEDEF
constexpr std::uint32_t kTypeToken = 0x02000000;

using Bool = int;  // mono_bool, gboolean
using StackWalk = Bool(__cdecl*)(void* method, std::int32_t native_offset, std::int32_t il_offset, Bool managed, void* data);

#define LENS_MONO_API(X)                                                              \
    X(void*, mono_get_root_domain, ())                                                \
    X(void*, mono_domain_get, ())                                                     \
    X(void, mono_assembly_foreach, (void(__cdecl*)(void*, void*), void*))             \
    X(void*, mono_assembly_get_image, (void*))                                        \
    X(void*, mono_assembly_load_from_full, (void*, const char*, int*, Bool))          \
    X(void*, mono_image_open_from_data_full, (const void*, std::uint32_t, Bool, int*, Bool)) \
    X(const char*, mono_image_get_name, (void*))                                      \
    X(void*, mono_image_get_table_info, (void*, int))                                 \
    X(int, mono_table_info_get_rows, (void*))                                         \
    X(void*, mono_class_get, (void*, std::uint32_t))                                  \
    X(void*, mono_get_method, (void*, std::uint32_t, void*))                          \
    X(void*, mono_class_get_image, (void*))                                           \
    X(const char*, mono_class_get_name, (void*))                                      \
    X(const char*, mono_class_get_namespace, (void*))                                 \
    X(void*, mono_class_get_parent, (void*))                                          \
    X(void*, mono_class_get_nesting_type, (void*))                                    \
    X(void*, mono_class_get_type, (void*))                                            \
    X(void*, mono_class_get_element_class, (void*))                                   \
    X(void*, mono_class_enum_basetype, (void*))                                       \
    X(Bool, mono_class_is_enum, (void*))                                              \
    X(Bool, mono_class_is_valuetype, (void*))                                         \
    X(std::int32_t, mono_class_value_size, (void*, std::uint32_t*))                   \
    X(std::uint32_t, mono_class_get_flags, (void*))                                   \
    X(void*, mono_class_get_fields, (void*, void**))                                  \
    X(void*, mono_class_get_methods, (void*, void**))                                 \
    X(void*, mono_class_vtable, (void*, void*))                                       \
    X(void*, mono_class_from_name, (void*, const char*, const char*))                 \
    X(void*, mono_class_from_mono_type, (void*))                                      \
    X(Bool, mono_class_is_assignable_from, (void*, void*))                            \
    X(const char*, mono_field_get_name, (void*))                                      \
    X(void*, mono_field_get_type, (void*))                                            \
    X(std::uint32_t, mono_field_get_offset, (void*))                                  \
    X(std::uint32_t, mono_field_get_flags, (void*))                                   \
    X(void*, mono_field_get_parent, (void*))                                          \
    X(void, mono_field_set_value, (void*, void*, void*))                              \
    X(void, mono_field_static_get_value, (void*, void*, void*))                       \
    X(void, mono_field_static_set_value, (void*, void*, void*))                       \
    X(const char*, mono_method_get_name, (void*))                                     \
    X(void*, mono_method_get_class, (void*))                                          \
    X(std::uint32_t, mono_method_get_flags, (void*, std::uint32_t*))                  \
    X(void, mono_method_get_param_names, (void*, const char**))                       \
    X(void*, mono_method_signature, (void*))                                          \
    X(void*, mono_signature_get_return_type, (void*))                                 \
    X(std::uint32_t, mono_signature_get_param_count, (void*))                         \
    X(void*, mono_signature_get_params, (void*, void**))                              \
    X(char*, mono_type_get_name, (void*))                                             \
    X(int, mono_type_get_type, (void*))                                               \
    X(void*, mono_type_get_object, (void*, void*))                                    \
    X(void*, mono_object_get_class, (void*))                                          \
    X(void*, mono_object_unbox, (void*))                                              \
    X(void*, mono_object_get_virtual_method, (void*, void*))                          \
    X(void*, mono_object_to_string, (void*, void**))                                  \
    X(void*, mono_object_new, (void*, void*))                                         \
    X(void*, mono_value_box, (void*, void*, void*))                                   \
    X(void*, mono_runtime_invoke, (void*, void*, void**, void**))                     \
    X(void*, mono_string_new, (void*, const char*))                                   \
    X(wchar_t*, mono_string_chars, (void*))                                           \
    X(std::int32_t, mono_string_length, (void*))                                      \
    X(std::uintptr_t, mono_array_length, (void*))                                     \
    X(void*, mono_array_new, (void*, void*, std::uintptr_t))                          \
    X(void, mono_gc_wbarrier_set_arrayref, (void*, void*, void*))                     \
    X(std::uint32_t, mono_gchandle_new, (void*, Bool))                                \
    X(std::uint32_t, mono_gchandle_new_weakref, (void*, Bool))                        \
    X(void*, mono_gchandle_get_target, (std::uint32_t))                               \
    X(void, mono_gchandle_free, (std::uint32_t))                                      \
    X(void*, mono_get_corlib, ())                                                     \
    X(void*, mono_compile_method, (void*))                                            \
    X(void*, mono_lookup_internal_call, (void*))                                      \
    X(void, mono_add_internal_call, (const char*, const void*))                       \
    X(void, mono_stack_walk_no_il, (StackWalk, void*))                                \
    X(void, mono_free, (void*))

struct Mono {
#define X(ret, name, args) ret(__cdecl* name) args = nullptr;
    LENS_MONO_API(X)
#undef X
    // Not in every version:
    Bool(__cdecl* mono_image_is_dynamic)(void*) = nullptr;
    Bool(__cdecl* mono_class_is_generic)(void*) = nullptr;
    Bool(__cdecl* mono_unity_class_is_open_constructed_type)(void*) = nullptr;
    Bool(__cdecl* unity_mono_method_is_generic)(void*) = nullptr;
    // Handles are pointers in Unity 6, and the functions without "v2" cut them to 32 bits. Before Unity 2020 there are only those.
    std::uintptr_t(__cdecl* mono_gchandle_new_v2)(void*, Bool) = nullptr;
    std::uintptr_t(__cdecl* mono_gchandle_new_weakref_v2)(void*, Bool) = nullptr;
    void*(__cdecl* mono_gchandle_get_target_v2)(std::uintptr_t) = nullptr;
    void(__cdecl* mono_gchandle_free_v2)(std::uintptr_t) = nullptr;
} g;

// Unity runs games in a domain of their own, which only threads known to Mono can ask for.
void* domain() {
    static std::atomic<void*> known{nullptr};
    if (void* d = known.load()) return d;
    void* d = g.mono_domain_get();
    if (d) known = d;
    return d ? d : g.mono_get_root_domain();
}

void* parameter(void* signature, std::uint32_t index) {
    void *iter = nullptr, *type = nullptr;
    for (std::uint32_t i = 0; i <= index; ++i) type = g.mono_signature_get_params(signature, &iter);
    return type;
}

std::string type_name(void* type) {
    char* raw = g.mono_type_get_name(type);
    std::string name = str(raw);
    if (raw) g.mono_free(raw);
    return name;
}

// `List<T>` itself as opposed to `List<int>`. It has no code and no static fields.
bool is_open(void* cls) {
    if (g.mono_class_is_generic) {
        if (g.mono_class_is_generic(cls)) return true;
    } else if (g.mono_type_get_type(g.mono_class_get_type(cls)) != kGenericInstance) {
        for (void* c = cls; c; c = g.mono_class_get_nesting_type(c))
            if (str(g.mono_class_get_name(c)).find('`') != std::string::npos) return true;
    }
    return g.mono_unity_class_is_open_constructed_type && g.mono_unity_class_is_open_constructed_type(cls);
}

bool is_generic(void* method) { return g.unity_mono_method_is_generic && g.unity_mono_method_is_generic(method); }

bool is_nullable(void* type) {
    return g.mono_type_get_type(type) == kGenericInstance && str(g.mono_class_get_name(g.mono_class_from_mono_type(type))) == "Nullable`1" &&
           !type_name(type).ends_with("&");
}

// ---- Mono's functions in the shape of IL2CPP's ----

// Mono leaves out the extension. Class names are compared across games, so both have to look the same.
const char* __cdecl image_get_name(void* image) {
    static std::mutex mutex;
    static std::unordered_map<void*, std::string> names;
    std::lock_guard lock(mutex);
    const auto [it, fresh] = names.try_emplace(image);
    if (fresh) it->second = str(g.mono_image_get_name(image)) + ".dll";
    return it->second.c_str();  // stays valid: the map never moves or removes its strings
}

size_t __cdecl image_get_class_count(void* image) {
    void* table = g.mono_image_get_table_info(image, kTypeTable);
    return table ? static_cast<size_t>(std::max(0, g.mono_table_info_get_rows(table))) : 0;
}
void* __cdecl image_get_class(void* image, size_t index) { return g.mono_class_get(image, kTypeToken + 1 + static_cast<std::uint32_t>(index)); }

// A method of RuntimeHelpers with one parameter.
void* runtime_helper(const char* name, const char* type) {
    void* helpers = g.mono_class_from_name(g.mono_get_corlib(), "System.Runtime.CompilerServices", "RuntimeHelpers");
    void* iter = nullptr;
    while (void* m = helpers ? g.mono_class_get_methods(helpers, &iter) : nullptr) {
        void* signature = g.mono_method_signature(m);
        if (str(g.mono_method_get_name(m)) == name && signature && g.mono_signature_get_param_count(signature) == 1 && type_name(parameter(signature, 0)) == type) return m;
    }
    return nullptr;
}

// mono_runtime_class_init ends the process if the static constructor throws, so C#'s own way is used.
void __cdecl runtime_class_init(void* cls) {
    static void* const run = runtime_helper("RunClassConstructor", "System.RuntimeTypeHandle");
    if (!run || is_open(cls)) return;
    void* handle = g.mono_class_get_type(cls);  // all that a RuntimeTypeHandle contains
    void* args[] = {&handle};
    void* exc = nullptr;
    g.mono_runtime_invoke(run, nullptr, args, &exc);
}

size_t __cdecl field_get_offset(void* f) { return g.mono_field_get_offset(f); }
int __cdecl field_get_flags(void* f) { return static_cast<int>(g.mono_field_get_flags(f)); }
void __cdecl field_static_get_value(void* f, void* out) {
    void* cls = g.mono_field_get_parent(f);
    if (void* table = is_open(cls) ? nullptr : g.mono_class_vtable(domain(), cls)) g.mono_field_static_get_value(table, f, out);
}
void __cdecl field_static_set_value(void* f, void* value) {
    void* cls = g.mono_field_get_parent(f);
    if (void* table = is_open(cls) ? nullptr : g.mono_class_vtable(domain(), cls)) g.mono_field_static_set_value(table, f, value);
}

void* __cdecl method_get_return_type(void* m) { return g.mono_signature_get_return_type(g.mono_method_signature(m)); }
std::uint32_t __cdecl method_get_param_count(void* m) {
    void* signature = g.mono_method_signature(m);  // null if it mentions a class that is missing
    return signature ? g.mono_signature_get_param_count(signature) : 0;
}
void* __cdecl method_get_param(void* m, std::uint32_t i) { return parameter(g.mono_method_signature(m), i); }
const char* __cdecl method_get_param_name(void* m, std::uint32_t i) {
    std::vector<const char*> names(method_get_param_count(m) + 1);
    g.mono_method_get_param_names(m, names.data());
    return i < names.size() ? names[i] : nullptr;
}

void* __cdecl class_get_methods(void* cls, void** iter) {
    void* m;
    do m = g.mono_class_get_methods(cls, iter);
    while (m && !g.mono_method_signature(m));
    return m;
}
bool __cdecl class_is_enum(void* cls) { return g.mono_class_is_enum(cls) != 0; }
bool __cdecl class_is_valuetype(void* cls) { return g.mono_class_is_valuetype(cls) != 0; }
bool __cdecl class_is_assignable_from(void* to, void* from) { return g.mono_class_is_assignable_from(to, from) != 0; }

void* __cdecl type_get_object(void* type) { return g.mono_type_get_object(domain(), type); }

void* __cdecl runtime_invoke(void* m, void* obj, void** args, void** exc) {
    if (obj && g.mono_class_is_valuetype(g.mono_method_get_class(m))) obj = g.mono_object_unbox(obj);  // structs are not passed boxed
    // An `int?` is, however, or as null.
    void* passed[32] = {};
    const std::uint32_t n = method_get_param_count(m);
    if (args && n <= 32) {
        for (std::uint32_t i = 0; i < n; ++i) {
            void* type = method_get_param(m, i);
            passed[i] = args[i] && is_nullable(type) ? g.mono_value_box(domain(), g.mono_class_from_mono_type(type), args[i]) : args[i];
        }
        args = passed;
    }
    return g.mono_runtime_invoke(m, obj, args, exc);
}

void __cdecl format_exception(void* exc, char* out, int size) {
    void* second = nullptr;
    void* text = g.mono_object_to_string(exc, &second);
    std::string s = text && !second ? to_utf8(g.mono_string_chars(text), g.mono_string_length(text)) : str(g.mono_class_get_name(g.mono_object_get_class(exc)));
    size_t n = std::min(s.size(), static_cast<size_t>(size));
    while (n && n < s.size() && (s[n] & 0xC0) == 0x80) --n;  // not inside a UTF-8 sequence
    std::memcpy(out, s.data(), n);
}

void* __cdecl string_new(const char* s) { return g.mono_string_new(domain(), s); }
std::uint32_t __cdecl array_length(void* a) { return static_cast<std::uint32_t>(g.mono_array_length(a)); }
void* __cdecl array_new(void* cls, std::uintptr_t n) { return g.mono_array_new(domain(), cls, n); }
bool wide_handles() { return g.mono_gchandle_new_v2 && g.mono_gchandle_new_weakref_v2 && g.mono_gchandle_get_target_v2 && g.mono_gchandle_free_v2; }
std::uintptr_t __cdecl gchandle_new_weakref(void* o, bool track) { return wide_handles() ? g.mono_gchandle_new_weakref_v2(o, track) : g.mono_gchandle_new_weakref(o, track); }
std::uintptr_t __cdecl gchandle_new(void* o, bool pinned) { return wide_handles() ? g.mono_gchandle_new_v2(o, pinned) : g.mono_gchandle_new(o, pinned); }
void* __cdecl gchandle_get_target(std::uintptr_t h) {
    return wide_handles() ? g.mono_gchandle_get_target_v2(h) : g.mono_gchandle_get_target(static_cast<std::uint32_t>(h));
}
void __cdecl gchandle_free(std::uintptr_t h) { wide_handles() ? g.mono_gchandle_free_v2(h) : g.mono_gchandle_free(static_cast<std::uint32_t>(h)); }
void* __cdecl object_new(void* cls) { return (g.mono_class_get_flags(cls) & kTypeAbstract) || is_open(cls) ? nullptr : g.mono_object_new(domain(), cls); }
void* __cdecl value_box(void* cls, void* data) { return g.mono_value_box(domain(), cls, data); }
void __cdecl release(void* p) { g.mono_free(p); }

Api make_api() {
    Api a;
    a.image_get_name = image_get_name;
    a.image_get_class_count = image_get_class_count;
    a.image_get_class = image_get_class;
    a.class_get_image = g.mono_class_get_image;
    a.class_get_name = g.mono_class_get_name;
    a.class_get_namespace = g.mono_class_get_namespace;
    a.class_get_parent = g.mono_class_get_parent;
    a.class_get_type = g.mono_class_get_type;
    a.class_get_element_class = g.mono_class_get_element_class;
    a.class_enum_basetype = g.mono_class_enum_basetype;
    a.class_is_enum = class_is_enum;
    a.class_is_valuetype = class_is_valuetype;
    a.class_value_size = g.mono_class_value_size;
    a.class_get_fields = g.mono_class_get_fields;
    a.class_get_methods = class_get_methods;
    a.runtime_class_init = runtime_class_init;
    a.field_get_name = g.mono_field_get_name;
    a.field_get_type = g.mono_field_get_type;
    a.field_get_offset = field_get_offset;
    a.field_get_flags = field_get_flags;
    a.field_get_parent = g.mono_field_get_parent;
    a.field_set_value = g.mono_field_set_value;
    a.field_static_get_value = field_static_get_value;
    a.field_static_set_value = field_static_set_value;
    a.method_get_name = g.mono_method_get_name;
    a.method_get_class = g.mono_method_get_class;
    a.method_get_return_type = method_get_return_type;
    a.method_get_param_count = method_get_param_count;
    a.method_get_param = method_get_param;
    a.method_get_param_name = method_get_param_name;
    a.method_get_flags = g.mono_method_get_flags;
    a.type_get_name = g.mono_type_get_name;
    a.type_get_type = g.mono_type_get_type;
    a.type_get_object = type_get_object;
    a.class_from_type = g.mono_class_from_mono_type;
    a.object_get_class = g.mono_object_get_class;
    a.object_unbox = g.mono_object_unbox;
    a.object_get_virtual_method = g.mono_object_get_virtual_method;
    a.runtime_invoke = runtime_invoke;
    a.format_exception = format_exception;
    a.string_new = string_new;
    a.string_chars = g.mono_string_chars;
    a.string_length = g.mono_string_length;
    a.array_length = array_length;
    a.array_new = array_new;
    a.gchandle_new_weakref = gchandle_new_weakref;
    a.gchandle_get_target = gchandle_get_target;
    a.gchandle_free = gchandle_free;
    a.gchandle_new = gchandle_new;
    a.object_new = object_new;
    a.value_box = value_box;
    a.get_corlib = g.mono_get_corlib;
    a.class_from_name = g.mono_class_from_name;
    a.class_is_assignable_from = class_is_assignable_from;
    a.free = release;
    return a;
}

class MonoEngine final : public Engine {
public:
    const char* name() const override { return "Mono"; }

    std::vector<void*> images() override {
        std::vector<void*> out;
        g.mono_assembly_foreach([](void* assembly, void* list) {
            void* image = g.mono_assembly_get_image(assembly);
            if (!image || (g.mono_image_is_dynamic && g.mono_image_is_dynamic(image)) || str(g.mono_image_get_name(image)).starts_with(mono::kAssemblyPrefix)) return;
            static_cast<std::vector<void*>*>(list)->push_back(image);
        }, &out);
        // The order they were loaded in is not useful to anyone.
        std::sort(out.begin(), out.end(), [](void* a, void* b) { return std::string_view(image_get_name(a)) < std::string_view(image_get_name(b)); });
        out.erase(std::unique(out.begin(), out.end()), out.end());
        return out;
    }

    bool has_code(void* m) override {
        return !(g.mono_method_get_flags(m, nullptr) & kMethodAbstract) && !is_generic(m) && !is_open(g.mono_method_get_class(m));
    }
    void* known_code(void*) override { return nullptr; }  // finding out would compile it

    void* code(void* m, std::string& error) override {
        std::uint32_t how = 0;
        const std::uint32_t flags = g.mono_method_get_flags(m, &how);
        void* cls = g.mono_method_get_class(m);
        const auto refuse = [&](const char* why) { error = why; return static_cast<void*>(nullptr); };
        if (flags & kMethodAbstract) return refuse(tr("This method has no executable code", "该方法没有可执行的代码"));
        if (is_generic(m) || is_open(cls)) return refuse(tr("Generic methods have no code of their own and cannot be monitored", "泛型方法没有自己的代码，不能监听"));
        if ((how & kRuntimeCode) == kRuntimeCode) return refuse(tr("Methods of delegates cannot be monitored", "委托自带的方法不能监听"));
        // Mono may share the code between type arguments, and then passes in a register which ones they are.
        if (g.mono_type_get_type(g.mono_class_get_type(cls)) == kGenericInstance && ((flags & kMethodStatic) || g.mono_class_is_valuetype(cls)))
            return refuse(tr("Static methods and structs with type arguments cannot be monitored", "带类型参数的静态方法和结构体不能监听"));
        // Unlike mono_compile_method, this reports problems as exceptions.
        static void* const prepare = runtime_helper("PrepareMethod", "System.RuntimeMethodHandle");
        if (prepare) {
            void* handle = m;  // all that a RuntimeMethodHandle contains
            void* args[] = {&handle};
            void* exc = nullptr;
            g.mono_runtime_invoke(prepare, nullptr, args, &exc);
            if (exc) return refuse(first_line(exc).c_str());
        }
        return g.mono_compile_method(m);
    }

    hook::MakeDetour detour(void* method) override {
        return [method](const hook::Detour& d, std::string& error) -> void* {
            g.mono_add_internal_call(mono::kEnterCall, d.enter);
            g.mono_add_internal_call(mono::kLeaveCall, d.leave);
            mono::Shape shape;
            std::vector<void*> classes;  // what shape.structs are copies of
            void* signature = g.mono_method_signature(method);
            // Mono puts the pointer for a returned struct behind `this`, and also behind a first argument that is an
            // object. Declaring `this` as an object therefore works for structs as well, where it is a plain pointer.
            if (!(g.mono_method_get_flags(method, nullptr) & kMethodStatic)) shape.parameters.push_back({mono::kObject});
            for (std::uint32_t i = 0, n = g.mono_signature_get_param_count(signature); i < n; ++i) shape.parameters.push_back(plain(parameter(signature, i), shape, classes));
            shape.result = plain(g.mono_signature_get_return_type(signature), shape, classes);
            for (int attempt = 0; attempt < 2; ++attempt) {
                void* image = load_image(shape, d);
                if (!image) break;
                bool same = true;
                for (size_t i = 0; i < classes.size(); ++i) {
                    if (same_layout(classes[i], g.mono_class_get(image, mono::struct_token(i)))) continue;
                    same = false;
                    shape.structs[i].exact = true;
                }
                if (!same) continue;
                if (void* made = g.mono_get_method(image, mono::kFunctionToken, nullptr)) return g.mono_compile_method(made);
                break;
            }
            error = tr("The hook could not be made", "无法生成挂钩");
            return nullptr;
        };
    }

    // The methods above our own, without Mono's adapters. Null stands for the engine.
    std::vector<const void*> callers(const hook::Frame&) override {
        struct Walk {
            bool inside = false;
            std::vector<const void*> found;
        } walk;
        g.mono_stack_walk_no_il([](void* m, std::int32_t, std::int32_t, Bool managed, void* data) -> Bool {
            auto& w = *static_cast<Walk*>(data);
            if (!m) return false;
            const std::string_view method = g.mono_method_get_name(m);
            if (method == mono::kFunctionName) w.inside = true;  // also those of other monitored calls around this one
            else if (w.inside && method.starts_with("runtime_invoke")) w.found.push_back(nullptr);
            else if (w.inside && managed) w.found.push_back(m);
            return w.found.size() >= 100;
        }, &walk);
        return std::move(walk.found);
    }

    std::vector<std::string> describe_callers(const std::vector<const void*>& callers) override {
        const std::string engine = tr("the engine", "引擎");
        std::vector<std::string> out;
        for (const void* m : callers) {
            void* const method = const_cast<void*>(m);
            if (m) out.push_back(str(g.mono_class_get_name(g.mono_method_get_class(method))) + "." + str(g.mono_method_get_name(method)));
            else if (out.empty() || out.back() != engine) out.push_back(engine);
        }
        if (out.empty()) out.push_back(engine);
        return out;
    }

    void store_reference(void* owner, void** at, void* value) override { g.mono_gc_wbarrier_set_arrayref(owner, at, value); }
    std::uint32_t type_attributes(void* type) override { return load<std::uint16_t>(static_cast<const std::uint8_t*>(type) + sizeof(void*)); }  // MonoType::attrs

    // "Namespace.Class::Method". Mono can only look it up by the C# method that stands for it.
    void* engine_function(const char* full_name) override {
        const std::string text = full_name;
        const size_t colons = text.find("::"), dot = text.rfind('.', colons);
        if (colons == text.npos || dot == text.npos) return nullptr;
        const std::string space = text.substr(0, dot), cls = text.substr(dot + 1, colons - dot - 1), method = text.substr(colons + 2);
        for (void* image : images()) {
            void* iter = nullptr;
            void* c = g.mono_class_from_name(image, space.c_str(), cls.c_str());
            while (void* m = c ? g.mono_class_get_methods(c, &iter) : nullptr) {
                std::uint32_t how = 0;
                g.mono_method_get_flags(m, &how);
                if ((how & kInternalCall) && method == g.mono_method_get_name(m)) return g.mono_lookup_internal_call(m);
            }
        }
        return nullptr;
    }

private:
    static std::string first_line(void* exc) {
        char text[1024] = {};
        format_exception(exc, text, sizeof(text) - 1);
        const std::string s = text;
        return s.substr(0, s.find_first_of("\r\n"));
    }

    static bool is_instance(void* field) { return !(g.mono_field_get_flags(field) & kFieldStatic); }

    // How a detour declares a type: whatever Mono passes in the same way.
    static mono::Type plain(void* type, mono::Shape& shape, std::vector<void*>& classes) {
        constexpr int kLastPrimitive = 0x0D, kPointer = 0x0F, kNativeUint = 0x19, kFunction = 0x1B, kTypedReference = 0x16;
        const int kind = g.mono_type_get_type(type);
        if (kind == kPointer || kind == kFunction || type_name(type).ends_with("&")) return {mono::kNativeInt};
        if (kind <= kLastPrimitive || kind == mono::kNativeInt || kind == kNativeUint) return {static_cast<std::uint8_t>(kind)};
        if (kind == kTypedReference) return {static_cast<std::uint8_t>(kind)};
        void* cls = g.mono_class_from_mono_type(type);
        if (!g.mono_class_is_valuetype(cls)) return {mono::kObject};
        if (g.mono_class_is_enum(cls)) return plain(g.mono_class_enum_basetype(cls), shape, classes);
        const auto known = std::find(classes.begin(), classes.end(), cls);
        const mono::Type result{mono::kValueType, static_cast<std::uint32_t>(known - classes.begin())};
        if (known != classes.end()) return result;
        classes.push_back(cls);
        shape.structs.emplace_back();
        mono::Struct s;
        s.layout = g.mono_class_get_flags(cls) & kTypeLayout;
        s.size = static_cast<std::uint32_t>(g.mono_class_value_size(cls, &s.align));
        s.exact = s.layout == 0x10;
        void* iter = nullptr;
        while (void* f = g.mono_class_get_fields(cls, &iter))
            if (is_instance(f)) s.fields.push_back({plain(g.mono_field_get_type(f), shape, classes), g.mono_field_get_offset(f) - static_cast<std::uint32_t>(2 * sizeof(void*))});
        shape.structs[result.index] = std::move(s);
        return result;
    }

    static bool same_layout(void* a, void* b) {
        std::uint32_t align_a = 0, align_b = 0;
        if (!b || g.mono_class_value_size(a, &align_a) != g.mono_class_value_size(b, &align_b)) return false;
        void *iter_a = nullptr, *iter_b = nullptr;
        for (;;) {
            void* f = g.mono_class_get_fields(a, &iter_a);
            while (f && !is_instance(f)) f = g.mono_class_get_fields(a, &iter_a);
            void* copy = g.mono_class_get_fields(b, &iter_b);
            if (!f || !copy) return !f && !copy;
            if (g.mono_field_get_offset(f) != g.mono_field_get_offset(copy)) return false;
        }
    }

    // Mono never unloads these. A call may still be in progress in one that is no longer used.
    static void* load_image(const mono::Shape& shape, const hook::Detour& d) {
        static std::atomic<unsigned> count{0};
        // The agent can be loaded again after it was removed, and names must not repeat.
        const std::string name = mono::kAssemblyPrefix + std::to_string(GetTickCount64()) + "." + std::to_string(++count);
        const std::vector<std::uint8_t> file = mono::write_detour(name, shape, d.hook, d.original);
        int status = 0;
        void* image = g.mono_image_open_from_data_full(file.data(), static_cast<std::uint32_t>(file.size()), true, &status, false);
        void* assembly = image ? g.mono_assembly_load_from_full(image, name.c_str(), &status, false) : nullptr;
        return assembly ? g.mono_assembly_get_image(assembly) : nullptr;
    }
};

}  // namespace

std::unique_ptr<IRuntime> create_mono_runtime(std::string& error) {
    HMODULE module = nullptr;
    for (const wchar_t* file : {L"mono-2.0-bdwgc.dll", L"mono-2.0-sgen.dll", L"mono-2.0-boehm.dll", L"mono.dll"})
        if (!module) module = GetModuleHandleW(file);
    if (!module) {
        error = tr("Neither IL2CPP nor Mono was found: not a Unity game, or it is still starting", "既没有找到 IL2CPP 也没有找到 Mono：不是 Unity 游戏，或游戏还没启动完");
        return nullptr;
    }
#define X(ret, name, args)                                                           \
    g.name = reinterpret_cast<ret(__cdecl*) args>(GetProcAddress(module, #name));    \
    if (!g.name) {                                                                   \
        error = tr("Missing export ", "缺少导出函数 ") + std::string(#name);                \
        return nullptr;                                                              \
    }
    LENS_MONO_API(X)
#undef X
#define FIND(name) g.name = reinterpret_cast<decltype(g.name)>(reinterpret_cast<void*>(GetProcAddress(module, #name)))
    FIND(mono_image_is_dynamic);
    FIND(mono_class_is_generic);
    FIND(mono_unity_class_is_open_constructed_type);
    FIND(unity_mono_method_is_generic);
    FIND(mono_gchandle_new_v2);
    FIND(mono_gchandle_new_weakref_v2);
    FIND(mono_gchandle_get_target_v2);
    FIND(mono_gchandle_free_v2);
#undef FIND
    if (!g.mono_get_root_domain()) {
        error = tr("Mono is not initialized yet", "Mono 尚未初始化");
        return nullptr;
    }
    return make_managed_runtime(make_api(), std::make_unique<MonoEngine>());
}

}  // namespace lens
