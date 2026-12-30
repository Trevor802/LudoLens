#pragma once
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

namespace lens {

// The files that belong to a 3D model in an OBJ file: its .mtl files and the pictures that these name. Only existing ones.
inline std::vector<std::filesystem::path> obj_files(const std::filesystem::path& obj) {
    std::vector<std::filesystem::path> out;
    // The rest of each line that starts with `word`. Large models have millions of other lines, so this has to be quick.
    const auto named = [](const std::filesystem::path& file, const std::string& word) {
        std::vector<std::string> names;
        std::ifstream in(file, std::ios::binary);
        for (std::string line; std::getline(in, line);) {
            const auto start = line.find_first_not_of(" \t");
            if (start == line.npos || line.compare(start, word.size(), word) != 0 || line.size() <= start + word.size()) continue;
            if (line[start + word.size()] != ' ' && line[start + word.size()] != '\t') continue;
            const auto from = line.find_first_not_of(" \t", start + word.size()), to = line.find_last_not_of(" \t\r");
            if (from != line.npos && to >= from) names.push_back(line.substr(from, to - from + 1));
        }
        return names;
    };
    const auto add = [&](const std::filesystem::path& folder, std::string name) {
        std::error_code error;
        std::filesystem::path given;
        try {
            given = std::u8string(name.begin(), name.end());
        } catch (const std::system_error&) {  // not UTF-8, so perhaps the code page of this computer
            given = name;
        }
        // Many programs write paths of the computer they ran on.
        for (const auto& file : {folder / given, folder / given.filename()})
            if (std::filesystem::is_regular_file(file, error)) {
                out.push_back(file.lexically_normal());
                return true;
            }
        return false;
    };
    for (const std::string& library : named(obj, "mtllib")) {
        if (!add(obj.parent_path(), library)) continue;
        const std::filesystem::path mtl = out.back();
        for (std::string picture : named(mtl, "map_Kd")) {
            if (picture.starts_with('-')) picture = picture.substr(picture.find_last_of(" \t") + 1);  // options come first
            add(mtl.parent_path(), picture);
        }
    }
    return out;
}

}  // namespace lens
