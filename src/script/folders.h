#pragma once
#include <filesystem>
#include <string>
#include <vector>

// The scripts folder has one folder for scripts that fit any game, General, and one for each game.
namespace lens::script {

// What the running game may be called: first the best name for a folder, then the others, such as that of its program.
std::vector<std::string> game_names();
std::vector<std::string> names_from(const std::filesystem::path& program);
// Whether a folder with this name is for the game. Only letters and digits count.
bool is_for(const std::string& folder, const std::vector<std::string>& names);
// The folder for this game's scripts within `root`: the one that exists, or else the name for a new one.
std::string game_folder(const std::filesystem::path& root, const std::vector<std::string>& names);

// The folder for pictures and other files that scripts bring into the game. It is next to the one with the scripts, and
// has the same folders in it. Scripts get it as Lens.assets, in UTF-8 with slashes.
std::filesystem::path assets_beside(const std::filesystem::path& scripts);
std::string slashed(const std::filesystem::path& path);
bool is_file_name(const std::string& name);  // whether Windows allows it

// Files of mods are known by their path from the scripts folder, "../mods/House/main.lua". This is how to show it.
inline std::string shown(const std::string& file) { return file.starts_with("../") ? file.substr(3) : file; }

// Moves a file or folder to the recycle bin. False if it is still there.
bool recycle(const std::filesystem::path& file);

// The first comment in a script, which says what it does.
std::string description(const std::string& source);

}  // namespace lens::script
