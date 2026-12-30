#include "script/lua_memory.h"

#include <windows.h>

#include <psapi.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "agent/mouse.h"
#include "common/language.h"
#include "lauxlib.h"
#include "lua.h"

// Lua is compiled as C++, so its errors are exceptions and destructors run.
namespace lens::script {
namespace {

using Address = std::uintptr_t;
constexpr std::size_t kMostBytes = 64 << 20;
constexpr std::size_t kMostHits = 100000;
const char kSymbols[] = "lens.symbols";  // registry: registered name -> address

std::wstring widen(const std::string& text) {
    std::wstring out(MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), static_cast<int>(out.size()));
    return out;
}
std::string narrow(const wchar_t* text, int size = -1) {
    std::string out(WideCharToMultiByte(CP_UTF8, 0, text, size, nullptr, 0, nullptr, nullptr), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, size, out.data(), static_cast<int>(out.size()), nullptr, nullptr);
    if (size < 0 && !out.empty()) out.pop_back();  // the terminator
    return out;
}

// These fail instead of faulting, and writing also works on code.
bool peek(Address from, void* to, std::size_t size) {
    SIZE_T done = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(from), to, size, &done) && done == size;
}
bool poke(Address to, const void* from, std::size_t size) {
    SIZE_T done = 0;
    return WriteProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(to), from, size, &done) && done == size;
}

std::vector<HMODULE> modules() {
    std::vector<HMODULE> out(1024);
    DWORD bytes = 0;
    if (!EnumProcessModules(GetCurrentProcess(), out.data(), static_cast<DWORD>(out.size() * sizeof(HMODULE)), &bytes)) return {};
    out.resize(std::min<std::size_t>(out.size(), bytes / sizeof(HMODULE)));
    return out;
}

// Understands what Cheat Engine users write: hexadecimal numbers, "module.dll+1A2B", "module.export",
// registered names and pointers in brackets: "[[game.dll+10]+20]+8". Names with + or - need quotes,
// except those of modules.
class Expression {
public:
    Expression(lua_State* L, const std::string& text) : L_(L), text_(text) {}
    std::optional<Address> value() {
        const auto v = sum();
        return at_ == text_.size() ? v : std::nullopt;
    }

private:
    void blanks() {
        while (at_ < text_.size() && (text_[at_] == ' ' || text_[at_] == '\t')) ++at_;
    }
    std::optional<Address> sum() {
        auto total = term();
        for (blanks(); total && at_ < text_.size() && (text_[at_] == '+' || text_[at_] == '-'); blanks()) {
            const bool minus = text_[at_++] == '-';
            const auto next = term();
            if (!next) return {};
            total = minus ? *total - *next : *total + *next;
        }
        return total;
    }
    std::optional<Address> term() {
        blanks();
        if (at_ >= text_.size()) return {};
        if (text_[at_] == '[') {
            if (++depth_ > 32) return {};
            ++at_;
            const auto inner = sum();
            --depth_;
            Address out = 0;
            if (!inner || at_ >= text_.size() || text_[at_++] != ']' || !peek(*inner, &out, sizeof(out))) return {};
            return out;
        }
        std::string name;
        if (text_[at_] == '"') {
            const std::size_t end = text_.find('"', at_ + 1);
            if (end == text_.npos) return {};
            name = text_.substr(at_ + 1, end - at_ - 1);
            at_ = end + 1;
        } else {
            std::size_t end = std::min(text_.find_first_of("+-[]\"", at_), text_.size());
            // Some modules have a minus in their name, such as mono-2.0-bdwgc.dll. The longest name that exists counts.
            for (std::size_t longer = std::min(text_.find_first_of("[]\"", at_), text_.size()); longer > end; longer = text_.find_last_of("+-", longer - 1))
                if (in_module(text_.substr(at_, longer - at_))) {
                    end = longer;
                    break;
                }
            name = text_.substr(at_, end - at_);
            at_ = end;
            name.erase(name.find_last_not_of(" \t") + 1);
        }
        return name.empty() ? std::nullopt : named(name);
    }
    // Windows adds the extension by itself, but not to a name with a dot in it.
    static HMODULE module(const std::string& name) {
        const HMODULE m = GetModuleHandleW(widen(name).c_str());
        return m ? m : GetModuleHandleW(widen(name + ".dll").c_str());
    }
    // "module.dll", "module" or "module.export"
    static std::optional<Address> in_module(const std::string& name) {
        if (const HMODULE m = module(name)) return reinterpret_cast<Address>(m);
        if (const std::size_t dot = name.rfind('.'); dot != name.npos) {
            const HMODULE m = module(name.substr(0, dot));
            if (const auto f = m ? GetProcAddress(m, name.c_str() + dot + 1) : nullptr) return reinterpret_cast<Address>(f);
        }
        return {};
    }
    std::optional<Address> named(const std::string& name) {
        lua_getfield(L_, LUA_REGISTRYINDEX, kSymbols);
        lua_getfield(L_, -1, name.c_str());
        const bool known = lua_isinteger(L_, -1) != 0;
        const auto symbol = static_cast<Address>(lua_tointeger(L_, -1));
        lua_pop(L_, 2);
        if (known) return symbol;
        const std::size_t skip = name.starts_with("0x") || name.starts_with("0X") ? 2 : name[0] == '$' ? 1 : 0;
        if (name.size() > skip && name.size() - skip <= sizeof(Address) * 2 && name.find_first_not_of("0123456789abcdefABCDEF", skip) == name.npos)
            return static_cast<Address>(std::strtoull(name.c_str() + skip, nullptr, 16));
        if (const auto found = in_module(name)) return found;
        for (const HMODULE m : modules())
            if (const auto f = GetProcAddress(m, name.c_str())) return reinterpret_cast<Address>(f);
        return {};
    }

