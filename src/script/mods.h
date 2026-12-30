#pragma once
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

// A mod is a folder in `mods`, next to `scripts`: a script together with the files that it brings into the game.
//     My House/mod.json    id, name, version, author, description, games, main, depends; all of it may be missing
//     My House/main.lua    runs while the mod is on
//     My House/lib/        modules for require(), if there are any
//     My House/assets/     what the script finds in Lens.assets
namespace lens::script {

// Numbers between dots; "1.2" is the same as "1.2.0", and "1.2-beta" comes before it. Less than, equal to or greater than 0.
int compare_versions(std::string_view a, std::string_view b);

// Another mod that has to run first.
struct Need {
    std::string id;
    std::string versions = "*";  // any, or conditions that all have to hold: ">=1.2 <2"
    bool allows(std::string_view version) const;
};

struct Mod {
    std::string folder;       // the name of its folder
    std::string id;           // what others and the settings know it by; the name of the folder if mod.json has none
    std::vector<Need> needs;
    std::string name, version, author, about;
    std::vector<std::string> games;  // empty: any
    std::string main = "main.lua";
    std::vector<std::string> files;  // all of its code, as paths within the folder
    std::string error;               // why it cannot run

    bool is_for(const std::vector<std::string>& names) const;  // what the running game is called
};

std::filesystem::path mods_beside(const std::filesystem::path& scripts);
// Reads everything except `files`, which it needs: they tell what main is if mod.json does not.
Mod read_mod(const std::filesystem::path& folder, std::vector<std::string> files);
// Makes a folder with what a mod needs. Returns the error, or an empty string.
std::string create_mod(const std::filesystem::path& mods, const std::string& name, const std::string& game);

// The mod in what was unpacked from a zip: the folder with its mod.json or main.lua, which may be within others. Empty if
// there is none, or more than one.
std::filesystem::path find_mod(const std::filesystem::path& unpacked);
// A name for its folder in `mods`, from that of the folder in the zip, or else of the zip.
std::string folder_name(const std::string& wanted);

}  // namespace lens::script
