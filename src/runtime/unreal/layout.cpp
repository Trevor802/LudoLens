#include "runtime/unreal/layout.h"

#include <windows.h>

#include <algorithm>
#include <functional>
#include <map>
#include <set>
#include <string_view>
#include <mutex>
#include <vector>

#include "common/language.h"

namespace lens::unreal {
namespace {

constexpr std::size_t P = sizeof(void*);
constexpr std::int32_t kNamesPerChunk = 16384, kObjectsPerChunk = 65536;
constexpr std::size_t kNameBlocks = 8192;

struct Section {
    const std::uint8_t* begin;
    std::size_t size;
    DWORD flags;
};

std::vector<Section> sections() {
    std::vector<Section> out;
    const auto* base = reinterpret_cast<const std::uint8_t*>(GetModuleHandleW(nullptr));
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
    const auto* s = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i) out.push_back({base + s[i].VirtualAddress, s[i].Misc.VirtualSize, s[i].Characteristics});
    return out;
}

template <class T> bool valid_pointer(T p) { return reinterpret_cast<std::uintptr_t>(p) % 4 == 0; }

}  // namespace

bool copy(const void* from, void* to, std::size_t bytes) {
    __try {
        memcpy(to, from, bytes);
        return true;
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return false;
    }
}

// Readable memory. Most of what is tried during the search is no pointer at all, and faults are slow.
class Regions {
public:
    Regions() {
        MEMORY_BASIC_INFORMATION m;
        for (const std::uint8_t* at = nullptr; VirtualQuery(at, &m, sizeof(m)); at = static_cast<const std::uint8_t*>(m.BaseAddress) + m.RegionSize) {
            const std::uintptr_t from = reinterpret_cast<std::uintptr_t>(m.BaseAddress), to = from + m.RegionSize;
            if (m.State == MEM_COMMIT && !(m.Protect & (PAGE_GUARD | PAGE_NOACCESS))) {
                if (!list_.empty() && list_.rbegin()->second == from) list_.rbegin()->second = to;
                else list_.emplace(from, to);
            }
            if (to <= from) break;
        }
    }
    bool readable(const void* p, std::size_t bytes) const {
        const auto at = reinterpret_cast<std::uintptr_t>(p);
        const auto it = list_.upper_bound(at);
        return p && it != list_.begin() && std::prev(it)->second - at >= bytes && std::prev(it)->second > at;
    }

private:
    std::map<std::uintptr_t, std::uintptr_t> list_;
};

std::string Tables::find() {
    const Regions regions;
    const char* missing = !find_names(regions) && !find_name_pool(regions) ? "names" : !find_objects(regions) ? "objects" : find_layout(regions);
    if (!missing) return {};
    return std::string(tr("Cannot read this game's Unreal data (", "无法读取这个虚幻引擎游戏的数据（")) + missing + tr("), engine version ", "），引擎版本 ") +
           (engine_version().empty() ? tr("unknown", "未知") : engine_version()) +
           tr(". If the game is still loading, try again at its menu.", "。如果游戏还在加载，请进入菜单后再试。");
}

// TNameEntryArray: pointers to chunks of pointers to entries, then the number of entries and of chunks.
bool Tables::find_names(const Regions& regions) {
    for (const auto& s : sections()) {
        if (!(s.flags & IMAGE_SCN_MEM_WRITE)) continue;
        for (std::size_t at = 0; at + P <= s.size; at += P) {
            const auto* table = get<const std::uint8_t*>(s.begin, at);
            if (!valid_pointer(table) || !regions.readable(table, P)) continue;
            const auto* chunk = get<const std::uint8_t*>(table);
            if (!valid_pointer(chunk) || !regions.readable(chunk, 2 * P)) continue;
            const auto *first = get<const char*>(chunk), *second = get<const char*>(chunk, P);
            if (!regions.readable(first, 32) || !regions.readable(second, 40)) continue;
            for (std::size_t text = 4; text <= 24; text += 4) {  // "None" always comes first
                if (get<std::uint32_t>(first, text) != 0x656E6F4E || get<char>(first, text + 4)) continue;
                char name[13] = {};
                if (!copy(second + text, name, 13) || std::string_view(name, 13) != std::string_view("ByteProperty", 13)) continue;
                for (const std::size_t chunks : {128, 256}) {
                    const auto count = get<std::int32_t>(table, chunks * P), used = get<std::int32_t>(table, chunks * P + 4);
                    if (count <= 0 || used <= 0 || used > static_cast<std::int32_t>(chunks) || (count + kNamesPerChunk - 1) / kNamesPerChunk != used) continue;
                    names_ = table;
                    name_count_ = count;
                    entry_text_ = text;
                    return true;
                }
            }
        }
    }
    return false;
}

