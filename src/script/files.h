#pragma once
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

namespace lens::script {

inline std::string utf8(const std::filesystem::path& path) {
    const auto text = path.u8string();
    return {text.begin(), text.end()};
}
inline std::filesystem::path from_utf8(const std::string& text) { return std::filesystem::path(std::u8string(text.begin(), text.end())); }

inline bool read_file(const std::filesystem::path& path, std::string& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    out.assign(std::istreambuf_iterator<char>(in), {});
    if (out.starts_with("\xEF\xBB\xBF")) out.erase(0, 3);
    return !in.bad();
}

}  // namespace lens::script