    lua_State* L_;
    const std::string& text_;
    std::size_t at_ = 0;
    int depth_ = 0;
};

std::optional<Address> address(lua_State* L, int index) {
    if (lua_type(L, index) == LUA_TSTRING) return Expression(L, lua_tostring(L, index)).value();
    const lua_Integer n = luaL_checkinteger(L, index);
    if constexpr (sizeof(Address) == 4)
        if (n > 0xFFFFFFFFll || n < INT32_MIN) return {};
    return static_cast<Address>(n);
}

int nothing(lua_State* L) {
    lua_pushnil(L);
    return 1;
}

template <class T> int read_number(lua_State* L) {
    const auto at = address(L, 1);
    T v{};
    if (!at || !peek(*at, &v, sizeof(v))) return nothing(L);
    if constexpr (std::is_floating_point_v<T>) lua_pushnumber(L, v);
    else if (lua_toboolean(L, 2)) lua_pushinteger(L, static_cast<std::make_signed_t<T>>(v));
    else lua_pushinteger(L, static_cast<lua_Integer>(v));
    return 1;
}
template <class T> int write_number(lua_State* L) {
    const auto at = address(L, 1);
    T v{};
    if constexpr (std::is_floating_point_v<T>) v = static_cast<T>(luaL_checknumber(L, 2));
    else v = static_cast<T>(luaL_checkinteger(L, 2));
    lua_pushboolean(L, at && poke(*at, &v, sizeof(v)));
    return 1;
}

int read_bytes(lua_State* L) {
    const auto at = address(L, 1);
    const lua_Integer count = luaL_optinteger(L, 2, 1);
    const bool table = lua_toboolean(L, 3) != 0;
    luaL_argcheck(L, count >= 0 && count <= static_cast<lua_Integer>(kMostBytes), 2, "too many bytes");
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(count));
    if (!at || !peek(*at, bytes.data(), bytes.size())) return nothing(L);
    if (table) {
        lua_createtable(L, static_cast<int>(count), 0);
        for (std::size_t i = 0; i < bytes.size(); ++i) {
            lua_pushinteger(L, bytes[i]);
            lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
        }
        return 1;
    }
    luaL_checkstack(L, static_cast<int>(count), "ask for a table instead");
    for (const std::uint8_t b : bytes) lua_pushinteger(L, b);
    return static_cast<int>(count);
}
int write_bytes(lua_State* L) {
    const auto at = address(L, 1);
    std::vector<std::uint8_t> bytes;
    if (lua_istable(L, 2)) {
        for (lua_Integer i = 1, n = luaL_len(L, 2); i <= n; ++i) {
            lua_geti(L, 2, i);
            bytes.push_back(static_cast<std::uint8_t>(luaL_checkinteger(L, -1)));
            lua_pop(L, 1);
        }
    } else {
        for (int i = 2; i <= lua_gettop(L); ++i) bytes.push_back(static_cast<std::uint8_t>(luaL_checkinteger(L, i)));
    }
    lua_pushboolean(L, at && poke(*at, bytes.data(), bytes.size()));
    return 1;
}

