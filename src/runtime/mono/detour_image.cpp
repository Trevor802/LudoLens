#include "runtime/mono/detour_image.h"

#include <algorithm>
#include <array>

// The format is described in ECMA-335, partition II, sections 22 to 25.
namespace lens::mono {
namespace {

struct Bytes : std::vector<std::uint8_t> {
    void u8(std::uint32_t v) { push_back(static_cast<std::uint8_t>(v)); }
    void u16(std::uint32_t v) { u8(v), u8(v >> 8); }
    void u32(std::uint32_t v) { u16(v), u16(v >> 16); }
    void u64(std::uint64_t v) { u32(static_cast<std::uint32_t>(v)), u32(static_cast<std::uint32_t>(v >> 32)); }
    void add(const Bytes& b) { insert(end(), b.begin(), b.end()); }
    void text(const std::string& s, std::size_t length) {
        for (std::size_t i = 0; i < length; ++i) u8(i < s.size() ? s[i] : 0);
    }
    void align(std::size_t to) {
        while (size() % to) u8(0);
    }
    void packed(std::uint32_t v) {  // "compressed" unsigned integer
        if (v < 0x80) return u8(v);
        if (v < 0x4000) return u8(0x80 | v >> 8), u8(v);
        u8(0xC0 | v >> 24), u8(v >> 16), u8(v >> 8), u8(v);
    }
};

struct Heaps {
    Bytes strings, blobs;
    Heaps() { strings.u8(0), blobs.u8(0); }
    std::uint32_t string(const std::string& s) {
        const auto at = static_cast<std::uint32_t>(strings.size());
        strings.text(s, s.size() + 1);
        return at;
    }
    std::uint32_t blob(const Bytes& b) {
        const auto at = static_cast<std::uint32_t>(blobs.size());
        blobs.packed(static_cast<std::uint32_t>(b.size()));
        blobs.add(b);
        return at;
    }
};

void put(Bytes& out, const Type& t) {
    out.u8(t.element);
    if (t.element == kValueType) out.packed((struct_token(t.index) & 0xFFFFFF) << 2);
}

Bytes signature(const Shape& s) {
    Bytes b;
    b.u8(0x00);  // static, managed
    b.packed(static_cast<std::uint32_t>(s.parameters.size()));
    put(b, s.result);
    for (const Type& p : s.parameters) put(b, p);
    return b;
}

constexpr std::uint32_t kManagedCall = 0x11000001, kLocals = 0x11000002, kEnter = 0x06000002, kLeave = 0x06000003;

struct Code : Bytes {
    void number(std::uint32_t v) { u8(0x20), u32(v); }                                                     // ldc.i4
    void pointer(const void* p) { u8(0x21), u64(reinterpret_cast<std::uintptr_t>(p)), u8(0xD3); }          // ldc.i8, conv.i
};

// Local 0 is the array of places, local 1 the result.
Code function(const Shape& s, const void* hook, const void* original) {
    constexpr std::uint32_t word = sizeof(void*);
    const auto count = static_cast<std::uint32_t>(s.parameters.size());
    const bool returns = s.result.element != kVoid;
    Code il;
    il.number((count + 1) * word);
    il.u8(0xE0), il.u16(0x0FFE), il.u8(0x0A);  // conv.u, localloc, stloc.0
    for (std::uint32_t i = 0; i < count + returns; ++i) {
        il.u8(0x06), il.number(i * word), il.u8(0x58);   // ldloc.0, add
        if (i < count) il.u16(0x0AFE), il.u16(i);        // ldarga
        else il.u8(0x12), il.u8(1);                      // ldloca.s
        il.u8(0xE0), il.u8(0xDF);                        // conv.u, stind.i
    }
    il.pointer(hook), il.u8(0x06), il.pointer(nullptr), il.u8(0x28), il.u32(kEnter);  // call
    for (std::uint32_t i = 0; i < count; ++i) il.u16(0x09FE), il.u16(i);  // ldarg
    il.pointer(original), il.u8(0x4D), il.u8(0x29), il.u32(kManagedCall);  // ldind.i, calli
    if (returns) il.u8(0x0B);                                             // stloc.1
    il.pointer(hook), il.u8(0x06), il.u8(0x06), il.u8(0x28), il.u32(kLeave);
    if (returns) il.u8(0x07);  // ldloc.1
    il.u8(0x2A);               // ret
    return il;
}

}  // namespace

std::vector<std::uint8_t> write_detour(const std::string& assembly, const Shape& shape, const void* hook, void* const* original) {
    constexpr std::uint32_t kRva = 0x2000, kRaw = 0x200, kCliHeader = 72;
    Heaps heaps;
    const Bytes call = signature(shape);
    Bytes report, locals, token;
    for (int b : {0x00, 3, int(kVoid), int(kNativeInt), int(kNativeInt), int(kNativeInt)}) report.u8(b);
    locals.u8(0x07), locals.u8(shape.result.element == kVoid ? 1 : 2), locals.u8(kNativeInt);
    if (shape.result.element != kVoid) put(locals, shape.result);
    for (int b : {0xB7, 0x7A, 0x5C, 0x56, 0x19, 0x34, 0xE0, 0x89}) token.u8(b);

    // ---- The section: header, code, metadata ----
    Bytes section;
    section.resize(kCliHeader);
    const auto code_at = static_cast<std::uint32_t>(section.size());
    const Code il = function(shape, hook, original);
    section.u16(0x3013), section.u16(static_cast<std::uint32_t>(shape.parameters.size()) + 5);  // fat, locals start as 0
    section.u32(static_cast<std::uint32_t>(il.size())), section.u32(kLocals);
    section.add(il);
    section.align(4);

    std::array<Bytes, 64> tables;
    std::array<std::uint32_t, 64> rows{};
    const auto row = [&](int table) -> Bytes& { return ++rows[table], tables[table]; };
    const auto define = [&](std::uint32_t flags, const std::string& name, std::uint32_t space, std::uint32_t base, std::uint32_t method) {
        Bytes& t = row(0x02);
        t.u32(flags), t.u16(heaps.string(name)), t.u16(space), t.u16(base), t.u16(rows[0x04] + 1), t.u16(method);
    };
    Bytes& module = row(0x00);
    module.u16(0), module.u16(heaps.string(assembly + ".dll")), module.u16(1), module.u16(0), module.u16(0);
    const std::uint32_t system = heaps.string("System");
    for (const char* name : {"Object", "ValueType"}) {
        Bytes& t = row(0x01);
        t.u16(1 << 2 | 2), t.u16(heaps.string(name)), t.u16(system);  // in the first AssemblyRef
    }
    constexpr std::uint32_t object = 1 << 2 | 1, value_type = 2 << 2 | 1;
    define(0, "<Module>", 0, 0, 1);
    define(0x00000181, "Hook", heaps.string("LudoLens"), object, 1);  // public abstract sealed
    const std::uint32_t field_name = heaps.string("f");
    for (std::size_t i = 0; i < shape.structs.size(); ++i) {
        const Struct& s = shape.structs[i];
        define(0x00000101 | (s.exact ? 0x10 : s.layout), "S" + std::to_string(i), 0, value_type, 4);
        if (s.exact) {
            Bytes& t = row(0x0F);
            t.u16(s.align), t.u32(s.size), t.u16(rows[0x02]);
        }
        for (const Struct::Field& f : s.fields) {
            Bytes sig;
            sig.u8(0x06), put(sig, f.type);
            Bytes& t = row(0x04);
            t.u16(0x0006), t.u16(field_name), t.u16(heaps.blob(sig));
            if (s.exact) {
                Bytes& at = row(0x10);
                at.u32(f.offset), at.u16(rows[0x04]);
            }
        }
    }
    const std::uint32_t call_blob = heaps.blob(call);
    const std::uint32_t report_blob = heaps.blob(report);
    Bytes& method = row(0x06);
    method.u32(kRva + code_at), method.u16(0), method.u16(0x0016), method.u16(heaps.string(kFunctionName)), method.u16(call_blob), method.u16(1);  // public static
    for (const char* name : {"Enter", "Leave"}) {
        Bytes& t = row(0x06);
        t.u32(0), t.u16(0x1000), t.u16(0x0016), t.u16(heaps.string(name)), t.u16(report_blob), t.u16(1);  // InternalCall
    }
    for (const std::uint32_t blob : {call_blob, heaps.blob(locals)}) row(0x11).u16(blob);
    Bytes& self = row(0x20);
    self.u32(0x8004), self.u16(1), self.u16(0), self.u16(0), self.u16(0), self.u32(0), self.u16(0), self.u16(heaps.string(assembly)), self.u16(0);
    Bytes& core = row(0x23);
    core.u16(4), core.u16(0), core.u16(0), core.u16(0), core.u32(0), core.u16(heaps.blob(token)), core.u16(heaps.string("mscorlib")), core.u16(0), core.u16(0);

    Bytes stream;
    std::uint64_t present = 0;
    for (int i = 0; i < 64; ++i) present |= std::uint64_t(rows[i] != 0) << i;
    stream.u32(0), stream.u8(2), stream.u8(0), stream.u8(0), stream.u8(1), stream.u64(present), stream.u64(0x16003301FA00);
    for (const std::uint32_t n : rows)
        if (n) stream.u32(n);
    for (const Bytes& t : tables) stream.add(t);
    stream.align(4), heaps.strings.align(4), heaps.blobs.align(4);
    Bytes guid;
    for (std::size_t i = 0; i < 16; ++i) guid.u8(i < assembly.size() ? assembly[assembly.size() - 1 - i] : 0x55);

    const std::string version = "v4.0.30319";
    const std::pair<const char*, const Bytes*> streams[] = {{"#~", &stream}, {"#Strings", &heaps.strings}, {"#GUID", &guid}, {"#Blob", &heaps.blobs}};
    Bytes metadata;
    metadata.u32(0x424A5342), metadata.u16(1), metadata.u16(1), metadata.u32(0), metadata.u32(12), metadata.text(version, 12);
    metadata.u16(0), metadata.u16(4);
    const auto padded = [](const char* name) { return (std::string(name).size() + 4) / 4 * 4; };
    std::size_t at = metadata.size();
    for (const auto& [name, data] : streams) at += 8 + padded(name);
    for (const auto& [name, data] : streams) {
        metadata.u32(static_cast<std::uint32_t>(at)), metadata.u32(static_cast<std::uint32_t>(data->size())), metadata.text(name, padded(name));
        at += data->size();
    }
    for (const auto& [name, data] : streams) metadata.add(*data);

    Bytes cli;
    cli.u32(kCliHeader), cli.u16(2), cli.u16(5), cli.u32(kRva + static_cast<std::uint32_t>(section.size())), cli.u32(static_cast<std::uint32_t>(metadata.size()));
    cli.u32(1), cli.u32(0);  // only IL, no entry point
    cli.resize(kCliHeader);
    std::copy(cli.begin(), cli.end(), section.begin());
    section.add(metadata);
    const auto used = static_cast<std::uint32_t>(section.size());
    section.align(0x200);

    // ---- The file around it ----
    Bytes file;
    file.u16(0x5A4D), file.resize(60), file.u32(0x80), file.resize(0x80);
    file.u32(0x4550), file.u16(0x014C), file.u16(1), file.u32(0), file.u32(0), file.u32(0), file.u16(0xE0), file.u16(0x2102);  // a DLL
    file.u16(0x010B), file.u16(8), file.u32(static_cast<std::uint32_t>(section.size())), file.u32(0), file.u32(0), file.u32(0), file.u32(kRva), file.u32(0x4000);
    file.u32(0x400000), file.u32(0x2000), file.u32(0x200), file.u16(4), file.u16(0), file.u16(0), file.u16(0), file.u16(4), file.u16(0), file.u32(0);
    file.u32(kRva + ((used + 0x1FFF) & ~0x1FFFu)), file.u32(kRaw), file.u32(0), file.u16(3), file.u16(0x8540);
    file.u32(0x100000), file.u32(0x1000), file.u32(0x100000), file.u32(0x1000), file.u32(0), file.u32(16);
    for (int i = 0; i < 16; ++i) file.u32(i == 14 ? kRva : 0), file.u32(i == 14 ? kCliHeader : 0);
    file.text(".text", 8), file.u32(used), file.u32(kRva), file.u32(static_cast<std::uint32_t>(section.size())), file.u32(kRaw);
    file.u32(0), file.u32(0), file.u32(0), file.u32(0x60000020);
    file.resize(kRaw);
    file.add(section);
    return file;
}

}  // namespace lens::mono
