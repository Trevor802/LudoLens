#pragma once
#include <windows.h>

#include <atomic>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "agent/pick.h"
#include "common/json.h"
#include "runtime/runtime.h"
#include "script/input.h"

namespace lens::script {

// One loaded script. Its code runs on the game's main thread, or inside hooked
// calls on the thread that makes them; loading and unloading happen on the host's thread, which
// therefore stays responsive. This class holds what does not depend on the language: looking up
// members, choosing overloads, hooks and stopping. lua_script.cpp does the rest.
class Script : public std::enable_shared_from_this<Script> {
public:
    enum class State { Starting, Running, Failed };

    Script(IRuntime& rt, std::string name) : rt_(rt), name_(std::move(name)) {}
    virtual ~Script() = default;
    Script(const Script&) = delete;

    // These belong to the host's thread. load() only queues the script's code; watch state().
    virtual std::string load() = 0;
    // First lets the script undo its changes with its onDisable(), if it got as far as running.
    // Interrupts code that does not end by itself. False if the script is stuck inside the game; its
    // memory must stay valid then, and unload() may be tried again.
    bool unload();
    virtual void tick() {}                       // about once a second
    virtual void keep_data() {}                  // several times a second: writes what Lens.data has if the game has saved
    // Runs a piece of code in the console, then `done` on the main thread, also after an error.
    virtual void evaluate(std::string /*code*/, std::function<void()> /*done*/) {}

    // Runs the script's onDraw() on the thread of the panel, which has begun a window. Busy: other code of the script was
    // running, try again with the next picture. After Failed, which is in the log, there is no onDraw() any more.
    enum class Drawn { Nothing, Fine, Busy, Failed };
    virtual Drawn draw_panel() { return Drawn::Nothing; }
    static std::string key_name(int key);  // to show; key_of() need not know it
    bool draws() const { return has_draw_ && state_ == State::Running; }

    State state() const { return state_; }
    std::string error() const;  // why it failed
    std::size_t hooks() const;
    std::vector<Input> inputs() const;  // see ScriptInfo::inputs

protected:
    struct Members {
        std::unordered_map<std::string, FieldInfo> fields;
        std::unordered_map<std::string, std::vector<MethodHit>> methods;  // most derived first
        std::uint64_t stamp{};                                            // of the class when they were read
    };
    struct Target {
        ObjectPtr object;  // null for the class itself
        Handle cls{};
    };
    struct Member {
        bool method = false;  // then there is no value
        Value value;
    };

    // Lets a thread run the script's code unless the script is being unloaded.
    class Gate {
    public:
        explicit Gate(Script& s);
        ~Gate();
        Gate(const Gate&) = delete;
        explicit operator bool() const { return open_; }

    private:
        Script& s_;
        bool open_;
    };
    static bool inside_gate();  // whether this thread is running some script's code

    int attach(const std::string& what, bool leave, const std::function<std::string(std::shared_ptr<CallObserver>)>& start);

    // ---- for the language to implement ----
    virtual void interrupt() = 0;  // makes running code end; called from the host's thread, repeatedly
    virtual void on_disable() = 0;  // calls the script's onDisable(), on the main thread
    virtual void close() = 0;      // frees the engine; no script code runs any more
    // A hooked call. `token` tells calls apart; when `keep`, on_leave or on_dropped follows with the same one.
    virtual void on_enter(int hook, std::int64_t token, const std::string& method, Call& call, bool keep) = 0;
    virtual void on_leave(int hook, std::int64_t token, const std::string& method, Call& call) = 0;
    virtual void on_dropped(std::int64_t token) = 0;  // the call ended with an exception