int read_string(lua_State* L) {
    const auto at = address(L, 1);
    const auto most = static_cast<std::size_t>(std::clamp<lua_Integer>(luaL_optinteger(L, 2, 1000), 0, kMostBytes));
    const bool wide = lua_toboolean(L, 3) != 0;
    if (!at) return nothing(L);
    const std::size_t unit = wide ? 2 : 1;
    std::string bytes;
    // Page by page, because the text may end right before memory that cannot be read.
    for (bool ended = false; !ended && bytes.size() < most * unit;) {
        const Address from = *at + bytes.size();
        char part[256];
        const std::size_t size = std::min({sizeof(part), 4096 - from % 4096, most * unit - bytes.size()});
        if (!peek(from, part, size)) {
            if (bytes.empty()) return nothing(L);
            break;
        }
        bytes.append(part, size);
        for (std::size_t i = (bytes.size() - size) / unit * unit; i + unit <= bytes.size(); i += unit)
            if (!bytes[i] && (!wide || !bytes[i + 1])) {
                bytes.resize(i);
                ended = true;
                break;
            }
    }
    if (wide) {
        std::wstring text(bytes.size() / 2, L'\0');
        std::memcpy(text.data(), bytes.data(), text.size() * 2);
        bytes = text.empty() ? "" : narrow(text.data(), static_cast<int>(text.size()));
    }
    lua_pushlstring(L, bytes.data(), bytes.size());
    return 1;
}
int write_string(lua_State* L) {
    const auto at = address(L, 1);
    std::size_t size = 0;
    const char* text = luaL_checklstring(L, 2, &size);
    bool ok = at.has_value();
    if (ok && lua_toboolean(L, 3)) {
        const std::wstring wide = widen({text, size});
        ok = poke(*at, wide.data(), wide.size() * 2);
    } else if (ok) ok = poke(*at, text, size);
    lua_pushboolean(L, ok);
    return 1;
}

int get_address_safe(lua_State* L) {
    const auto at = address(L, 1);
    if (!at) return nothing(L);
    lua_pushinteger(L, static_cast<lua_Integer>(*at));
    return 1;
}
int get_address(lua_State* L) {
    get_address_safe(L);
    if (!lua_isnil(L, -1)) return 1;
    return luaL_error(L, "%s%s", tr("There is no such address: ", "找不到地址："), lua_tostring(L, 1));
}
int register_symbol(lua_State* L) {
    const char* name = luaL_checkstring(L, 1);
    const auto at = address(L, 2);
    luaL_argcheck(L, at.has_value(), 2, "unknown address");
    lua_getfield(L, LUA_REGISTRYINDEX, kSymbols);
    lua_pushinteger(L, static_cast<lua_Integer>(*at));
    lua_setfield(L, -2, name);
    return 0;
}
int unregister_symbol(lua_State* L) {
    const char* name = luaL_checkstring(L, 1);
    lua_getfield(L, LUA_REGISTRYINDEX, kSymbols);
    lua_pushnil(L);
    lua_setfield(L, -2, name);
    return 0;
}

int get_module_size(lua_State* L) {
    MODULEINFO info{};
    const HMODULE m = GetModuleHandleW(widen(luaL_checkstring(L, 1)).c_str());
    if (!m || !GetModuleInformation(GetCurrentProcess(), m, &info, sizeof(info))) return nothing(L);
    lua_pushinteger(L, info.SizeOfImage);
    return 1;
}
int enum_modules(lua_State* L) {
    lua_newtable(L);
    lua_Integer n = 0;
    for (const HMODULE m : modules()) {
        MODULEINFO info{};
        wchar_t path[1024] = L"";
        if (!GetModuleInformation(GetCurrentProcess(), m, &info, sizeof(info))) continue;
        GetModuleFileNameW(m, path, static_cast<DWORD>(std::size(path)));
        const std::string file = narrow(path);
        lua_newtable(L);
        lua_pushstring(L, file.c_str() + (file.rfind('\\') + 1));
        lua_setfield(L, -2, "Name");
        lua_pushinteger(L, static_cast<lua_Integer>(reinterpret_cast<Address>(m)));
        lua_setfield(L, -2, "Address");
        lua_pushinteger(L, info.SizeOfImage);
        lua_setfield(L, -2, "Size");
        lua_pushboolean(L, sizeof(void*) == 8);
        lua_setfield(L, -2, "Is64Bit");
        lua_pushstring(L, file.c_str());
        lua_setfield(L, -2, "PathToFile");
        lua_rawseti(L, -2, ++n);
    }
    return 1;
}

// ---- scanning ----
struct Pattern {
    std::vector<std::uint8_t> mask, inverted;  // inverted, so that a scan does not find the pattern itself
    std::size_t anchor = 0;                    // a byte without wildcards
};