// FNamePool: pointers to blocks of entries, each a header with the length and then the text without an end. A name
// is the number of its block and its place there.
bool Tables::find_name_pool(const Regions& regions) {
    for (const auto& s : sections()) {
        if (!(s.flags & IMAGE_SCN_MEM_WRITE)) continue;
        for (std::size_t at = 0; at + P <= s.size; at += P) {
            const auto* block = get<const std::uint8_t*>(s.begin, at);
            if (!valid_pointer(block) || !regions.readable(block, 64)) continue;
            for (const std::size_t text : {2, 6}) {  // games that keep the case of names have a number first
                if (get<std::uint32_t>(block, text) != 0x656E6F4E) continue;
                const std::size_t unit = text == 2 ? 2 : 4, second = (text + 4 + unit - 1) / unit * unit;
                char name[12] = {};
                if (!copy(block + second + text, name, 12) || std::string_view(name, 12) != "ByteProperty") continue;
                names_ = s.begin + at;
                entry_text_ = text;
                pool_ = true;
                return true;
            }
        }
    }
    return false;
}

const std::string& Tables::entry(std::int32_t index) const {
    static const std::string none = "?";
    static std::mutex mutex;  // monitored calls may come from any thread; the strings themselves stay where they are
    const std::lock_guard lock(mutex);
    if (const auto it = known_.find(index); it != known_.end()) return it->second;
    if (pool_) {
        const auto id = static_cast<std::uint32_t>(index);
        if (id >> 16 >= kNameBlocks) return none;
        const auto* e = get<const std::uint8_t*>(names_, (id >> 16) * P);
        if (!e) return none;
        e += static_cast<std::size_t>(id & 0xFFFF) * (entry_text_ == 2 ? 2 : 4);
        const auto header = get<std::uint16_t>(e, entry_text_ - 2);
        const std::size_t length = header >> (entry_text_ == 2 ? 6 : 1);
        if (!length || length > 1024) return none;
        std::string out(length, '\0');
        if (header & 1) {
            std::wstring wide(length, L'\0');
            if (!copy(e + entry_text_, wide.data(), length * 2)) return none;
            out.resize(WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(length), nullptr, 0, nullptr, nullptr));
            WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(length), out.data(), static_cast<int>(out.size()), nullptr, nullptr);
        } else if (!copy(e + entry_text_, out.data(), length) || std::any_of(out.begin(), out.end(), [](char c) { return static_cast<unsigned char>(c) < 32; })) {
            return none;  // not the start of an entry
        }
        return known_.emplace(index, std::move(out)).first->second;
    }
    // The table grows while the game runs.
    if (index < 0 || (index >= name_count_ && index / kNamesPerChunk >= 128)) return none;
    const void* e = get<const void*>(get<const void*>(names_, index / kNamesPerChunk * P), index % kNamesPerChunk * P);
    const auto id = get<std::int32_t>(e);  // the lowest bit tells wide characters
    if (!e || (id >> 1) != index) return none;
    std::string out;
    if (id & 1) {
        std::wstring wide;
        for (std::size_t i = 0; i < 1024; ++i) {
            const auto c = get<wchar_t>(e, entry_text_ + i * 2);
            if (!c) break;
            wide += c;
        }
        out.resize(WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr));
        WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), static_cast<int>(out.size()), nullptr, nullptr);
    } else {
        for (std::size_t i = 0; i < 1024; ++i) {
            const auto c = get<char>(e, entry_text_ + i);
            if (!c) break;
            out += c;
        }
    }
    return known_.emplace(index, std::move(out)).first->second;
}

std::string Tables::text(Name name) const {
    std::string out = entry(name.index);
    return name.number > 0 ? out + "_" + std::to_string(name.number - 1) : out;
}

