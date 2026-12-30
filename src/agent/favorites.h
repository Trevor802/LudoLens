#pragma once
#include <filesystem>
#include <string>
#include <vector>

#include "runtime/runtime.h"

namespace lens {

// Classes the user wants at hand, kept in the settings. Those of the engine count for every game,
// others only for the game they were added in.
class Favorites {
public:
    // `shared` is the settings file for all games, `own` that of this one. At first there are a few common ones.
    Favorites(std::filesystem::path shared, std::filesystem::path own);

    bool contains(const ClassInfo& cls) const;
    // Adds or removes a class. False if the file cannot be written; then nothing changes.
    bool toggle(const ClassInfo& cls);
    // Those that exist in this game, in the order they were added.
    std::vector<ClassInfo> among(const std::vector<ClassInfo>& classes) const;

private:
    struct Entry {
        std::string image, name;  // only `name` for classes of the engine
        bool operator==(const Entry&) const = default;
    };
    Entry entry_of(const ClassInfo& cls) const;
    void load();

    const std::filesystem::path shared_, own_;
    std::vector<Entry> entries_;
};

}  // namespace lens