Pattern parse_pattern(lua_State* L, const char* text) {
    Pattern p;
    std::string digits;
    const auto flush = [&] {
        if (digits.size() == 1) digits.insert(0, digits[0] == '?' ? "?" : "0");
        for (std::size_t i = 0; i + 1 < digits.size(); i += 2) {
            std::uint8_t mask = 0, want = 0;
            for (const char c : {digits[i], digits[i + 1]}) {
                mask = static_cast<std::uint8_t>(mask << 4 | (c == '?' ? 0 : 15));
                want = static_cast<std::uint8_t>(want << 4 | (c == '?' ? 0 : c <= '9' ? c - '0' : (c | 32) - 'a' + 10));
            }
            p.mask.push_back(mask);
            p.inverted.push_back(static_cast<std::uint8_t>(~want));
        }
        digits.clear();
    };
    for (; *text; ++text) {
        const char c = *text == '*' || *text == 'x' || *text == 'X' ? '?' : *text;
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') flush();
        else if (c == '?' || std::isxdigit(static_cast<unsigned char>(c))) digits += c;
        else luaL_error(L, "%s", tr("A pattern looks like \"48 8B ?? 05\"", "特征码应写成 \"48 8B ?? 05\" 的形式"));
    }
    flush();
    while (p.anchor < p.mask.size() && p.mask[p.anchor] != 0xFF) ++p.anchor;
    if (p.anchor == p.mask.size()) luaL_error(L, "%s", tr("A pattern needs at least one byte without wildcards", "特征码至少要有一个不含通配符的字节"));
    return p;
}

// Looks for matches that start in [from, end). Memory may vanish meanwhile.
bool scan_window(const std::uint8_t* from, const std::uint8_t* end, const Pattern* p, std::vector<Address>* out, std::size_t most) {
    __try {
        const std::uint8_t *mask = p->mask.data(), *inverted = p->inverted.data();
        const std::size_t size = p->mask.size(), anchor = p->anchor;
        const int first = static_cast<std::uint8_t>(~inverted[anchor]);
        for (const std::uint8_t* at = from + anchor; at < end + anchor;) {
            const auto* hit = static_cast<const std::uint8_t*>(std::memchr(at, first, static_cast<std::size_t>(end + anchor - at)));
            if (!hit) break;
            const std::uint8_t* start = hit - anchor;
            std::size_t i = 0;
            while (i < size && static_cast<std::uint8_t>(~(start[i] & mask[i])) == inverted[i]) ++i;
            if (i == size) {
                out->push_back(reinterpret_cast<Address>(start));
                if (out->size() >= most) return true;
            }
            at = hit + 1;
        }
        return true;
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION || GetExceptionCode() == EXCEPTION_GUARD_PAGE || GetExceptionCode() == EXCEPTION_IN_PAGE_ERROR
                    ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return false;
    }
}

// Flags such as "+X-C-W": + must have, - must not have, * or nothing does not matter.
struct Protection {
    int execute = 0, write = 0, copy = 0;
    explicit Protection(const char* text) {
        for (int sign = 0; *text; ++text) {
            const char c = *text;
            if (c == '+') sign = 1;
            else if (c == '-') sign = -1;
            else if (c == '*') sign = 0;
            else (c == 'X' || c == 'x' ? execute : c == 'W' || c == 'w' ? write : copy) = std::exchange(sign, 0);
        }
    }
    bool allows(const MEMORY_BASIC_INFORMATION& m) const {
        if (m.State != MEM_COMMIT || m.Type == MEM_MAPPED || m.Protect & (PAGE_GUARD | PAGE_NOACCESS | PAGE_NOCACHE | PAGE_WRITECOMBINE)) return false;
        const DWORD p = m.Protect & 0xFF;
        const auto fits = [](int wish, bool is) { return !wish || (wish > 0) == is; };
        const bool cow = p == PAGE_WRITECOPY || p == PAGE_EXECUTE_WRITECOPY;
        return p != PAGE_EXECUTE && fits(execute, p >= PAGE_EXECUTE) && fits(copy, cow) && fits(write, cow || p == PAGE_READWRITE || p == PAGE_EXECUTE_READWRITE);
    }
};