// FFixedUObjectArray: a pointer to the items, their maximum and their number. Since 4.20 FChunkedFixedUObjectArray:
// pointers to chunks of items, items allocated early, maximum and number of items, then of chunks.
// Each object knows its place in it.
bool Tables::find_objects(const Regions& regions) {
    const auto fits = [&](const std::uint8_t* items, std::int32_t count, std::size_t size) {
        if (size % P || !valid_pointer(items) || !regions.readable(items, static_cast<std::size_t>(count) * size)) return false;
        int right = 0;
        for (int i = 0; i < 500; ++i) {
            const auto* object = get<const std::uint8_t*>(items, i * size);
            if (!object) continue;
            if (!regions.readable(object, Layout::object_size) || get<std::int32_t>(object, Layout::index) != i) return false;
            ++right;
        }
        return right >= 100;
    };
    for (const auto& s : sections()) {
        if (!(s.flags & IMAGE_SCN_MEM_WRITE)) continue;
        for (std::size_t at = 0; at + 2 * P + 16 <= s.size; at += P) {
            const auto* first = get<const std::uint8_t*>(s.begin, at);
            if (!first || !valid_pointer(first)) continue;
            for (const bool chunked : {false, true}) {
                const std::size_t numbers = at + (chunked ? 2 * P : P);
                const auto most = get<std::int32_t>(s.begin, numbers), count = get<std::int32_t>(s.begin, numbers + 4);
                if (count < 1000 || count > most || most > 1 << 26) continue;
                if (chunked && (get<std::int32_t>(s.begin, numbers + 12) != (count + kObjectsPerChunk - 1) / kObjectsPerChunk || !regions.readable(first, P))) continue;
                const auto* items = chunked ? get<const std::uint8_t*>(first) : first;
                for (const std::size_t size : {P + 8, P + 12, P + 16}) {
                    if (!fits(items, chunked ? std::min(count, kObjectsPerChunk) : count, size)) continue;
                    objects_ = s.begin + at;
                    chunked_ = chunked;
                    item_size_ = size;
                    return true;
                }
            }
        }
    }
    return false;
}

std::size_t Tables::object_count() const { return static_cast<std::size_t>(std::max(0, get<std::int32_t>(objects_, (chunked_ ? 2 * P : P) + 4))); }
const std::uint8_t* Tables::item(std::size_t i) const {
    if (i >= object_count()) return nullptr;
    const auto* items = get<const std::uint8_t*>(objects_);
    if (chunked_) items = get<const std::uint8_t*>(items, i / kObjectsPerChunk * P), i %= kObjectsPerChunk;
    return items ? items + i * item_size_ : nullptr;
}
const void* Tables::object(std::size_t i) const { return get<const void*>(item(i)); }
const void* Tables::object_with_serial(std::size_t i, std::int32_t wanted) const {
    return item(i) && serial(i) == wanted ? get<const void*>(item(i)) : nullptr;
}
std::int32_t Tables::serial(std::size_t i) const {
    // An item is the object, its flags, since 4.12 the cluster it belongs to, and the serial number.
    const auto* it = item(i);
    return it ? get<std::int32_t>(it, item_size_ == P + 8 ? P + 4 : P + 8) : 0;
}
std::uint32_t Tables::item_flags(std::size_t i) const { return get<std::uint32_t>(item(i), P); }