    // ---- the game, for scripts ----
    // All of these throw std::exception with a message for the script's author.
    ClassInfo find_class(const std::string& name);
    Member get(const Target& on, const std::string& name);
    void set(const Target& on, const std::string& name, const Value& value);
    bool has(const Target& on, const std::string& name);
    struct Results {
        std::vector<Value> values;  // what the method returns, unless it is void, then its ref and out parameters
        bool several = false;       // it has such parameters; otherwise there is one value, null for void
    };
    Results call_method(const Target& on, const std::string& name, const std::vector<Value>& args);
    Value call(const Target& on, const std::string& name, const std::vector<Value>& args) { return call_method(on, name, args).values.front(); }
    Value create(Handle cls, const std::vector<Value>& args);
    Value type_of(Handle cls);
    std::vector<Value> instances(Handle cls);
    Value item(const Target& on, std::size_t index);
    void set_item(const Target& on, std::size_t index, const Value& value);
    int hook(Handle cls, const std::string& name, bool leave);
    void unhook(int id);  // also ends listen()
    // Adds a listener to an event of an object; on_enter() follows each time. Only with Features::events.
    int listen(const Target& on, const std::string& name);

    // What is at a place in the picture, given in pixels, or else under the cursor: a struct, or null for nothing.
    Value pick(std::optional<std::pair<double, double>> at);
    Value selected();  // the object that the panel shows, or null
    // Draws a frame around an object, or removes this script's frame if there is none. `open`: also shows it in the panel.
    void show(const Value& object, bool open);
    // Puts lines into the world; see agent/drawings.h. Returns a number for the other two; they end with the script.
    int draw(std::vector<double> lines, const Value& on, std::uint32_t color);
    bool redraw(int id, std::vector<double> lines);  // false if it is gone
    void undraw(int id);
    // Plays a file; see agent/sounds.h. `options` is a struct or null. Returns a number for the other two; it ends with the script.
    int play(const std::string& file, const Value& options);
    bool change_sound(int id, const Value& options);  // false if it has ended
    bool sound_playing(int id) const;
    void stop_sound(int id);
    static int key_of(const std::string& name);  // "F", "F5", "Space", "Left"...; a mouse button is one of "LButton"..., the wheel "WheelUp" or "WheelDown"
    int add_input(std::vector<int> keys, Input::When when);  // only for inputs(); returns a number for the other one
    void remove_input(int id);
    void hold_back(int key, bool on);            // see main_thread::hold_back; ends with the script

    // Runs work that enters the game. Returns the error, or an empty string.
    static std::string attempt(const std::function<void()>& work);

    void log(LogKind kind, const std::string& text);
    void complain(const std::string& method, const std::string& error);  // logs it, unless empty
    void finish(const std::string& error);  // the script's own code has run; an empty text means success

    IRuntime& rt_;
    const std::string name_;
    std::atomic<bool> closing_{false};
    std::atomic<bool> cleans_up_{false};    // the language has something to undo itself, even if the script failed
    std::atomic<bool> has_draw_{false};     // the same for onDraw()
    std::atomic<bool> has_disable_{false};  // set before finish() if the script has an onDisable()

private:
    class Observer;

    void disable();
    std::shared_ptr<const Members> members(Handle cls);
    std::vector<MethodHit> named(const Members& all, const std::string& name) const;

    std::atomic<State> state_{State::Starting};
    std::atomic<int> inside_{0};  // threads that are running the script's code

    mutable std::mutex mutex_;  // never held while the game's code runs
    std::string error_;
    std::unordered_map<Handle, std::shared_ptr<const Members>> members_;
    std::map<int, std::shared_ptr<Observer>> observers_;
    std::map<int, int> held_back_;  // keys, and how often
    std::map<int, std::pair<std::vector<int>, Input::When>> inputs_;
    int next_input_ = 1;
    std::atomic<bool> shows_{false}, draws_{false}, plays_{false};
    std::unique_ptr<Picker> picker_;  // main thread only
    std::uint64_t log_second_ = 0;
    int log_count_ = 0;
};

// Returns the first syntax error, or an empty string.
std::string check_lua(const std::string& name, const std::string& source);
// Where a script finds other files.
struct Surroundings {
    std::filesystem::path scripts;     // the folder with all scripts
    std::vector<std::string> modules;  // where require() looks, within that; each ends with a slash or is empty
    std::string assets;                // Lens.assets
    std::function<void(Json)> tell{};  // Lens.saves.tell, only for the helper of the panel
    std::filesystem::path memory{};    // the settings file with what Lens.config keeps; empty: nothing is kept
    std::string key{};                 // the name of the script or mod there
};
std::shared_ptr<Script> make_lua(IRuntime& rt, std::string name, std::string source, Surroundings around);

}  // namespace lens::script
