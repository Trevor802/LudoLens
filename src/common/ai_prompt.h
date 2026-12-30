#pragma once
#include <filesystem>
#include <string>

#include "script/files.h"

// What the AI is told lies as Markdown in the folder ai next to the programs, so that it can be changed without building anew.
// It is read each time it is needed.
namespace lens::ai {

inline constexpr char kModding[] = "ai/modding.md", kChat[] = "ai/chat.md";

// Empty if there is no such file or nothing in it.
inline std::string prompt(const std::filesystem::path& programs, const char* name) {
    std::string text;
    if (!script::read_file(programs / name, text)) return {};
    std::erase(text, '\r');
    text.erase(text.find_last_not_of(" \t\n") + 1);
    return text;
}

}  // namespace lens::ai