const char* Tables::find_layout(const Regions& regions) {
    std::unordered_map<std::string, std::vector<const void*>> named;
    for (const char* wanted : {"Class", "Object", "Struct", "Enum", "Function", "Property", "Actor", "ActorComponent", "SceneComponent", "Vector", "Color", "X", "Y", "Z", "B",
                               "RootComponent", "Tags", "ENetRole", "K2_SetActorLocation", "K2_GetActorLocation"})
        named[wanted];
    for (std::size_t i = 0, n = object_count(); i < n; ++i)
        if (const void* o = object(i))
            if (const auto it = named.find(text(get<Name>(o, Layout::name))); it != named.end()) it->second.push_back(o);
    for (const void* o : named["Class"])
        if (get<const void*>(o, Layout::cls) == o) class_class = o;
    if (!class_class) return "Class";
    const auto cls = [&](const char* name) -> const void* {
        for (const void* o : named[name])
            if (get<const void*>(o, Layout::cls) == class_class) return o;
        return nullptr;
    };
    const auto inside = [&](const char* name, const void* outer) -> const void* {
        for (const void* o : named[name])
            if (outer && get<const void*>(o, Layout::outer) == outer) return o;
        return nullptr;
    };
    const auto of_kind = [&](const char* name, std::string_view kind) -> const void* {
        for (const void* o : named[name])
            if (text(get<Name>(get<const void*>(o, Layout::cls), Layout::name)) == kind) return o;
        return nullptr;
    };
    object_class = cls("Object"), struct_class = cls("Struct"), enum_class = cls("Enum"), function_class = cls("Function");
    property_class = cls("Property"), actor_class = cls("Actor"), component_class = cls("ActorComponent");
    const void *vector = of_kind("Vector", "ScriptStruct"), *color = of_kind("Color", "ScriptStruct"), *role = of_kind("ENetRole", "Enum");
    const void *x = inside("X", vector), *y = inside("Y", vector), *z = inside("Z", vector), *b = inside("B", color);
    const void *root = inside("RootComponent", actor_class), *tags = inside("Tags", actor_class), *scene = cls("SceneComponent");
    const void *set = inside("K2_SetActorLocation", actor_class), *location = inside("K2_GetActorLocation", actor_class);
    if (!object_class || !struct_class || !enum_class || !function_class || !actor_class || !component_class) return "classes";
    if (!vector || !color || !scene || !role || !set || !location) return "structs";

    // The first offset from `from` on where the facts hold; 0 if there is none.
    const auto where = [](std::size_t from, std::size_t step, const std::function<bool(std::size_t)>& holds) {
        for (std::size_t o = from; o < from + 160; o += step)
            if (holds(o)) return o;
        return std::size_t{0};
    };
    const auto pointer = [](const void* o, std::size_t at) { return get<const void*>(o, at); };
    const auto number = [](const void* o, std::size_t at) { return get<std::int32_t>(o, at); };
    Layout& l = layout_;
    l.fields = !x;
    if (l.fields) l.next = Layout::object_size;  // checked below, with the functions
    else if (!(l.next = where(Layout::object_size, P, [&](std::size_t o) { return pointer(x, o) == y && pointer(y, o) == z && !pointer(z, o); }))) return "UField::Next";
    const std::size_t field = l.next + P;
    if (!(l.super = where(field, P, [&](std::size_t o) { return pointer(actor_class, o) == object_class && pointer(scene, o) == component_class; }))) return "UStruct::SuperStruct";
    if (l.fields) {
        l.children = where(field, P, [&](std::size_t o) {  // only functions are left there
            const void* f = pointer(actor_class, o);
            for (int i = 0; i < 20; ++i, f = pointer(f, l.next))
                if (!f || pointer(f, Layout::cls) != function_class || pointer(f, Layout::outer) != actor_class) return false;
            return true;
        });
        if (!l.children) return "UStruct::Children";
        l.properties = where(field, P, [&](std::size_t o) {
            x = pointer(vector, o);
            if (!regions.readable(x, 64)) return false;
            for (l.field_next = 2 * P; l.field_next <= 6 * P; l.field_next += P) {
                y = pointer(x, l.field_next), z = pointer(y, l.field_next);
                if (!z || pointer(z, l.field_next)) continue;
                for (l.field_name = l.field_next + P; l.field_name <= l.field_next + 3 * P; l.field_name += P) {
                    const auto called = [&](const void* f, const char* name) { return text(get<Name>(f, l.field_name)) == name; };
                    if (called(x, "X") && called(y, "Y") && called(z, "Z")) return true;
                }
            }
            return false;
        });
        if (!l.properties) return "UStruct::ChildProperties";
        l.field_class = P;
        const auto member = [&](const void* structure, const char* name) {
            const void* f = pointer(structure, l.properties);
            for (int i = 0; f && i < 1000 && text(get<Name>(f, l.field_name)) != name; ++i) f = pointer(f, l.field_next);
            return f;
        };
        b = member(color, "B"), root = member(actor_class, "RootComponent"), tags = member(actor_class, "Tags");
    } else {
        if (!(l.children = where(field, P, [&](std::size_t o) { return pointer(vector, o) == x; }))) return "UStruct::Children";
        l.properties = l.children, l.field_class = Layout::cls, l.field_next = l.next, l.field_name = Layout::name;
    }
    if (!x || !y || !z || !b || !root || !tags || (!l.fields && !property_class)) return "properties";
    // Vectors consist of doubles since 5.0.
    int real = 0;
    l.struct_size = where(field, 4, [&](std::size_t o) {
        real = number(vector, o) / 3;
        return (number(vector, o) == 12 || number(vector, o) == 24) && number(color, o) == 4;
    });
    if (!l.struct_size) return "UStruct::PropertiesSize";
    l.large = real == 8;
    if (!(l.dim = where(l.field_name + 8, 4, [&](std::size_t o) { return number(x, o) == 1 && number(b, o) == 1 && number(x, o + 4) == real && number(b, o + 4) == 1; }))) return "UProperty::ArrayDim";
    l.element_size = l.dim + 4;
    l.property_flags = (l.element_size + 4 + 7) / 8 * 8;
    if (!(l.offset = where(l.property_flags + 8, 4, [&](std::size_t o) { return number(x, o) == 0 && number(y, o) == real && number(z, o) == 2 * real; }))) return "UProperty::Offset";
    if (!(l.data = where(l.offset + 4 + (P - 4), 4, [&](std::size_t o) { return o % P == 0 && pointer(root, o) == scene; }))) return "UObjectProperty::PropertyClass";
    // Flags came before it for a while.
    const auto is_name = [&](const void* f) {
        return regions.readable(f, l.data) && text(get<Name>(pointer(f, l.field_class), l.fields ? 0 : Layout::name)) == "NameProperty";
    };
    l.inner = is_name(pointer(tags, l.data)) ? l.data : is_name(pointer(tags, l.data + P)) ? l.data + P : 0;
    if (!l.inner) return "UArrayProperty::Inner";
    const auto role_name = [&](std::size_t o, std::size_t at) { return text(get<Name>(pointer(role, o), at)); };
    l.enum_names = where(field, P, [&](std::size_t o) {
        const auto count = number(role, o + P);
        return count >= 4 && count <= 8 && regions.readable(pointer(role, o), 8) && role_name(o, 0).ends_with("ROLE_None");
    });
    if (!l.enum_names) return "UEnum::Names";
    for (const std::size_t stride : {12, 16})
        if (role_name(l.enum_names, stride).ends_with("ROLE_SimulatedProxy")) l.enum_stride = stride;
    if (!l.enum_stride) return "UEnum::Names";
    // Native, public and callable from Blueprints; one with out parameters, the other pure and const.
    l.function_flags = where(l.struct_size + 4, 4, [&](std::size_t o) {
        return (number(set, o) & 0x04C20400) == 0x04C20400 && (number(location, o) & 0x54020400) == 0x54020400;
    });
    if (!l.function_flags) return "UFunction::FunctionFlags";
    std::vector<Section> executable = sections();
    std::erase_if(executable, [](const Section& s) { return !(s.flags & IMAGE_SCN_MEM_EXECUTE); });
    const auto is_code = [&](const void* p) {
        return std::any_of(executable.begin(), executable.end(), [&](const Section& s) { return p >= s.begin && p < s.begin + s.size; });
    };
    if (!(l.code = where((l.function_flags + P) / P * P, P, [&](std::size_t o) { return is_code(pointer(set, o)) && is_code(pointer(location, o)); }))) return "UFunction::Func";
    find_process_event(object_class);
    find_interpreter();
    find_reporters();
    return nullptr;
}

