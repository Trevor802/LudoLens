#pragma once
#include <cstdint>
#include <filesystem>
#include <mutex>

#include "common/json.h"
#include "common/saves.h"

// What Lens.data keeps belongs to a save of the game: a script's data is written when the game writes its saves, and read
// when the game loads one. The files are next to the backups:   saves/<game>/mods/<slot>/<id of the mod>.json
// This is what all scripts in a game share. All of it may be called from any thread.
namespace lens::script::mod_data {

inline constexpr char kShared[] = "shared";  // in place of a slot, in games whose slots are not known

std::filesystem::path file(const std::filesystem::path& saves, const std::string& slot, const std::string& key);

void watch(const saves::Place& place);  // where the game writes
std::uint64_t written();                // grows when it has

// A script that has data has to follow what the game writes. Until all have, a backup would have old data.
void follow(const void* script, std::uint64_t until);
void leave(const void* script);
bool behind();

// After a backup was put back, what the scripts have in memory is of another time. It must not be written until they have
// read theirs anew, which is when the game loads that save; so each notes the number that restored() had then.
std::uint64_t restored();
bool write(const std::filesystem::path& file, const Json& data, std::uint64_t read_at);  // false if that failed

// While the files are copied or replaced, nobody writes them.
class Hold {
public:
    Hold();
    void replaced();

private:
    std::lock_guard<std::recursive_mutex> lock_;
};

}  // namespace lens::script::mod_data
