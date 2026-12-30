#pragma once
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "common/json.h"
#include "runtime/runtime.h"
#include "script/folders.h"
#include "script/input.h"
#include "script/mods.h"

namespace lens::script {

class Script;
struct Surroundings;

struct ScriptInfo {
    enum class State { Stopped, Starting, Running, Failed, Stuck };
    std::string file;
    State state = State::Stopped;
    std::string error;
    int reloads = 0;
    std::size_t hooks = 0;
    bool wanted = false;  // the user started it; a failed script starts again when its file changes
    std::shared_ptr<const Mod> mod;  // if this is the main script of one
    std::string blocked;             // why a mod cannot run although nothing is wrong with it: what it needs is not there
    std::vector<Input> inputs;       // what it listens to, each once
    bool draws = false;              // it has an onDraw(); see ScriptHost::draw()
};

// A mod from a zip that is not installed yet.
struct Offer {
    std::string error;                // then there is nothing else
    std::shared_ptr<const Mod> mod;   // its folder is the one that it will get
    bool fits = true;                 // for the running game
    std::string replaces;             // the main script of the one that is there already, as in ScriptInfo::file; empty: it is new
    std::string version;              // of that one
    std::vector<std::string> misses;  // what it needs and is not there, to be shown
};

// Runs the scripts of one folder and those within it, and the mods in the folder next to it, and loads them again when
// their files change. All functions may be called from any thread and return at once, except shutdown().
class ScriptHost {
public:
    using Discard = std::function<bool(const std::filesystem::path&)>;  // gets rid of a file or folder; false if it is still there
    // `memory` is the settings file of the game, which says what is on; without one nobody remembers.
    ScriptHost(IRuntime& rt, std::filesystem::path folder, Discard discard = recycle, std::filesystem::path memory = {});
    ~ScriptHost();
    ScriptHost(const ScriptHost&) = delete;

    std::vector<ScriptInfo> list() const;
    const std::filesystem::path& folder() const { return folder_; }
    const std::filesystem::path& mods_folder() const { return mods_; }
    // Starts the mods and scripts that were on in this game the last time, unless the game broke down right after that.
    // Scripts are remembered only from then on.
    void start_remembered() { command({Command::StartRemembered, {}}); }
    // Whether all of these have finished loading, or failed.
    bool settled() const;
    // Loads those again that failed: at the very start of a game, what they look for may not be there yet.
    void retry_failed() { command({Command::RetryFailed, {}}); }
    void start(const std::string& file) { command({Command::Start, file}); }
    void stop(const std::string& file) { command({Command::Stop, file}); }
    // Stops a script and moves its file, or the whole folder of a mod, to the recycle bin. If that fails it stays in the list, with the error.
    void remove(const std::string& file) { command({Command::Remove, file}); }
    // Writes a small script to begin with into the folder of this game. Returns its name, or an empty string if that failed.
    std::string create();
    // Makes a mod for this game and gives the name of its main script. Returns the error, or an empty string.
    std::string create_mod(const std::string& name, std::string& file);
    // Installs a mod in two steps, so that the user can see first what it is. `unpacked` is a folder on the same drive as
    // the mods, with result.json and files/, made by the injector's --unpack; it is gone after an install() without an error, or drop().
    // `done` is called from the thread of the host.
    void examine(const std::filesystem::path& unpacked, std::function<void(Offer)> done);
    void install(const std::filesystem::path& unpacked, std::function<void(std::string error)> done);  // a mod that is there goes to the recycle bin
    void drop(const std::filesystem::path& unpacked);
    // Runs the onDraw() of a script inside the current window of ImGui. False if it has to wait for the next picture.
    bool draw(const std::string& file);
    // Runs a piece of Lua in the console, a script without a file that starts with the first use.
    // `done` is called when it has run, also if that failed, but never if the script gets stuck or is reset before.
    void evaluate(const std::string& code, std::function<void()> done = {}) { command({Command::Evaluate, code, std::move(done)}); }
    void reset_console() { command({Command::Reset, {}}); }
    ScriptInfo console() const;
    // The panel has a script of its own that is in no list, for what only Lua can do. It starts with the first use; what
    // it hands to Lens.saves.tell() comes out of answers(), once.
    void ask(const std::string& code) { command({Command::Ask, code}); }
    std::vector<Json> answers();
    void reset_helper() { command({Command::ResetHelper, {}}); }
    // Runs something on the thread of the host, such as work with files that would hold up the picture.
    void run(std::function<void()> work) { command({Command::Run, {}, std::move(work)}); }
    static bool is_script(const std::string& file);  // by its name