// FBlueprintCoreDelegates::ThrowScriptException is what the interpreter calls wherever it finds that an object is missing. It
// tells everyone who asked for it, so it goes through a list and calls a virtual function of each, which says whether it worked.
// FFrame::KismetExecutionMessage ends the game if the message is fatal; the text for that is left in released games.
void Tables::find_reporters() {
    std::vector<Section> code = sections(), data = code;
    std::erase_if(code, [](const Section& s) { return !(s.flags & IMAGE_SCN_MEM_EXECUTE); });
    std::erase_if(data, [](const Section& s) { return (s.flags & IMAGE_SCN_MEM_EXECUTE) || !(s.flags & IMAGE_SCN_MEM_READ); });
    enum What { Missing, Message };
    std::unordered_map<std::uintptr_t, What> texts;  // by address
    std::uintptr_t low = UINTPTR_MAX, high = 0;
    for (const auto& [text, what] : {std::pair<std::wstring_view, What>{L"Accessed None", Missing}, {L"Script Msg: ", Message}})
        for (const Section& s : data) {
            const std::string_view all(reinterpret_cast<const char*>(s.begin), s.size), wanted(reinterpret_cast<const char*>(text.data()), text.size() * 2);
            for (std::size_t at = all.find(wanted); at != all.npos; at = all.find(wanted, at + 2)) {
                const std::uintptr_t address = reinterpret_cast<std::uintptr_t>(s.begin + at);
                texts.emplace(address, what), low = std::min(low, address), high = std::max(high, address);
            }
        }
    if (texts.empty()) return;
    std::vector<const std::uint8_t*> uses[2];
    for (const Section& s : code)
        for (const std::uint8_t *p = s.begin, *end = s.begin + s.size - 4; p <= end; ++p) {
            std::uintptr_t to;
            if constexpr (P == 8) to = reinterpret_cast<std::uintptr_t>(p + 4) + static_cast<std::intptr_t>(*reinterpret_cast<const std::int32_t*>(p));
            else to = *reinterpret_cast<const std::uint32_t*>(p);
            if (to < low || to > high) continue;
            if (const auto it = texts.find(to); it != texts.end()) uses[it->second].push_back(p);
        }
    const auto called = [&](const std::uint8_t* p, const Section& s) -> const std::uint8_t* {
        if (*p != 0xE8) return nullptr;
        const auto to = reinterpret_cast<std::uintptr_t>(p + 5) + static_cast<std::intptr_t>(*reinterpret_cast<const std::int32_t*>(p + 1));
        return to % 16 == 0 && to >= reinterpret_cast<std::uintptr_t>(s.begin) && to < reinterpret_cast<std::uintptr_t>(s.begin + s.size) ? reinterpret_cast<const std::uint8_t*>(to) : nullptr;
    };
    const auto size_of = [](const std::uint8_t* start, const Section& s) {  // functions are apart from each other
        std::size_t n = 0;
        for (const std::size_t most = std::min<std::size_t>(0x1000, s.begin + s.size - start - 1); n < most && (start[n] != 0xCC || start[n + 1] != 0xCC);) ++n;
        return n;
    };
    // In old versions ThrowScriptException itself is compiled into its callers, and they go through the list with a member
    // function. On x86 that one removes its three arguments.
    const auto takes_three = [](const std::uint8_t* start, std::size_t size) {
        for (std::size_t i = 0; i + 3 <= size; ++i)
            if (start[i] == 0xC2 && start[i + 1] == 12 && !start[i + 2]) return true;
        return false;
    };
    const auto tells_all = [&](const std::uint8_t* start, const Section& s) {
        const std::size_t size = size_of(start, s);
        if (size < (P == 4 && takes_three(start, size) ? 0x40u : 0xC0u) || size > 0x400) return false;
        for (std::size_t i = 0; i + 5 <= size; ++i)  // call [register + n] or call register; test al, al
            if (start[i] == 0xFF && ((start[i + 1] >= 0x50 && start[i + 1] <= 0x57 && start[i + 3] == 0x84 && start[i + 4] == 0xC0) ||
                                     (start[i + 1] >= 0xD0 && start[i + 1] <= 0xD7 && start[i + 2] == 0x84 && start[i + 3] == 0xC0))) return true;
        return false;
    };
    std::map<const std::uint8_t*, int> thrown, told;
    std::map<const std::uint8_t*, std::map<const void*, int>> lists;
    for (const Section& s : code) {
        std::map<const std::uint8_t*, bool> suits;
        for (const std::uint8_t* use : uses[Missing]) {
            if (use < s.begin || use >= s.begin + s.size) continue;
            std::set<const std::uint8_t*> here;
            for (const std::uint8_t *p = use, *end = std::min(use + 0x300, s.begin + s.size - 5); p < end; ++p)
                if (const auto* to = called(p, s)) {
                    here.insert(to);
                    if constexpr (P == 4)
                        for (const std::uint8_t* q = p - 5; q >= p - 16; --q)
                            if (*q == 0xB9) {  // mov ecx, list
                                const auto* list = *reinterpret_cast<const std::uint8_t* const*>(q + 1);
                                if (std::any_of(data.begin(), data.end(), [&](const Section& d) { return list >= d.begin && list < d.begin + d.size; })) ++lists[to][list];
                                break;
                            }
                }
            for (const auto* to : here) {
                const auto [it, fresh] = suits.try_emplace(to);
                if (fresh) it->second = tells_all(to, s);
                if (it->second) ++thrown[to];
            }
        }
        for (const std::uint8_t* use : uses[Message]) {
            if (use < s.begin || use >= s.begin + s.size) continue;
            for (const std::uint8_t *p = s.begin, *end = s.begin + s.size - 5; p < end; ++p)
                if (const auto* to = called(p, s); to && to < use && use - to < 0x400 && size_of(to, s) > static_cast<std::size_t>(use - to)) ++told[to];
        }
    }
    const auto most = [](const auto& votes, int least) {
        const auto it = std::max_element(votes.begin(), votes.end(), [](const auto& a, const auto& b) { return a.second < b.second; });
        return it == votes.end() || it->second < least ? decltype(it->first){} : it->first;
    };
    const auto* exception = most(thrown, 3);
    if constexpr (P == 4)
        for (const Section& s : code)
            if (exception >= s.begin && exception < s.begin + s.size && takes_three(exception, size_of(exception, s)) && !(layout_.exception_list = most(lists[exception], 3))) {
                exception = nullptr;
                break;
            }
    layout_.exception = const_cast<std::uint8_t*>(exception);
    layout_.message = const_cast<std::uint8_t*>(most(told, 1));
}

