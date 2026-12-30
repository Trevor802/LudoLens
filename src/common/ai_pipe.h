#pragma once
#include <string>
#include <string_view>

// How ludolens-mcp.exe talks to a game: over a pipe with this name and the number of the process at its end. Each
// message is one line of JSON. A request is {"tool": ..., "arguments": {...}}, its answer {"text": ..., "error": ...}.
// With a picture, the answer also has "width", "height" and "pixels": blue, green and red of each from the top, as Base64.
namespace lens::ai {

constexpr wchar_t kPipe[] = L"LudoLens.AI.";  // the first part of the name
constexpr std::size_t kLongestMessage = 8 << 20;

// Text from a game can hold anything, but JSON has to be UTF-8.
inline std::string clean(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size();) {
        const auto c = static_cast<unsigned char>(s[i]);
        const std::size_t n = c < 0x80 ? 1 : c >= 0xC2 && c < 0xE0 ? 2 : c >= 0xE0 && c < 0xF0 ? 3 : c >= 0xF0 && c < 0xF5 ? 4 : 0;
        bool good = n && i + n <= s.size();
        for (std::size_t k = 1; good && k < n; ++k) good = (static_cast<unsigned char>(s[i + k]) & 0xC0) == 0x80;
        if (good && n > 2) {  // longer than needed, halves of pairs, and beyond the last character
            const auto d = static_cast<unsigned char>(s[i + 1]);
            good = !(c == 0xE0 && d < 0xA0) && !(c == 0xED && d >= 0xA0) && !(c == 0xF0 && d < 0x90) && !(c == 0xF4 && d >= 0x90);
        }
        if (good) out.append(s.substr(i, n));
        else out += "\xEF\xBF\xBD";
        i += good ? n : 1;
    }
    return out;
}

inline std::string base64(std::string_view data) {
    constexpr char kSigns[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(data.size() / 3 * 4 + 4);
    for (std::size_t i = 0; i < data.size(); i += 3) {
        const auto at = [&](std::size_t k) { return i + k < data.size() ? static_cast<unsigned char>(data[i + k]) : 0u; };
        const unsigned bits = at(0) << 16 | at(1) << 8 | at(2);
        out += kSigns[bits >> 18];
        out += kSigns[bits >> 12 & 63];
        out += i + 1 < data.size() ? kSigns[bits >> 6 & 63] : '=';
        out += i + 2 < data.size() ? kSigns[bits & 63] : '=';
    }
    return out;
}
// Ends at the first sign that does not belong there.
inline std::string from_base64(std::string_view text) {
    std::string out;
    out.reserve(text.size() / 4 * 3);
    unsigned bits = 0;
    int count = 0;
    for (const char c : text) {
        const int v = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' ? 62 : c == '/' ? 63 : -1;
        if (v < 0) break;
        bits = bits << 6 | static_cast<unsigned>(v);
        if ((count += 6) < 8) continue;
        count -= 8;
        out += static_cast<char>(bits >> count & 255);
    }
    return out;
}

}  // namespace lens::ai
