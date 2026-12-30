#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

// Observes calls to native functions without knowing their type at compile time.
//
// Gum patches the function's entry and relocates what it overwrote. Everything else is a small stub
// generated here that *calls* the original, instead of Gum's listeners, which swap the return address:
// on x64 a C++ exception (that is, any managed exception) passing such a frame would crash the game.
//
// Mono unwinds its own way and knows only code it compiled itself, so there the runtime supplies a function,
// made by Mono, that does the work of the stub.
namespace lens::hook {

// How a value travels through the calling convention.
struct Shape {
    std::size_t size = sizeof(void*);
    bool real = false;  // a bare float or double; structs of floats do not count
    bool operator==(const Shape&) const = default;
};

struct Signature {
    std::vector<Shape> args;
    bool returns = false;
    Shape result;
    bool operator==(const Signature&) const = default;
};

struct Result {  // filled by the stub
    std::uintptr_t low, high;
    double real[2];
};

class Hook;

// What a function needs that runs in place of a hooked one. It has to
//  - put pointers to its arguments, followed by one to a variable for the result, into an array on its stack,
//  - call enter(hook, array, null),
//  - call *original with the arguments and store the result,
//  - call leave(hook, array, array) and return the result.
struct Detour {
    void* hook;
    void* enter;  // both cdecl
    void* leave;
    void** original;  // filled in later
};
using MakeDetour = std::function<void*(const Detour& detour, std::string& error)>;  // returns null on failure

// One call in progress. `result` is null on entry.
struct Frame {
    const Hook* hook;
    std::uintptr_t* slots;  // unique per call while it runs; deeper calls have lower addresses. The array of a Detour, if there is one
    std::uint8_t* vectors;  // null once the call has returned
    Result* result;

    // Both point at the bytes of the value; `scratch` may hold a converted copy.
    // On entry the argument may be overwritten, and the function receives the new value.
    void* argument(std::size_t index) const;
    const void* returned(std::uintptr_t& scratch) const;
    void set_returned(const void* value) const;  // the caller receives this instead
    // Not for a Detour.
    void* return_address() const { return reinterpret_cast<void*>(slots[-1]); }
};

using Callback = void (*)(void* user, const Frame& frame);

class Hook {
public:
    // Returns null and fills `error` when the function cannot be patched.
    // `pointer`: the target is not a function but a variable that points to one, and only this is changed. Needs a detour.
    static std::unique_ptr<Hook> install(void* target, Signature signature, void* user, Callback enter, Callback leave, std::string& error,
                                         const MakeDetour& detour = {}, bool pointer = false);
    ~Hook();  // implies remove(); no thread may still be inside a call
    Hook(const Hook&) = delete;

    void remove();  // new calls go straight to the function; calls in progress still finish through us

private:
    friend struct Frame;
    Hook() = default;
    bool build_stub();
    bool use_detour(void* function);
    static void __cdecl on_enter(Hook* self, std::uintptr_t* slots, std::uint8_t* vectors);
    static void __cdecl on_leave(Hook* self, std::uintptr_t* slots, Result* result);

    void* target_ = nullptr;
    void* original_ = nullptr;
    void* stub_ = nullptr;
    void* user_ = nullptr;
    Callback enter_ = nullptr, leave_ = nullptr;
    Signature signature_;
    std::vector<std::size_t> offsets_;  // first slot of each argument
    std::size_t slot_count_ = 0;
    bool active_ = false;
    bool detour_ = false;
    bool pointer_ = false;
};

// Puts a function of ours, of the same type, in the place of another one.
class Replacement {
public:
    // Null on failure. `original` is filled in before the first call can arrive.
    static std::unique_ptr<Replacement> install(void* target, void* function, void** original);
    ~Replacement();  // calls in progress still finish
    Replacement(const Replacement&) = delete;

private:
    Replacement() = default;
    void* target_ = nullptr;
};

// Gum is shared by hooks and scripts: every startup needs its shutdown, and the last one ends Gum.
// By then all hooks must have been removed and all scripts unloaded.
void startup();
void shutdown();

}  // namespace lens::hook
