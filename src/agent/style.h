#pragma once
#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <string>

#include "imgui.h"

namespace lens {

inline const ImVec4 kDim(0.60f, 0.63f, 0.68f, 1), kBad(1.0f, 0.45f, 0.42f, 1), kGood(0.50f, 0.85f, 0.55f, 1), kWarn(1.0f, 0.80f, 0.35f, 1);

// Ignores the case of ASCII letters.
inline bool contains(const std::string& text, const std::string& needle) {
    return needle.empty() || std::search(text.begin(), text.end(), needle.begin(), needle.end(), [](unsigned char a, unsigned char b) {
               return std::tolower(a) == std::tolower(b);
           }) != text.end();
}

// Whether each of the words is somewhere in the text, in any order.
inline bool contains_words(const std::string& text, const std::string& words) {
    for (std::size_t at = 0; (at = words.find_first_not_of(' ', at)) != words.npos;) {
        const std::size_t end = (std::min)(words.find(' ', at), words.size());
        if (!contains(text, words.substr(at, end - at))) return false;
        at = end;
    }
    return true;
}

// The local time of a FILETIME in UTC.
inline std::string clock_text(std::uint64_t time) {
    const FILETIME utc{static_cast<DWORD>(time), static_cast<DWORD>(time >> 32)};
    FILETIME local;
    SYSTEMTIME s;
    FileTimeToLocalFileTime(&utc, &local);
    FileTimeToSystemTime(&local, &s);
    char text[32];
    std::snprintf(text, sizeof(text), "%02d:%02d:%02d.%03d", s.wHour, s.wMinute, s.wSecond, s.wMilliseconds);
    return text;
}

}  // namespace lens
