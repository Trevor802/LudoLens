#pragma once
#include <filesystem>
#include <string>
#include <vector>

#include "launcher/processes.h"

namespace launcher {

// A game on this computer that LudoLens could work with, whether it is running or not.
struct Game {
    enum class Source { Steam, Epic, Gog, Added } source = Source::Added;
    std::string name;           // UTF-8
    std::filesystem::path exe;  // the program that is the game, not one that only starts it
    std::wstring start;         // what to open to start it: an address of its store, or the program
    Engine engine = Engine::Other;
    bool x86 = false;
    bool anti_cheat = false;
};

// Looks through the libraries of Steam, Epic and GOG and the user's own list. Reads many small files, so not every frame.
std::vector<Game> find_games();

// The user's own list, a file next to the programs. The program may be the game or one that starts it.
// Returns false if there is no Unity or Unreal game in its folder. `exe` becomes the game itself.
bool add_game(std::filesystem::path& exe);
void remove_game(const std::filesystem::path& exe);

bool same_file(const std::filesystem::path& a, const std::filesystem::path& b);

}  // namespace launcher
