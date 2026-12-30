#pragma once
#include <filesystem>
#include <string>
#include <vector>

#include "agent/ai_speech.h"

// Conversations of the chat, kept as one JSON file each in chats/<game>/ next to the programs.
namespace lens::history {

struct Chat {
    std::filesystem::path file;
    std::string title;    // the first line that the user wrote
    std::string program;  // "claude" or "codex", which answered last
    std::filesystem::file_time_type changed;
};

std::filesystem::path fresh_file(const std::filesystem::path& folder);  // named after the time
bool save(const std::filesystem::path& file, const std::string& program, const std::vector<AiEntry>& entries);
bool load(const std::filesystem::path& file, std::vector<AiEntry>& entries);
std::vector<Chat> list(const std::filesystem::path& folder);  // the newest first

// The file that a call of a tool was about, as the editor names it, or an empty text. `detail` is what the tool was asked for.
std::string file_of(const std::string& tool, const std::string& detail);

}  // namespace lens::history
