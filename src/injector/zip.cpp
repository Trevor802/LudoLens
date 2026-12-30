#include "injector/zip.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <fstream>
#include <memory>
#include <set>
#include <system_error>
#include <vector>

#include "common/language.h"
#include "script/files.h"
#include "ufbx.h"

namespace lens {
namespace {

namespace fs = std::filesystem;

constexpr std::uint64_t kMostBytes = 2ull << 30, kMostOfOne = 1ull << 30;
constexpr std::size_t kMostFiles = 20000;

std::uint32_t number(const std::string& from, std::size_t at, int bytes) {
    std::uint32_t n = 0;
    for (int i = bytes; i-- > 0;) n = n << 8 | static_cast<unsigned char>(from[at + i]);
    return n;
}

std::uint32_t crc(const std::string& data) {
    static const auto table = [] {
        std::array<std::uint32_t, 256> t{};
        for (std::uint32_t i = 0; i < 256; ++i) {
            t[i] = i;
            for (int k = 0; k < 8; ++k) t[i] = t[i] & 1 ? 0xEDB88320u ^ t[i] >> 1 : t[i] >> 1;
        }
        return t;
    }();
    std::uint32_t c = ~0u;
    for (const char b : data) c = table[(c ^ static_cast<unsigned char>(b)) & 255] ^ c >> 8;
    return ~c;
}

std::wstring wide(const std::string& text) {
    // Zips made by Windows itself have the names in the code page of that computer, without saying so.
    for (const auto& [page, flags] : {std::pair<UINT, DWORD>{CP_UTF8, MB_ERR_INVALID_CHARS}, {CP_OEMCP, 0}}) {
        const int n = MultiByteToWideChar(page, flags, text.data(), static_cast<int>(text.size()), nullptr, 0);
        if (n <= 0) continue;
        std::wstring out(n, 0);
        MultiByteToWideChar(page, flags, text.data(), static_cast<int>(text.size()), out.data(), n);
        return out;
    }
    return {};
}

// Whether this is a plain name of a file or folder: also not "..", a drive, or a device such as NUL.
bool is_plain(const std::wstring& name) {
    if (name.empty() || name.back() == L'.' || name.back() == L' ' || name.find_first_of(L":*?\"<>|") != name.npos) return false;
    if (std::any_of(name.begin(), name.end(), [](wchar_t c) { return c < 0x20; })) return false;
    std::wstring stem = name.substr(0, name.find(L'.'));
    while (!stem.empty() && stem.back() == L' ') stem.pop_back();
    for (const wchar_t* device : {L"CON", L"PRN", L"AUX", L"NUL", L"CONIN$", L"CONOUT$"})
        if (_wcsicmp(stem.c_str(), device) == 0) return false;
    return !(stem.size() == 4 && (_wcsnicmp(stem.c_str(), L"COM", 3) == 0 || _wcsnicmp(stem.c_str(), L"LPT", 3) == 0) && !iswalpha(stem[3]));
}

void add(std::string& to, std::uint32_t n, int bytes) {
    for (; bytes--; n >>= 8) to += static_cast<char>(n);
}

// Compresses with the codes that deflate has built in. That is not the smallest possible, but scripts and models become
// much smaller, and pictures and sounds are compressed already.
std::string deflate(const std::string& data) {
    static constexpr int kLengths[] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static constexpr int kLengthBits[] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    constexpr int kWindow = 32768, kLongest = 258, kTries = 64;
    std::string out;
    std::uint64_t bits = 0;
    int held = 0;
    const auto put = [&](std::uint32_t value, int count) {
        bits |= std::uint64_t{value} << held;
        for (held += count; held >= 8; held -= 8, bits >>= 8) out += static_cast<char>(bits);
    };
    const auto code = [&](std::uint32_t value, int count) {  // these go the other way round
        std::uint32_t turned = 0;
        for (int i = 0; i < count; ++i) turned |= (value >> i & 1) << (count - 1 - i);
        put(turned, count);
    };
    const auto symbol = [&](std::uint32_t s) {
        if (s < 144) code(0x30 + s, 8);
        else if (s < 256) code(0x190 + s - 144, 9);
        else if (s < 280) code(s - 256, 7);
        else code(0xC0 + s - 280, 8);
    };
    put(1, 1), put(1, 2);
    const auto n = static_cast<std::int64_t>(data.size());
    const auto* d = reinterpret_cast<const unsigned char*>(data.data());
    std::vector<std::int64_t> last(1 << 15, -1), before(kWindow, -1);  // where the same three bytes were
    const auto note = [&](std::int64_t i) {
        if (i + 2 >= n) return std::int64_t{-1};
        const std::uint32_t h = ((d[i] | d[i + 1] << 8 | d[i + 2] << 16) * 2654435761u) >> 17;
        before[i % kWindow] = last[h];
        last[h] = i;
        return before[i % kWindow];
    };
    for (std::int64_t i = 0; i < n;) {
        const int most = static_cast<int>(std::min<std::int64_t>(kLongest, n - i));
        int length = 0, distance = 0;
        std::int64_t at = note(i);
        for (int tries = kTries; at >= 0 && i - at <= kWindow && tries--;) {
            int same = 0;
            while (same < most && d[at + same] == d[i + same]) ++same;
            if (same > length) length = same, distance = static_cast<int>(i - at);
            if (length == most) break;
            const std::int64_t next = before[at % kWindow];
            if (next >= at) break;  // overwritten since
            at = next;
        }
        if (length < 3) {
            symbol(d[i++]);
            continue;
        }
        int k = 28;
        while (kLengths[k] > length) --k;
        symbol(257 + k);
        put(length - kLengths[k], kLengthBits[k]);
        int slot = distance - 1, extra = 0;  // of the 30 distances, two at a time need one bit more
        while (slot >> extra >= 4) ++extra;
        if (slot < 4) code(slot, 5);
        else code(extra * 2 + (slot >> extra), 5), put(slot & ((1 << extra) - 1), extra);
        for (int j = 1; j < length; ++j) note(i + j);
        i += length;
    }
    symbol(256);
    if (held) put(0, 8 - held);
    return out;
}

struct Item {
    fs::path path;  // within the folder
    std::uint32_t method = 0, crc = 0, packed = 0, size = 0, at = 0;
};

}  // namespace

std::string unzip(const fs::path& zip, const fs::path& folder) try {
    const std::string broken = tr("This zip is damaged or is not a zip", "这个 zip 已损坏，或不是 zip 文件");
    std::ifstream in(zip, std::ios::binary);
    if (!in) return tr("The file cannot be read", "无法读取这个文件");
    in.seekg(0, std::ios::end);
    const std::uint64_t length = static_cast<std::uint64_t>(in.tellg());
    const auto read = [&](std::uint64_t at, std::uint64_t bytes, std::string& out) {
        if (at > length || bytes > length - at) return false;
        out.resize(static_cast<std::size_t>(bytes));
        in.clear();
        in.seekg(static_cast<std::streamoff>(at));
        in.read(out.data(), static_cast<std::streamsize>(bytes));
        return static_cast<std::uint64_t>(in.gcount()) == bytes;
    };

    // The list of what is in it is at the end, before a remark of up to 64 KB.
    std::string end, list;
    const std::uint64_t tail = std::min<std::uint64_t>(length, 22 + 65535);
    if (length < 22 || !read(length - tail, tail, end)) return broken;
    std::size_t e = end.size() - 22;
    while (number(end, e, 4) != 0x06054b50)
        if (e-- == 0) return broken;
    const std::uint32_t count = number(end, e + 10, 2), list_size = number(end, e + 12, 4), list_at = number(end, e + 16, 4);
    if (count == 0xFFFF || list_at == 0xFFFFFFFF) return tr("This kind of zip (Zip64) is not supported", "不支持这种 zip（Zip64）");
    if (count > kMostFiles) return tr("There are too many files in this zip", "这个 zip 里的文件太多");
    if (!read(list_at, list_size, list)) return broken;

    std::vector<Item> items;
    std::set<std::wstring> seen;
    std::uint64_t total = 0;
    std::size_t at = 0;
    for (std::uint32_t i = 0; i < count; ++i) {
        if (list.size() < 46 || at > list.size() - 46 || number(list, at, 4) != 0x02014b50) return broken;
        const std::uint32_t flags = number(list, at + 8, 2), name_size = number(list, at + 28, 2), attributes = number(list, at + 38, 4);
        const std::size_t next = at + 46 + name_size + number(list, at + 30, 2) + number(list, at + 32, 2);
        if (next > list.size()) return broken;
        Item item{{}, number(list, at + 10, 2), number(list, at + 16, 4), number(list, at + 20, 4), number(list, at + 24, 4), number(list, at + 42, 4)};
        std::wstring name = wide(list.substr(at + 46, name_size));
        at = next;
        std::replace(name.begin(), name.end(), L'\\', L'/');
        if (name.empty()) return broken;
        const bool is_folder = name.back() == L'/';
        if (is_folder) name.pop_back();
        bool of_mac = false;
        for (std::size_t from = 0; from <= name.size();) {
            const std::size_t to = std::min(name.find(L'/', from), name.size());
            const std::wstring part = name.substr(from, to - from);
            if (!is_plain(part)) return tr("This zip has a file with a name that is not allowed: ", "这个 zip 里有不允许的文件名：") + script::utf8(name);
            of_mac |= part == L"__MACOSX" || part == L".DS_Store";
            item.path /= part;
            from = to + 1;
        }
        if (is_folder || of_mac) continue;
        if ((attributes >> 16 & 0xF000) == 0xA000) return tr("This zip has a link to another file, which is not allowed: ", "这个 zip 里有指向其他文件的链接，不允许：") + script::utf8(name);
        if (flags & 1) return tr("This zip has a password; unpack it yourself and put the folder into mods", "这个 zip 有密码；请自己解压，再把文件夹放进 mods");
        if (item.method != 0 && item.method != 8) return tr("This zip is packed in a way that is not supported; unpack it yourself and put the folder into mods", "不支持这个 zip 的压缩方式；请自己解压，再把文件夹放进 mods");
        std::wstring key = name;
        CharLowerBuffW(key.data(), static_cast<DWORD>(key.size()));
        if (!seen.insert(key).second) return tr("This zip has a file twice: ", "这个 zip 里有重复的文件：") + script::utf8(name);
        // Deflate cannot make anything more than 1032 times smaller, so more is a lie.
        if (item.method == 0 ? item.size != item.packed : item.size > 1032ull * item.packed + 64) return broken;
        total += item.size;
        if (item.size > kMostOfOne || total > kMostBytes) return tr("This zip is too big (over 2 GB)", "这个 zip 太大（超过 2 GB）");
        items.push_back(std::move(item));
    }

    const auto retain = std::make_unique<ufbx_inflate_retain>();
    std::string packed, data;
    for (const Item& item : items) {
        std::string head;
        if (!read(item.at, 30, head) || number(head, 0, 4) != 0x04034b50) return broken;
        if (!read(std::uint64_t{item.at} + 30 + number(head, 26, 2) + number(head, 28, 2), item.packed, packed)) return broken;
        if (item.method == 0) data.swap(packed);
        else {
            data.assign(std::max<std::size_t>(item.size, 1), 0);
            ufbx_inflate_input input{};
            input.total_size = input.data_size = packed.size();
            input.data = packed.data();
            input.no_header = input.no_checksum = true;
            retain->initialized = false;
            if (ufbx_inflate(data.data(), item.size, &input, retain.get()) != static_cast<ptrdiff_t>(item.size)) return broken;
            data.resize(item.size);
        }
        if (crc(data) != item.crc) return broken;
        std::error_code error;
        const fs::path to = folder / item.path;
        fs::create_directories(to.parent_path(), error);
        std::ofstream out(to, std::ios::binary);
        out.write(data.data(), static_cast<std::streamsize>(data.size()));
        out.close();
        if (out.fail()) return tr("Cannot write the file: ", "无法写入文件：") + script::utf8(item.path);
    }
    return {};
} catch (const std::exception&) {  // not enough memory, or a path that is too long
    return tr("This zip cannot be unpacked", "无法解压这个 zip");
}

std::string make_zip(const fs::path& folder, const fs::path& zip) {
    fs::path fresh = zip;
    fresh += L".new";
    const auto drop = [&](std::string error) {
        std::error_code ignored;
        fs::remove(fresh, ignored);
        return error;
    };
    try {
        std::vector<fs::path> files;
        std::error_code error;
        std::uint64_t total = 0;
        for (fs::recursive_directory_iterator it(folder, error), end; !error && it != end; it.increment(error)) {
            const DWORD attributes = GetFileAttributesW(it->path().c_str());
            if (attributes == INVALID_FILE_ATTRIBUTES) return tr("Cannot read the file: ", "无法读取文件：") + script::utf8(it->path());
            const bool is_folder = attributes & FILE_ATTRIBUTE_DIRECTORY;
            if (attributes & FILE_ATTRIBUTE_HIDDEN || it->path().filename().native().front() == L'.') {
                if (is_folder) it.disable_recursion_pending();
                continue;
            }
            if (is_folder || fs::equivalent(it->path(), zip, error)) continue;  // someone may export into the mod itself
            error.clear();
            const std::uint64_t size = it->file_size();
            total += size;
            if (size > kMostOfOne || total > kMostBytes) return tr("This mod is too big for a zip (over 2 GB)", "这个 mod 太大，无法打包（超过 2 GB）");
            files.push_back(it->path());
        }
        if (error) return tr("Cannot read the folder of the mod", "无法读取 mod 的文件夹");
        if (files.size() > kMostFiles) return tr("There are too many files in this mod", "这个 mod 里的文件太多");
        std::sort(files.begin(), files.end());

        std::ofstream out(fresh, std::ios::binary | std::ios::trunc);
        std::string list;
        std::uint32_t at = 0;
        for (const fs::path& file : files) {
            std::ifstream in(file, std::ios::binary);
            std::string data{std::istreambuf_iterator<char>(in), {}};
            if (!in || in.bad()) return out.close(), drop(tr("Cannot read the file: ", "无法读取文件：") + script::utf8(file));
            const std::string packed = deflate(data);
            const bool smaller = packed.size() < data.size();
            const std::string& content = smaller ? packed : data;
            const auto u8 = (folder.filename() / file.lexically_relative(folder)).generic_u8string();
            const std::string name(u8.begin(), u8.end());
            WIN32_FILE_ATTRIBUTE_DATA about{};
            FILETIME local{};
            WORD day = 0x21, time = 0;  // the first of 1980
            if (GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &about) && FileTimeToLocalFileTime(&about.ftLastWriteTime, &local)) FileTimeToDosDateTime(&local, &day, &time);
            std::string common;  // to both places
            add(common, 20, 2), add(common, 0x800, 2);  // the names are UTF-8
            add(common, smaller ? 8 : 0, 2), add(common, time, 2), add(common, day, 2), add(common, crc(data), 4);
            add(common, static_cast<std::uint32_t>(content.size()), 4), add(common, static_cast<std::uint32_t>(data.size()), 4);
            add(common, static_cast<std::uint32_t>(name.size()), 2), add(common, 0, 2);
            std::string head;
            add(head, 0x04034b50, 4);
            head += common + name;
            out << head << content;
            add(list, 0x02014b50, 4), add(list, 20, 2);
            list += common;
            add(list, 0, 2), add(list, 0, 2), add(list, 0, 2), add(list, 0, 4), add(list, at, 4);
            list += name;
            at += static_cast<std::uint32_t>(head.size() + content.size());
        }
        const auto count = static_cast<std::uint32_t>(files.size());
        std::string end;
        add(end, 0x06054b50, 4), add(end, 0, 4), add(end, count, 2), add(end, count, 2), add(end, static_cast<std::uint32_t>(list.size()), 4), add(end, at, 4), add(end, 0, 2);
        out << list << end;
        out.close();
        if (out.fail() || !MoveFileExW(fresh.c_str(), zip.c_str(), MOVEFILE_REPLACE_EXISTING)) return drop(tr("The zip cannot be written there", "无法在那里写入 zip"));
        return {};
    } catch (const std::exception&) {
        return drop(tr("This mod cannot be packed", "无法打包这个 mod"));
    }
}

}  // namespace lens