// UObject::ProcessEvent(UFunction*, void*) runs any function that Unreal knows. It is the only virtual function that tests
// the flags of a function for both FUNC_Native and FUNC_HasOutParms.
void Tables::find_process_event(const void* object) {
    std::vector<Section> executable = sections();
    std::erase_if(executable, [](const Section& s) { return !(s.flags & IMAGE_SCN_MEM_EXECUTE); });
    const auto room = [&](const std::uint8_t* p) -> std::size_t {  // from here to the end of the code
        for (const Section& s : executable)
            if (p >= s.begin && p < s.begin + s.size) return s.begin + s.size - p;
        return 0;
    };
    const auto tests = [&](const std::uint8_t* code, std::size_t size, std::uint32_t flag) {
        for (std::size_t i = 0; i + 10 <= size; ++i) {  // test dword ptr [register + function_flags], flag
            if (code[i] != 0xF7 || (code[i + 1] & 0x38) || (code[i + 1] & 7) == 4) continue;
            const int mode = code[i + 1] >> 6;
            if (mode == 1 && code[i + 2] == layout_.function_flags && get<std::uint32_t>(code, i + 3) == flag) return true;
            if (mode == 2 && get<std::uint32_t>(code, i + 2) == layout_.function_flags && get<std::uint32_t>(code, i + 6) == flag) return true;
        }
        return false;
    };
    const auto* table = get<const std::uint8_t*>(object);
    for (std::size_t i = 1; i < 120; ++i) {
        const auto* code = get<const std::uint8_t*>(table, i * P);
        for (int jumps = 0; jumps < 4 && room(code) > 5 && *code == 0xE9; ++jumps) code += 5 + get<std::int32_t>(code, 1);
        std::size_t size = std::min<std::size_t>(room(code), 0x900);
        if (!size) return;  // the end of the table
        for (std::size_t end = 0; end + 3 <= size; ++end)
            if (code[end] == 0xCC && code[end + 1] == 0xCC && code[end + 2] == 0xCC) size = end;  // between functions
        if (!tests(code, size, 0x400) || !tests(code, size, 0x400000)) continue;
        layout_.process_event = i;
        return;
    }
}