    // Stops every script. False if one is stuck inside the game: then the DLL must stay loaded.
    bool shutdown();

private:
    struct Command {
        enum Kind { Start, Stop, Remove, Evaluate, Reset, StartRemembered, RetryFailed, Ask, ResetHelper, Run } kind;
        std::string text;  // the file or the code
        std::function<void()> done{};
    };
    struct Stamp {
        std::filesystem::file_time_type time{};
        std::uintmax_t size = 0;
        bool operator==(const Stamp&) const = default;
    };
    struct Entry {
        ScriptInfo info;
        Stamp seen, loaded;
        bool present = false;
        std::shared_ptr<Script> script;
        std::string told;  // what the log has about `blocked`
    };

    std::string name_of(const std::filesystem::path& path) const;
    std::map<std::string, Entry>::iterator find(std::string name);
    void command(Command c);
    void run_console(const Command& c);
    void run_helper(const Command& c);
    bool wake(Entry& entry, const char* name, std::function<void(Json)> tell = {});  // starts a script without a file; false if that failed
    void work();
    void scan();
    void scan_mods();
    void restore();
    void remember(bool trying);
    Surroundings around(const ScriptInfo& info);
    Entry* mod_with(const std::string& id);  // of those for this game
    // Why a mod cannot run now because of others, or an empty string. `waits`: they have not finished starting.
    std::string obstacle(const Entry& entry, bool& waits);
    bool needs_itself(const Mod& mod);
    std::vector<const Mod*> needed_by(const Mod& mod);  // also what those need
    void turn_on(Entry& entry);        // with all that it needs
    void release(const Entry& entry);  // stops those that need this mod; they start again when it is back
    void adopt(const std::string& before, const std::string& id);  // the id of a mod is another one now
    void load(Entry& entry);
    void remove(Entry& entry);
    Offer offer(const std::filesystem::path& unpacked, std::filesystem::path& from);
    std::string put(const std::filesystem::path& unpacked);
    bool unload(Entry& entry);  // false when stuck
    void refresh(Entry& entry);
    void report(Entry& entry, const std::string& error);

    IRuntime& rt_;
    const std::filesystem::path folder_, mods_, memory_;
    const Discard discard_;
    const std::vector<std::string> games_;  // what the running game is called
    std::map<std::string, Entry> entries_;  // these belong to the worker
    std::set<const Entry*> releasing_;      // within release(): mods that need each other must not go round in circles
    Entry console_, helper_;
    struct Answers {
        std::mutex mutex;
        std::vector<Json> list;
    };
    const std::shared_ptr<Answers> answers_ = std::make_shared<Answers>();
    std::set<std::string> on_;  // the mods and scripts that are to run, by their keys
    bool started_ = false;      // after start_remembered()
    std::chrono::steady_clock::time_point trying_{};  // until then those that have just started are on trial

    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::vector<ScriptInfo> shown_;
    std::map<std::string, std::shared_ptr<Script>> drawers_;  // those that have an onDraw()
    ScriptInfo shown_console_;
    std::deque<Command> commands_;
    bool settled_ = false;
    bool ending_ = false, ended_ = false, clean_ = true;
    std::thread worker_;
};

}  // namespace lens::script