// scan(pattern, protection, module or nil, most) -> table of addresses
int scan(lua_State* L) {
    const auto& stop = *static_cast<const std::atomic<bool>*>(lua_touserdata(L, lua_upvalueindex(1)));
    const Pattern p = parse_pattern(L, luaL_checkstring(L, 1));
    const Protection wanted(luaL_optstring(L, 2, ""));
    const auto most = static_cast<std::size_t>(std::clamp<lua_Integer>(luaL_optinteger(L, 4, kMostHits), 1, kMostHits));
    Address at = 0x10000, limit = ~Address{0};
    if (!lua_isnoneornil(L, 3)) {
        MODULEINFO info{};
        const HMODULE m = GetModuleHandleW(widen(luaL_checkstring(L, 3)).c_str());
        if (!m || !GetModuleInformation(GetCurrentProcess(), m, &info, sizeof(info))) return luaL_error(L, "%s%s", tr("There is no module ", "找不到模块 "), lua_tostring(L, 3));
        at = reinterpret_cast<Address>(m);
        limit = at + info.SizeOfImage;
    }
    std::vector<std::pair<Address, Address>> spans;  // joined, because a match may cross regions
    MEMORY_BASIC_INFORMATION m{};
    while (at < limit && VirtualQuery(reinterpret_cast<void*>(at), &m, sizeof(m)) == sizeof(m)) {
        const Address begin = reinterpret_cast<Address>(m.BaseAddress), end = begin + m.RegionSize;
        if (wanted.allows(m)) {
            if (!spans.empty() && spans.back().second == begin) spans.back().second = end;
            else spans.emplace_back(begin, end);
        }
        if (end <= at) break;
        at = end;
    }
    std::vector<Address> hits;
    constexpr std::size_t kWindow = 1 << 20;
    for (const auto& [begin, end] : spans) {
        if (end - begin < p.mask.size()) continue;
        const Address last = end - p.mask.size() + 1;  // behind the last possible start
        for (Address from = begin; from < last && hits.size() < most; from += std::min<Address>(kWindow, last - from)) {
            if (stop) return luaL_error(L, "stopped");
            scan_window(reinterpret_cast<const std::uint8_t*>(from), reinterpret_cast<const std::uint8_t*>(from + std::min<Address>(kWindow, last - from)), &p, &hits, most);
        }
    }
    lua_createtable(L, static_cast<int>(hits.size()), 0);
    for (std::size_t i = 0; i < hits.size(); ++i) {
        lua_pushinteger(L, static_cast<lua_Integer>(hits[i]));
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    return 1;
}

int is_key_pressed(lua_State* L) {
    int key = 0;
    if (lua_type(L, 1) == LUA_TSTRING) {
        std::size_t size = 0;
        const char* text = lua_tolstring(L, 1, &size);
        luaL_argcheck(L, size == 1, 1, "one character or a VK_ constant");
        key = VkKeyScanA(*text) & 0xFF;
    } else key = static_cast<int>(luaL_checkinteger(L, 1));
    lua_pushboolean(L, key > 0 && key < 0xFF && mouse::is_down(key));
    return 1;
}

}  // namespace

void add_memory_functions(lua_State* L, const std::atomic<bool>* stop) {
    lua_newtable(L);
    lua_setfield(L, LUA_REGISTRYINDEX, kSymbols);
    const luaL_Reg functions[] = {
        {"readByte", read_number<std::uint8_t>}, {"readShortInteger", read_number<std::uint8_t>}, {"readSmallInteger", read_number<std::uint16_t>},
        {"readInteger", read_number<std::uint32_t>}, {"readQword", read_number<std::uint64_t>}, {"readPointer", read_number<Address>},
        {"readFloat", read_number<float>}, {"readDouble", read_number<double>}, {"readString", read_string}, {"readBytes", read_bytes},
        {"writeByte", write_number<std::uint8_t>}, {"writeShortInteger", write_number<std::uint8_t>}, {"writeSmallInteger", write_number<std::uint16_t>},
        {"writeInteger", write_number<std::uint32_t>}, {"writeQword", write_number<std::uint64_t>}, {"writePointer", write_number<Address>},
        {"writeFloat", write_number<float>}, {"writeDouble", write_number<double>}, {"writeString", write_string}, {"writeBytes", write_bytes},
        {"getAddress", get_address}, {"getAddressSafe", get_address_safe}, {"registerSymbol", register_symbol}, {"unregisterSymbol", unregister_symbol},
        {"getModuleSize", get_module_size}, {"enumModules", enum_modules}, {"isKeyPressed", is_key_pressed}, {nullptr, nullptr}};
    luaL_setfuncs(L, functions, 0);
    lua_pushlightuserdata(L, const_cast<std::atomic<bool>*>(stop));
    lua_pushcclosure(L, scan, 1);
    lua_setfield(L, -2, "scan");
}

}  // namespace lens::script