// Functions of Blueprints all refer to UObject::ProcessInternal. That runs the byte code itself, or, since 4.2x, has another
// function do it, which others call directly as well. Either way it goes on until it meets EX_Return, which is 4.
void Tables::find_interpreter() {
    std::vector<Section> executable = sections();
    std::erase_if(executable, [](const Section& s) { return !(s.flags & IMAGE_SCN_MEM_EXECUTE); });
    const auto body = [&](const std::uint8_t* p) -> std::size_t {
        for (const Section& s : executable)
            if (p >= s.begin && p < s.begin + s.size) {
                const std::size_t most = std::min<std::size_t>(s.begin + s.size - p, 0x600);
                for (std::size_t n = 0; n + 2 <= most; ++n)
                    if (p[n] == 0xCC && p[n + 1] == 0xCC) return n;
                return most;
            }
        return 0;
    };
    const auto runs_code = [](const std::uint8_t* p, std::size_t size) {
        for (std::size_t i = 0; i + 3 <= size; ++i)  // cmp byte ptr [register], 4
            if (p[i] == 0x80 && p[i + 1] >= 0x38 && p[i + 1] <= 0x3F && p[i + 1] != 0x3C && p[i + 1] != 0x3D && p[i + 2] == 4) return true;
        return false;
    };
    const std::uint8_t* start = nullptr;
    for (std::size_t i = 0, n = object_count(); i < n && !start; ++i)
        if (const void* f = object(i); f && get<const void*>(f, Layout::cls) == function_class && !(get<std::uint32_t>(f, layout_.function_flags) & 0x400))
            if (const auto* code = get<const std::uint8_t*>(f, layout_.code); body(code)) start = code;
    if (!start) return;
    const std::size_t size = body(start);
    if constexpr (P == 4) {  // a member function removes its two arguments; later ones do not, and see relay.h
        bool member = false;
        for (std::size_t i = 0; i + 3 <= size; ++i) member |= start[i] == 0xC2 && start[i + 1] == 8 && !start[i + 2];
        if (!member) return;
    }
    const std::uint8_t* found = runs_code(start, size) ? start : nullptr;
    for (std::size_t i = 0; i + 5 <= size && !found; ++i) {
        if (start[i] != 0xE8) continue;
        const std::uint8_t* callee = start + i + 5 + get<std::int32_t>(start, i + 1);
        if (reinterpret_cast<std::uintptr_t>(callee) % 16 == 0 && runs_code(callee, body(callee))) found = callee;
    }
    layout_.interpreter = const_cast<std::uint8_t*>(found);
}

