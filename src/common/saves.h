#pragma once
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "common/json.h"

// Finds the saves of a game, keeps copies of them and puts these back. It only moves files and knows nothing of what is
// in them, so it does the same for every game. Nothing here waits for the game: whoever calls it sees to it that the
// game does not write at that moment.
namespace lens::saves {

struct Place {
    std::filesystem::path folder;
    // Which files in it, as paths with / that may have * and ?, such as "Save*.sav"; one with ! before it leaves out
    // files that others include. Empty: all of them, for a folder that has nothing but saves.
    std::vector<std::string> files;
    std::string source;  // who says so: "script", "user", "steam" or "engine"
};

struct File {
    std::string path;  // within the folder, with /
    std::uint64_t size = 0;
    std::filesystem::file_time_type time{};
    bool operator==(const File&) const = default;
};
// The saves that are there now, sorted by path. Logs and what Steam puts there do not count.
// Throws std::runtime_error, as all that follow, with a text for the user.
std::vector<File> files(const Place& place);

std::int64_t seconds(std::filesystem::file_time_type time);  // since 1970

struct Backup {
    std::string id;    // the name of its folder
    std::string name;  // from the user; may be empty
    bool automatic = false;
    std::int64_t made = 0, saved = 0;  // when this copy was made, and when the game last wrote one of the files; seconds since 1970
    std::uint64_t size = 0;
    std::size_t count = 0;
    std::optional<std::vector<std::string>> patterns;  // Place::files when it was made
    Json info;  // what the script of the game said about it
};

// A folder with the backups of one game:   <id>/backup.json   <id>/files/...   <id>/mods/...
// Next to them is `mods`, what mods keep for each save; see script/mod_data.h. It is copied and put back with the saves.
class Store {
public:
    static constexpr std::size_t kAutomatic = 10;  // so many automatic ones are kept

    explicit Store(std::filesystem::path folder) : folder_(std::move(folder)) {}

    std::vector<Backup> list() const;  // the newest first; what is broken is left out
    // `nullopt` if a file changed in the meantime: then try again a little later.
    std::optional<Backup> make(const Place& from, const std::string& name, bool automatic, const Json& info);
    // Makes the saves what they were: also those go that are newer than the backup, but nothing that did not count as a
    // save when it was made. Before that, it makes an automatic
    // backup of what is there and returns it, unless there was nothing. If anything fails, everything is as before.
    std::optional<Backup> restore(const std::string& id, const Place& to);
    void rename(const std::string& id, const std::string& name);  // an automatic one is kept from then on
    void remove(const std::string& id);                           // to the recycle bin

private:
    std::filesystem::path at(const std::string& id) const;
    std::optional<Backup> copy(const Place& from, const std::string& name, bool automatic, const Json& info);
    void prune();

    const std::filesystem::path folder_;
};

// Windows tells it when one of the files of a place changes.
class Watch {
public:
    Watch();
    ~Watch();
    Watch(const Watch&) = delete;
    void on(const Place& place);  // nothing happens if it is on that one already; a folder that is not there is tried again
    bool changed();               // since the last call

private:
    struct Request;
    std::unique_ptr<Request> request_;
    Place place_;
};

// ---- where the saves are ----

// Where the folders are that Steam gives numbers in its lists; a missing one is empty.
struct Roots {
    std::filesystem::path remote, game, documents, local, roaming, saved_games, low;
};
// What a remotecache.vdf says, in which Steam keeps the files of a game it has in the cloud. Only what is there counts.
std::optional<Place> from_steam(std::string_view record, const Roots& roots);
// Looks for the saves of a game by its program: what Steam knows, then `usual`, where games of this engine have them.
// These are guesses; the user should see them before anything is put back there.
std::vector<Place> find(const std::filesystem::path& program, const std::filesystem::path& usual);

// The place that the user has agreed to, in the settings of the game.
std::optional<Place> remembered(const std::filesystem::path& settings);
bool remember(const std::filesystem::path& settings, const std::optional<Place>& place);

bool matches(std::string_view path, std::string_view pattern);  // * and ? do not go over a /; upper and lower case are the same

}  // namespace lens::saves
