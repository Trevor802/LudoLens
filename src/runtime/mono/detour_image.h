#pragma once

#include <cstdint>
#include <string>
#include <vector>

// Writes a .NET assembly that contains one function: the stand-in for a hooked method, see hook/hook.h, "Detour".
// Mono compiles it, so exceptions and stack traces pass through it like through any other method. Games often come
// without a working System.Reflection.Emit, so that cannot be used to make it.
namespace lens::mono {

struct Type {
    std::uint8_t element = 0;  // ELEMENT_TYPE_...; references are objects, pointers are native ints
    std::uint32_t index = 0;   // for structs: into Shape::structs
};

// The assembly defines its own copy of each struct, because the original may be private, generic or hard to refer to.
struct Struct {
    struct Field {
        Type type;
        std::uint32_t offset;
    };
    std::vector<Field> fields;
    std::uint32_t layout = 0;  // the layout bits of the class's flags
    std::uint32_t size = 0, align = 0;
    bool exact = false;  // state offsets and size instead of leaving them to Mono
};

struct Shape {
    std::vector<Struct> structs;
    std::vector<Type> parameters;  // including `this`
    Type result;
};

// The functions to report to are internal calls, which have to be registered under these names. Mono keeps track of
// where managed code was left for those. For a plain call to an address older versions do not, and then see no stack.
constexpr const char *kEnterCall = "LudoLens.Hook::Enter", *kLeaveCall = "LudoLens.Hook::Leave";

constexpr std::uint8_t kVoid = 0x01, kValueType = 0x11, kNativeInt = 0x18, kObject = 0x1C;
constexpr const char* kFunctionName = "LudoLens detour";
constexpr const char* kAssemblyPrefix = "LudoLens.Hook.";
constexpr std::uint32_t kFunctionToken = 0x06000001;
constexpr std::uint32_t struct_token(std::size_t index) { return 0x02000003 + static_cast<std::uint32_t>(index); }

std::vector<std::uint8_t> write_detour(const std::string& assembly, const Shape& shape, const void* hook, void* const* original);

}  // namespace lens::mono