// The function begins by writing "Mounting pak file: ..." to the debugger, and nothing else has this text. The delegate is a
// static variable with a pointer to {virtual functions, handle, object, function}.
PakMount find_pak_mount() {
#ifdef _M_X64
    constexpr std::wstring_view kText = L"Mounting pak file";
    const std::vector<Section> all = sections();
    const auto* image = reinterpret_cast<const std::uint8_t*>(GetModuleHandleW(nullptr));
    std::set<const std::uint8_t*> texts, functions;
    for (const Section& s : all) {
        if ((s.flags & IMAGE_SCN_MEM_EXECUTE) || !(s.flags & IMAGE_SCN_MEM_READ)) continue;
        const std::wstring_view data(reinterpret_cast<const wchar_t*>(s.begin), s.size / sizeof(wchar_t));
        const std::boyer_moore_horspool_searcher wanted(kText.begin(), kText.end());
        for (auto at = std::search(data.begin(), data.end(), wanted); at != data.end(); at = std::search(at + 1, data.end(), wanted))
            texts.insert(s.begin + (at - data.begin()) * sizeof(wchar_t));
    }
    if (texts.empty()) return {};
    for (const Section& s : all) {
        if (!(s.flags & IMAGE_SCN_MEM_EXECUTE) || s.size < 8) continue;
        for (const std::uint8_t *p = s.begin + 3, *end = s.begin + s.size - 4; p <= end; ++p) {
            const auto* to = p + 4 + *reinterpret_cast<const std::int32_t*>(p);
            if (to < *texts.begin() || to > *texts.rbegin() || p[-2] != 0x8D || !texts.contains(to)) continue;  // lea register, text
            DWORD64 base = 0;
            const RUNTIME_FUNCTION* f = RtlLookupFunctionEntry(reinterpret_cast<DWORD64>(p), &base, nullptr);
            for (int i = 0; f && i < 32; ++i) {  // compilers split functions; a later part leads to the one before
                const auto* unwind = image + f->UnwindData;
                if (!(unwind[0] >> 3 & UNW_FLAG_CHAININFO)) break;
                f = reinterpret_cast<const RUNTIME_FUNCTION*>(unwind + 4 + (unwind[2] + 1) / 2 * 2 * sizeof(std::uint16_t));
            }
            if (f) functions.insert(image + f->BeginAddress);
        }
    }
    const Regions regions;
    const auto constant = [&](const void* p) {
        return std::any_of(all.begin(), all.end(), [&](const Section& s) { return !(s.flags & (IMAGE_SCN_MEM_WRITE | IMAGE_SCN_MEM_EXECUTE)) && p >= s.begin && p < s.begin + s.size; });
    };
    for (const Section& s : all) {
        if (!(s.flags & IMAGE_SCN_MEM_WRITE)) continue;
        for (std::size_t at = 0; at + P <= s.size; at += P) {
            const auto* instance = get<const std::uint8_t*>(s.begin, at);
            if (!instance || reinterpret_cast<std::uintptr_t>(instance) % P || !regions.readable(instance, 5 * P)) continue;
            for (std::size_t place = 2 * P; place <= 4 * P; place += P) {
                auto* function = get<std::uint8_t*>(instance, place);
                if (!functions.contains(function)) continue;
                auto* object = get<void*>(instance, place - P);
                if (regions.readable(object, P) && constant(get<const void*>(object))) return {function, object};
            }
        }
    }
#endif
    return {};
}

bool is_unreal() {
    static const bool found = !engine_version().empty() || [] {  // the class of its windows
        const std::wstring_view mark(L"UnrealWindow", 13);
        for (const auto& s : sections()) {
            if ((s.flags & (IMAGE_SCN_MEM_WRITE | IMAGE_SCN_MEM_EXECUTE)) || !(s.flags & IMAGE_SCN_MEM_READ)) continue;
            const std::wstring_view all(reinterpret_cast<const wchar_t*>(s.begin), s.size / sizeof(wchar_t));
            if (std::search(all.begin(), all.end(), std::boyer_moore_horspool_searcher(mark.begin(), mark.end())) != all.end()) return true;
        }
        return false;
    }();
    return found;
}

std::string engine_version() {
    static const std::string found = [] {
        for (const auto& s : sections()) {
            if ((s.flags & (IMAGE_SCN_MEM_WRITE | IMAGE_SCN_MEM_EXECUTE)) || !(s.flags & IMAGE_SCN_MEM_READ)) continue;
            for (const std::wstring_view mark : {L"+UE4+Release-", L"+UE5+Release-"}) {
                const std::wstring_view all(reinterpret_cast<const wchar_t*>(s.begin), s.size / sizeof(wchar_t));
                const auto at = std::search(all.begin(), all.end(), std::boyer_moore_horspool_searcher(mark.begin(), mark.end()));
                if (at == all.end()) continue;
                std::string out;
                for (auto c = at + mark.size(); c != all.end() && ((*c >= '0' && *c <= '9') || *c == '.') && out.size() < 8; ++c) out += static_cast<char>(*c);
                if (!out.empty()) return out;
            }
        }
        return std::string{};
    }();
    return found;
}

}  // namespace lens::unreal
