#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <functional>
#include <mutex>
#include <new>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#include "agent/main_thread.h"
#include "common/json.h"
#include "common/language.h"
#include "common/saves.h"
#include "script/mod_data.h"
#include "common/settings.h"
#include "lauxlib.h"
#include "lua.h"
#include "lualib.h"
#include "script/files.h"
#include "script/folders.h"
#include "script/lua_imgui.h"
#include "script/lua_memory.h"
#include "script/prelude.h"
#include "script/script.h"

// Lua is compiled as C++, so its errors are exceptions and destructors run.
//
// Hooks run on whatever thread calls the method, so several threads may be inside one script. A lock
// protects the Lua state, and every entry gets a coroutine, and with it a stack, of its own. The lock is
// released while the game's code runs (see game()): that code may wait for another thread, which in turn
// may be waiting to enter the script.
namespace lens::script {
namespace {

namespace fs = std::filesystem;

const char kObject[] = "lens.object", kClass[] = "lens.class";  // metatables
const char kObjects[] = "lens.objects";   // registry: identity -> object, weak
const char kClasses[] = "lens.classes";   // registry: handle -> class
const char kMethods[] = "lens.methods";   // registry: name -> function that calls the method on its first argument
const char kHooks[] = "lens.hooks";       // registry: hook -> {enter, leave}
const char kNative[] = "lens.native";     // registry: what the prelude was given
const char kPreludeName[] = "=lens";
Json json_of(lua_State* L, int at, int depth = 0);

// Data of a script that has just ended, which its next version goes on with.
struct Handed {
    std::string slot;
    Json data;
    std::uint64_t read_at = 0;
    std::chrono::steady_clock::time_point at{};
};
std::mutex g_handed_lock;
std::map<std::string, Handed> g_handed;  // by their keys

std::atomic<const void*> g_saving{nullptr};  // the script that works with the saves; only one may at a time
constexpr double kSlowDraw = 2;          // milliseconds of onDraw() on average, from which there is a warning
constexpr int kInstructions = 1000;       // between two looks at whether to stop

struct Object {
    ObjectPtr object;
    Handle cls;
};
struct Class {
    Handle handle;
    std::string name;
};

bool same(const Value& a, const Value& b) {
    if (a.kind != b.kind) return false;
    switch (a.kind) {
        case Value::Kind::Null: return true;
        case Value::Kind::Bool: return a.truth == b.truth;
        case Value::Kind::Int: return a.integer == b.integer;
        case Value::Kind::Uint: return a.natural == b.natural;
        case Value::Kind::Real: return a.real == b.real || (std::isnan(a.real) && std::isnan(b.real));
        case Value::Kind::Text: return a.text == b.text;
        case Value::Kind::Object: return a.object->identity() == b.object->identity();
        case Value::Kind::Struct:
            return std::equal(a.fields.begin(), a.fields.end(), b.fields.begin(), b.fields.end(),
                              [](const auto& x, const auto& y) { return x.first == y.first && same(x.second, y.second); });
    }
    return false;
}

// Raises an error at the line of the script, not at one of the prelude.
[[noreturn]] void fail(lua_State* L, const std::string& message) {
    std::string where;
    lua_Debug d;
    for (int level = 0; where.empty() && lua_getstack(L, level, &d); ++level) {
        lua_getinfo(L, "Sl", &d);
        if (d.currentline > 0 && std::string_view(d.source) != kPreludeName) where = std::string(d.short_src) + ":" + std::to_string(d.currentline) + ": ";
    }
    where += message;
    lua_pushlstring(L, where.data(), where.size());
    lua_error(L);
    std::abort();  // not reached
}

// The message handler of protected calls: adds where the script was.
int trace(lua_State* L) {
    std::string text = luaL_tolstring(L, 1, nullptr);
    std::string frames;
    int count = 0;
    lua_Debug d;
    for (int level = 1; count < 12 && lua_getstack(L, level, &d); ++level) {
        lua_getinfo(L, "Sln", &d);
        if (d.currentline <= 0 || std::string_view(d.source) == kPreludeName) continue;
        frames += "\n    at " + std::string(d.name ? d.name : "<main>") + " (" + d.short_src + ":" + std::to_string(d.currentline) + ")";
        ++count;
    }
    if (count > 1) text += frames;
    lua_pushlstring(L, text.data(), text.size());
    return 1;
}

class LuaScript final : public Script {
public:
    LuaScript(IRuntime& rt, std::string name, std::string source, Surroundings around)
        : Script(rt, std::move(name)), source_(std::move(source)), around_(std::move(around)) {}

    std::string load() override;
    void tick() override;
    void evaluate(std::string code, std::function<void()> done) override;
    Drawn draw_panel() override;

private:
    using Work = std::function<void(lua_State*)>;

    // One visit of a thread.
    class Entry {
    public:
        explicit Entry(LuaScript& s) : s_(s) {
            s_.lock_.lock();
            begin();
        }
        Entry(LuaScript& s, std::adopt_lock_t) : s_(s) { begin(); }
    private:
        void begin() {
            if (s_.idle_.empty()) {
                L = lua_newthread(s_.main_);
                luaL_ref(s_.main_, LUA_REGISTRYINDEX);
            } else {
                L = s_.idle_.back();
                s_.idle_.pop_back();
            }
        }
        LuaScript& s_;

    public:
        ~Entry() {
            lua_settop(L, 0);
            s_.idle_.push_back(L);
            s_.lock_.unlock();
        }
        Entry(const Entry&) = delete;
        lua_State* L;
    };
    struct Unlocked {
        explicit Unlocked(LuaScript& s) : s_(s) { s_.lock_.unlock(); }
        ~Unlocked() { s_.lock_.lock(); }
        Unlocked(const Unlocked&) = delete;
        LuaScript& s_;
    };

    static LuaScript& of(lua_State* L) { return **static_cast<LuaScript**>(lua_getextraspace(L)); }
    std::shared_ptr<LuaScript> self() { return std::static_pointer_cast<LuaScript>(shared_from_this()); }

    static void not_while_drawing(lua_State* L) {
        if (Drawing::active()) fail(L, tr("onDraw() runs beside the game and cannot use it. Keep what you show in variables, and change the game with queue(function() ... end)",
                                          "onDraw() 和游戏同时运行，不能在里面使用游戏。要显示的内容先存进变量，要改游戏请用 queue(function() ... end)"));
    }
    // Runs work that enters the game; its errors become Lua errors.
    static void game(lua_State* L, const std::function<void()>& work) {
        LuaScript& s = of(L);
        if (s.closed_) fail(L, "the script is being stopped");
        not_while_drawing(L);
        std::string error;
        {
            const Unlocked unlocked(s);
            error = attempt(work);
        }
        if (!error.empty()) fail(L, error);
    }

    // Runs work that uses Lua. Returns the error, or an empty string.
    static std::string protect(lua_State* L, const Work& work) {
        const int top = lua_gettop(L);
        lua_pushcfunction(L, trace);
        lua_pushcfunction(L, [](lua_State* l) {
            const auto* f = static_cast<const Work*>(lua_touserdata(l, 1));
            lua_settop(l, 0);
            (*f)(l);
            return 0;
        });
        lua_pushlightuserdata(L, const_cast<Work*>(&work));
        std::string error;
        if (lua_pcall(L, 1, 0, top + 1) != LUA_OK) {
            const char* text = lua_tostring(L, -1);
            error = text && *text ? text : "?";
        }
        lua_settop(L, top);
        return error;
    }

    // Enters the script on this thread, unless it is being stopped.
    template <class F> void visit(F report, const Work& work) {
        const Gate gate(*this);
        if (!gate) return;
        std::string error;
        {
            Entry e(*this);
            error = protect(e.L, work);
        }
        if (!stop_) report(error);
    }

    void interrupt() override { stop_ = true; }
    void on_disable() override;
    void close() override;
    void on_enter(int hook, std::int64_t token, const std::string& method, Call& call, bool keep) override;
    void on_leave(int hook, std::int64_t token, const std::string& method, Call& call) override;
    void on_dropped(std::int64_t token) override;

    void open(lua_State* L);
    void post_tasks();

    // ---- values ----
    static void push(lua_State* L, const Value& v);
    static void push_class(lua_State* L, const ClassInfo& info);
    static Value read(lua_State* L, int index, int depth = 0);
    static std::vector<Value> read_from(lua_State* L, int first);
    static void* check(lua_State* L, int index, const char* type, const char* message) {
        if (void* p = luaL_testudata(L, index, type)) return p;
        fail(L, message);
    }
    static Object& object_at(lua_State* L, int index) { return *static_cast<Object*>(check(L, index, kObject, tr("An object of the game is needed here", "这里需要一个游戏对象"))); }
    static Class& class_at(lua_State* L, int index) { return *static_cast<Class*>(check(L, index, kClass, tr("A class from Lens.class() is needed here", "这里需要 Lens.class() 得到的类"))); }

    // ---- functions for Lua ----
    static int object_index(lua_State* L);
    static int object_newindex(lua_State* L);
    static int object_length(lua_State* L);
    static int object_pairs(lua_State* L);
    static int object_next(lua_State* L);
    static int object_text(lua_State* L);
    static int object_method(lua_State* L);
    static int concat(lua_State* L);
    static int class_index(lua_State* L);
    static int class_newindex(lua_State* L);
    static int class_call(lua_State* L);
    static int push_all(lua_State* L, const Results& r);
    static int class_method(lua_State* L);
    static int find(lua_State* L);
    static int class_of(lua_State* L);
    static int type_object(lua_State* L);
    static int all_instances(lua_State* L);
    static int add_hook(lua_State* L);
    static int remove_hook(lua_State* L);
    static int add_listener(lua_State* L);
    static int clean_up(lua_State* L);
    static int write_log(lua_State* L);
    static int wake(lua_State* L);
    static int now(lua_State* L);
    static int remembered(lua_State* L);
    static int remember(lua_State* L);
    void write_kept();
    static int sleep(lua_State* L);
    static int synchronize(lua_State* L);
    static int in_main_thread(lua_State* L);
    static int pick_at(lua_State* L);
    static int selected_object(lua_State* L);
    static int show_object(lua_State* L);
    static int frame_object(lua_State* L);
    static int draw_lines(lua_State* L);
    static int redraw_lines(lua_State* L);
    static int undraw_lines(lua_State* L);
    static int play_sound(lua_State* L);
    static int change_sound_of(lua_State* L);
    static int is_playing(lua_State* L);
    static int end_sound(lua_State* L);
    static int key(lua_State* L);
    static int pressed(lua_State* L);
    static int turned(lua_State* L);
    static int gamepad_sticks(lua_State* L);
    static int hold(lua_State* L);
    static int listens(lua_State* L);
    static int deaf(lua_State* L);
    static int mode(lua_State* L);
    static int searcher(lua_State* L);
    static void add_saves(lua_State* L);
    static int open_data(lua_State* L);
    static int watch_saves(lua_State* L);
    void keep_data() override;
    void write_data();
    void gather(std::uint64_t written);
    fs::path saves_folder() const { return around_.scripts.parent_path() / "saves" / from_utf8(game_names().front()); }
    static int handler(lua_State* L);
    static lua_Integer length_of(lua_State* L, const Object& o);

    const std::string source_;
    const Surroundings around_;
    std::timed_mutex lock_;  // for everything below that belongs to Lua
    lua_State* main_ = nullptr;
    std::vector<lua_State*> idle_;
    std::unordered_map<std::int64_t, int> calls_;  // token -> reference to the table of a call in progress
    std::atomic<bool> stop_{false};                // running code has to end
    bool closed_ = false;                          // only finalizers run any more
    std::mutex kept_lock_;
    std::map<std::string, Json> kept_;  // changes to what Lens.config keeps that are not in the file yet; Null: the default again
    // What Lens.data has, see script/mod_data.h. These are guarded by kept_lock_ as well.
    std::string slot_;                // the one that the data is of; empty: none, or no data is used
    std::uint64_t read_at_ = 0;       // mod_data::restored() when it was read
    std::optional<std::pair<std::string, Json>> data_;  // for this slot, not in the file yet
    std::uint64_t data_until_ = 0;    // as of this number of mod_data::written()
    std::atomic<bool> has_data_{false};
    std::atomic<std::uint64_t> asked_{0};  // up to this number of mod_data::written()
    // Only for the thread of the host.
    std::chrono::steady_clock::time_point asked_at_{};
    std::string last_data_;
    // Only for the thread of the panel.
    std::chrono::steady_clock::duration draw_time_{};
    int draw_count_ = 0;
    bool draw_slow_ = false;
    PTP_POOL pool_ = nullptr;  // our own, so that no thread stays behind in the game
    HANDLE clock_ = nullptr;  // rings the alarm
    PTP_WAIT alarm_ = nullptr;
    std::atomic<bool> tasks_posted_{false};
};

// ---- loading and stopping ----

std::string LuaScript::load() {
    if (pool_ = CreateThreadpool(nullptr); pool_) {
        SetThreadpoolThreadMaximum(pool_, 1);
        TP_CALLBACK_ENVIRON where;
        InitializeThreadpoolEnvironment(&where);
        SetThreadpoolCallbackPool(&where, pool_);
        // The timers of thread pools can be 15 ms late, which would leave out frames. Windows has exact ones since 2018.
        clock_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        if (!clock_) clock_ = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
        if (clock_) alarm_ = CreateThreadpoolWait([](PTP_CALLBACK_INSTANCE, void* p, PTP_WAIT, TP_WAIT_RESULT) { static_cast<LuaScript*>(p)->post_tasks(); }, this, &where);
    }
    main_ = luaL_newstate();
    if (!alarm_ || !main_) return "not enough memory";
    *static_cast<LuaScript**>(lua_getextraspace(main_)) = this;  // coroutines inherit this and the hook
    lua_sethook(main_, [](lua_State* L, lua_Debug*) {
        if (Drawing::late()) {
            lua_sethook(L, lua_gethook(L), LUA_MASKCOUNT, 1);  // as below; draw_panel() puts it back
            luaL_error(L, "onDraw() takes too long");
        }
        if (!of(L).stop_) return;
        lua_sethook(L, lua_gethook(L), LUA_MASKCOUNT, 1);  // so that a pcall() around it cannot go on either
        luaL_error(L, "stopped");
    }, LUA_MASKCOUNT, kInstructions);
    if (const std::string error = protect(main_, [this](lua_State* L) { open(L); }); !error.empty()) return error;
    main_thread::post([s = self()] {
        s->visit([&](const std::string& error) { s->finish(error); }, [&](lua_State* L) {
            if (luaL_loadbufferx(L, s->source_.data(), s->source_.size(), ("@" + s->name_).c_str(), "t") != LUA_OK) lua_error(L);
            lua_call(L, 0, 0);
            if (lua_getglobal(L, "onEnable") == LUA_TFUNCTION) lua_call(L, 0, 0);
            s->has_disable_ = lua_getglobal(L, "onDisable") == LUA_TFUNCTION;
            s->has_draw_ = lua_getglobal(L, "onDraw") == LUA_TFUNCTION;
        });
    });
    return {};
}

Script::Drawn LuaScript::draw_panel() {
    const Gate gate(*this);
    if (!gate || !draws()) return Drawn::Nothing;
    // Other code of the script may hold it for long, or not end at all; the panel has to go on.
    if (!lock_.try_lock_for(std::chrono::milliseconds(20))) return Drawn::Busy;
    const auto start = std::chrono::steady_clock::now();
    std::string error;
    {
        const Entry e(*this, std::adopt_lock);
        lua_gc(e.L, LUA_GCSTOP, 0);  // objects of the game are let go of on its own threads
        const Drawing drawing(0.2);
        error = protect(e.L, [](lua_State* L) {
            if (lua_getglobal(L, "onDraw") != LUA_TFUNCTION) return;
            lua_call(L, 0, 0);
            if (const std::string open = Drawing::left_open(); !open.empty()) luaL_error(L, "onDraw() has to end each %s", open.c_str());
        });
        lua_sethook(e.L, lua_gethook(e.L), LUA_MASKCOUNT, kInstructions);
        lua_gc(e.L, LUA_GCRESTART, 0);
    }
    if (error.empty() || stop_) {
        // On average, as other programs can hold up a single one.
        draw_time_ += std::chrono::steady_clock::now() - start;
        if (++draw_count_ < 120) return Drawn::Fine;
        const double ms = std::chrono::duration<double, std::milli>(draw_time_).count() / draw_count_;
        draw_count_ = 0, draw_time_ = {};
        if (ms > kSlowDraw && !draw_slow_) {
            draw_slow_ = true;
            char text[16];
            std::snprintf(text, sizeof(text), "%.1f", ms);
            log(LogKind::Warning, tr("onDraw() is slow, in milliseconds: ", "onDraw() 太慢，每次要用的毫秒数：") + std::string(text) +
                tr(". Hooks and timers of this script wait for it, and the game with them. Draw less, or fold parts away", "。这个脚本的挂钩和定时器要等它，游戏也会跟着等。请少画一些，或者把一部分折叠起来"));
        }
        return Drawn::Fine;
    }
    has_draw_ = false;
    complain("onDraw", error);
    return Drawn::Failed;
}

void LuaScript::on_disable() {
    visit([&](const std::string& error) { complain("onDisable", error); }, [](lua_State* L) {
        if (of(L).state() == State::Running && lua_getglobal(L, "onDisable") == LUA_TFUNCTION) lua_call(L, 0, 0);
    });
    visit([&](const std::string& error) { complain("lens", error); }, [](lua_State* L) {
        lua_getfield(L, LUA_REGISTRYINDEX, kNative);
        if (lua_getfield(L, -1, "leave") == LUA_TFUNCTION) lua_call(L, 0, 0);
    });
    if (!has_data_) return;
    gather(mod_data::written());
    std::lock_guard lock(kept_lock_);
    // What the game has not saved yet is not written, but a script that is only loaded again goes on with it.
    if (data_ && slot_ != mod_data::kShared) {
        std::lock_guard other(g_handed_lock);
        g_handed[around_.key] = {data_->first, data_->second, read_at_, std::chrono::steady_clock::now()};
        data_.reset();
    }
}

void LuaScript::close() {
    write_kept();
    write_data();
    mod_data::leave(this);
    const void* mine = this;
    g_saving.compare_exchange_strong(mine, nullptr);
    if (alarm_) {
        SetThreadpoolWait(alarm_, nullptr, nullptr);
        WaitForThreadpoolWaitCallbacks(alarm_, TRUE);
        CloseThreadpoolWait(alarm_);
        alarm_ = nullptr;
    }
    if (clock_) CloseHandle(clock_);
    clock_ = nullptr;
    if (pool_) CloseThreadpool(pool_);
    pool_ = nullptr;
    std::lock_guard lock(lock_);
    closed_ = true;
    if (main_) lua_close(main_);
    main_ = nullptr;
    idle_.clear();
    calls_.clear();
}

void LuaScript::open(lua_State* L) {
    luaL_openlibs(L);
    for (const char* name : {kClasses, kMethods, kHooks, kObjects}) {
        lua_newtable(L);
        lua_setfield(L, LUA_REGISTRYINDEX, name);
    }
    lua_getfield(L, LUA_REGISTRYINDEX, kObjects);
    lua_newtable(L);
    lua_pushstring(L, "v");
    lua_setfield(L, -2, "__mode");
    lua_setmetatable(L, -2);

    const luaL_Reg object[] = {{"__index", object_index}, {"__newindex", object_newindex}, {"__len", object_length}, {"__pairs", object_pairs},
                               {"__tostring", object_text}, {"__concat", concat},
                               {"__gc", [](lua_State* l) { object_at(l, 1).~Object(); return 0; }}, {nullptr, nullptr}};
    luaL_newmetatable(L, kObject);
    luaL_setfuncs(L, object, 0);
    const luaL_Reg cls[] = {{"__index", class_index}, {"__newindex", class_newindex}, {"__call", class_call}, {"__concat", concat},
                            {"__tostring", [](lua_State* l) { lua_pushstring(l, class_at(l, 1).name.c_str()); return 1; }},
                            {"__gc", [](lua_State* l) { class_at(l, 1).~Class(); return 0; }}, {nullptr, nullptr}};
    luaL_newmetatable(L, kClass);
    luaL_setfuncs(L, cls, 0);
    for (const char* name : {kObject, kClass}) {  // a script must not call __gc itself
        luaL_getmetatable(L, name);
        lua_pushstring(L, name);
        lua_setfield(L, -2, "__metatable");
    }

    const luaL_Reg interface[] = {{"class", find}, {"classof", class_of}, {"typeof", type_object}, {"instances", all_instances}, {"pick", pick_at}, {"selected", selected_object}, {"show", show_object}, {"frame", frame_object}, {"gamepad", gamepad_sticks}, {nullptr, nullptr}};
    luaL_newlib(L, interface);
    lua_pushstring(L, around_.assets.c_str());
    lua_setfield(L, -2, "assets");
    add_saves(L);
    lua_setfield(L, -2, "saves");
    lua_setglobal(L, "Lens");
    add_imgui(L);
    lua_register(L, "sleep", sleep);
    lua_register(L, "synchronize", synchronize);
    lua_register(L, "inMainThread", in_main_thread);

    if (luaL_loadbufferx(L, kLuaPrelude, sizeof(kLuaPrelude) - 1, kPreludeName, "t") != LUA_OK) lua_error(L);
    const luaL_Reg native[] = {{"log", write_log}, {"trace", trace}, {"hook", add_hook}, {"unhook", remove_hook}, {"listen", add_listener}, {"cleans", clean_up},
                               {"wake", wake}, {"now", now}, {"remembered", remembered}, {"remember", remember}, {"open_data", open_data}, {"watch_saves", watch_saves}, {"key", key}, {"pressed", pressed}, {"turned", turned}, {"hold", hold}, {"listens", listens}, {"deaf", deaf}, {"mode", mode}, {"draw", draw_lines}, {"redraw", redraw_lines}, {"undraw", undraw_lines},
                               {"play", play_sound}, {"tune", change_sound_of}, {"playing", is_playing}, {"silence", end_sound}, {"searcher", searcher}, {"handler", handler}, {nullptr, nullptr}};
    luaL_newlib(L, native);
    lua_pushinteger(L, sizeof(void*));
    lua_setfield(L, -2, "pointer");
    lua_pushboolean(L, rt_.features().events);
    lua_setfield(L, -2, "events");
    lua_newtable(L);
    add_memory_functions(L, &stop_);
    lua_setfield(L, -2, "memory");
    lua_pushvalue(L, -1);
    lua_setfield(L, LUA_REGISTRYINDEX, kNative);
    lua_call(L, 1, 0);
}

// The collector only sees small Lua values, not what they keep alive in the game.
// The thread of the host writes the file, so that the game does not wait for the disk.
void LuaScript::write_kept() {
    std::map<std::string, Json> changes;
    {
        std::lock_guard lock(kept_lock_);
        changes.swap(kept_);
    }
    if (changes.empty() || around_.memory.empty()) return;
    const bool ok = settings::update(around_.memory, [&](Json& json) {
        Json& all = json.at("options");
        Json& own = all.at(around_.key);
        for (const auto& [name, value] : changes) value.kind == Json::Kind::Null ? own.erase(name) : void(own.at(name) = value);
        if (own.fields.empty()) all.erase(around_.key);
        if (all.fields.empty()) json.erase("options");
    });
    if (ok) return;
    std::lock_guard lock(kept_lock_);
    for (auto& [name, value] : changes) kept_.try_emplace(name, std::move(value));  // the next time, unless changed again since
}

// The game has written its saves, or in games whose slots are not known, a second has passed: asks the script for its data.
void LuaScript::keep_data() {
    if (!has_data_) return;
    write_data();
    const std::uint64_t written = mod_data::written();
    const auto now = std::chrono::steady_clock::now();
    bool shared = false;
    {
        std::lock_guard lock(kept_lock_);
        shared = slot_ == mod_data::kShared;
    }
    if (written == asked_ && !(shared && now - asked_at_ > std::chrono::seconds(1))) return;
    asked_ = written, asked_at_ = now;
    main_thread::post([s = self(), written] { s->gather(written); });
}

void LuaScript::gather(std::uint64_t written) {
    std::string slot;
    bool old = false;
    {
        std::lock_guard lock(kept_lock_);
        slot = slot_, old = read_at_ != mod_data::restored();
    }
    std::optional<Json> got;
    if (!slot.empty() && !(old && slot != mod_data::kShared))
        visit([&](const std::string& error) { complain("Lens.data", error); }, [&](lua_State* L) {
            lua_getfield(L, LUA_REGISTRYINDEX, kNative);
            if (lua_getfield(L, -1, old ? "reread" : "gather") != LUA_TFUNCTION) return;
            lua_call(L, 0, 1);
            if (lua_istable(L, -1)) got = json_of(L, -1);
        });
    std::lock_guard lock(kept_lock_);
    if (got && slot == slot_) data_ = {slot, std::move(*got)};
    data_until_ = written;
    if (!data_) mod_data::follow(this, written);
}

void LuaScript::write_data() {
    std::optional<std::pair<std::string, Json>> data;
    std::uint64_t read_at = 0, until = 0;
    {
        std::lock_guard lock(kept_lock_);
        data.swap(data_);
        read_at = read_at_, until = data_until_;
    }
    if (!data) return;
    const std::string text = data->first + data->second.write();
    if (!around_.memory.empty() && text != last_data_) {
        if (mod_data::write(mod_data::file(saves_folder(), data->first, around_.key), data->second, read_at)) last_data_ = text;
        else log(LogKind::Error, tr("The data of this script could not be written", "无法写入这个脚本的数据"));
    }
    mod_data::follow(this, until);
}

void LuaScript::tick() {
    write_kept();
    main_thread::post([s = self()] {
        s->visit([](const std::string&) {}, [](lua_State* L) {
            if (lua_gc(L, LUA_GCCOUNT, 0) < 4096) lua_gc(L, LUA_GCCOLLECT, 0);
            else lua_gc(L, LUA_GCSTEP, 1024);
        });
    });
}

void LuaScript::evaluate(std::string code, std::function<void()> done) {
    main_thread::post([s = self(), code = std::move(code), done = std::move(done)] {
        const auto report = [&](const std::string& error) {
            if (!error.empty()) s->log(LogKind::Error, error);
        };
        s->visit(report, [&](lua_State* L) {
            const std::string expression = "return " + code;
            if (luaL_loadbufferx(L, expression.data(), expression.size(), "=console", "t") != LUA_OK) {
                lua_settop(L, 0);
                if (luaL_loadbufferx(L, code.data(), code.size(), "=console", "t") != LUA_OK) lua_error(L);
            }
            lua_call(L, 0, LUA_MULTRET);
            if (!lua_gettop(L)) return;
            lua_getglobal(L, "print");
            lua_insert(L, 1);
            lua_call(L, lua_gettop(L) - 1, 0);
        });
        if (done) done();
    });
}

void LuaScript::post_tasks() {
    if (closing_ || tasks_posted_.exchange(true)) return;
    main_thread::post([s = self()] {
        s->tasks_posted_ = false;
        s->visit([&](const std::string& error) { s->complain("lens", error); }, [](lua_State* L) {
            lua_getfield(L, LUA_REGISTRYINDEX, kNative);
            lua_getfield(L, -1, "run");
            lua_call(L, 0, 0);
        });
    });
}

// ---- values ----

void LuaScript::push(lua_State* L, const Value& v) {
    luaL_checkstack(L, 6, nullptr);
    switch (v.kind) {
        case Value::Kind::Null: lua_pushnil(L); return;
        case Value::Kind::Bool: lua_pushboolean(L, v.truth); return;
        case Value::Kind::Int: lua_pushinteger(L, v.integer); return;
        case Value::Kind::Uint: lua_pushinteger(L, static_cast<lua_Integer>(v.natural)); return;
        case Value::Kind::Real: {
            double real = v.real;
            if (v.narrow && std::isfinite(real)) {  // 0.1, not 0.10000000149011612
                char text[64];
                const auto end = std::to_chars(text, text + sizeof(text), static_cast<float>(real)).ptr;
                std::from_chars(text, end, real);
            }
            lua_pushnumber(L, real);
            return;
        }
        case Value::Kind::Text: lua_pushlstring(L, v.text.data(), v.text.size()); return;
        case Value::Kind::Object: {
            // Unreal frees objects that scripts still know, and a new one may get the address.
            lua_getfield(L, LUA_REGISTRYINDEX, kObjects);
            if (lua_rawgetp(L, -1, v.object->identity()) == LUA_TNIL || !static_cast<Object*>(lua_touserdata(L, -1))->object->is_same(*v.object)) {
                lua_pop(L, 1);
                new (lua_newuserdata(L, sizeof(Object))) Object{v.object, v.cls};
                luaL_setmetatable(L, kObject);
                lua_pushvalue(L, -1);
                lua_rawsetp(L, -3, v.object->identity());
            }
            lua_remove(L, -2);
            return;
        }
        case Value::Kind::Struct: {
            lua_createtable(L, 0, static_cast<int>(v.fields.size()));
            bool nulls = false;
            for (const auto& [name, x] : v.fields) {
                push(L, x);
                lua_setfield(L, -2, name.c_str());
                nulls |= x.kind == Value::Kind::Null;
            }
            if (!nulls) return;
            // A table cannot hold nil. Remember those fields, so that the struct can be written back.
            lua_newtable(L);
            lua_newtable(L);
            lua_Integer n = 0;
            for (const auto& [name, x] : v.fields) {
                if (x.kind != Value::Kind::Null) continue;
                lua_pushstring(L, name.c_str());
                lua_rawseti(L, -2, ++n);
            }
            lua_setfield(L, -2, "__lens_nulls");
            lua_setmetatable(L, -2);
            return;
        }
    }
}

Value LuaScript::read(lua_State* L, int index, int depth) {
    index = lua_absindex(L, index);
    switch (lua_type(L, index)) {
        case LUA_TNONE: case LUA_TNIL: return {};
        case LUA_TBOOLEAN: return Value::of(lua_toboolean(L, index) != 0);
        case LUA_TNUMBER:
            if (lua_isinteger(L, index)) return Value::of(static_cast<std::int64_t>(lua_tointeger(L, index)));
            return Value::of(lua_tonumber(L, index));
        case LUA_TSTRING: {
            std::size_t size = 0;
            const char* text = lua_tolstring(L, index, &size);
            return Value::of(std::string(text, size));
        }
        case LUA_TUSERDATA:
            if (const auto* o = static_cast<Object*>(luaL_testudata(L, index, kObject))) {
                Value v;
                v.kind = Value::Kind::Object;
                v.object = o->object;
                v.cls = o->cls;
                return v;
            }
            if (luaL_testudata(L, index, kClass)) fail(L, tr("A class is not a value; use Lens.typeof(class)", "类本身不能作为值，请用 Lens.typeof(类)"));
            break;
        case LUA_TTABLE: {
            if (depth > 16) fail(L, tr("The table is nested too deeply", "表嵌套太深"));
            luaL_checkstack(L, 6, nullptr);
            Value v;
            v.kind = Value::Kind::Struct;
            std::vector<std::pair<std::string, Value>> positions;
            const auto length = static_cast<lua_Integer>(lua_rawlen(L, index));
            if (length > static_cast<lua_Integer>(Value::kLongestList)) fail(L, tr("The list is too long", "列表太长"));
            positions.reserve(static_cast<std::size_t>(length));
            for (lua_pushnil(L); lua_next(L, index); lua_pop(L, 1)) {
                if (lua_type(L, -2) == LUA_TSTRING) {
                    v.fields.emplace_back(lua_tostring(L, -2), read(L, -1, depth + 1));
                    continue;
                }
                const lua_Integer i = lua_isinteger(L, -2) ? lua_tointeger(L, -2) : 0;
                if (i < 1 || i > std::max<lua_Integer>(length, 256)) fail(L, tr("A struct is written {x = 1, y = 2} or {1, 2}", "结构体应写成 {x = 1, y = 2} 或 {1, 2}"));
                if (positions.size() < static_cast<std::size_t>(i)) positions.resize(static_cast<std::size_t>(i));
                positions[static_cast<std::size_t>(i - 1)].second = read(L, -1, depth + 1);
            }
            if (!positions.empty()) {
                if (!v.fields.empty()) fail(L, tr("A struct is written {x = 1, y = 2} or {1, 2}", "结构体应写成 {x = 1, y = 2} 或 {1, 2}"));
                v.fields = std::move(positions);
                return v;
            }
            if (luaL_getmetafield(L, index, "__lens_nulls") == LUA_TTABLE) {
                for (lua_Integer i = 1; lua_rawgeti(L, -1, i) == LUA_TSTRING; ++i) {
                    const std::string name = lua_tostring(L, -1);
                    if (std::none_of(v.fields.begin(), v.fields.end(), [&](const auto& f) { return f.first == name; })) v.fields.emplace_back(name, Value{});
                    lua_pop(L, 1);
                }
                lua_pop(L, 2);
            }
            std::sort(v.fields.begin(), v.fields.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
            return v;
        }
        default: break;
    }
    fail(L, std::string(tr("This cannot be passed to the game: ", "不能传给游戏的类型：")) + luaL_typename(L, index));
}

std::vector<Value> LuaScript::read_from(lua_State* L, int first) {
    std::vector<Value> out;
    for (int i = first; i <= lua_gettop(L); ++i) out.push_back(read(L, i));
    return out;
}

void LuaScript::push_class(lua_State* L, const ClassInfo& info) {
    lua_getfield(L, LUA_REGISTRYINDEX, kClasses);
    if (lua_rawgetp(L, -1, info.handle) == LUA_TNIL) {
        lua_pop(L, 1);
        new (lua_newuserdata(L, sizeof(Class))) Class{info.handle, info.full_name()};
        luaL_setmetatable(L, kClass);
        lua_pushvalue(L, -1);
        lua_rawsetp(L, -3, info.handle);
    }
    lua_remove(L, -2);
}

// ---- objects ----

int LuaScript::object_index(lua_State* L) {
    const Object o = object_at(L, 1);
    LuaScript& s = of(L);
    if (lua_isnumber(L, 2) && lua_type(L, 2) == LUA_TNUMBER) {
        const lua_Integer i = luaL_checkinteger(L, 2);
        Value v;
        game(L, [&] { v = s.item({o.object, o.cls}, static_cast<std::size_t>(i)); });
        push(L, v);
        return 1;
    }
    const std::string name = luaL_checkstring(L, 2);
    if (name == "$class") {
        lua_settop(L, 1);
        return class_of(L);
    }
    Member found;
    game(L, [&] { found = s.get({o.object, o.cls}, name); });
    if (!found.method) {
        push(L, found.value);
        return 1;
    }
    lua_getfield(L, LUA_REGISTRYINDEX, kMethods);
    if (lua_getfield(L, -1, name.c_str()) == LUA_TNIL) {
        lua_pop(L, 1);
        lua_pushstring(L, name.c_str());
        lua_pushcclosure(L, object_method, 1);
        lua_pushvalue(L, -1);
        lua_setfield(L, -3, name.c_str());
    }
    return 1;
}

int LuaScript::push_all(lua_State* L, const Results& r) {
    luaL_checkstack(L, static_cast<int>(r.values.size()) + 4, nullptr);
    for (const Value& v : r.values) push(L, v);
    return static_cast<int>(r.values.size());
}

int LuaScript::object_method(lua_State* L) {
    const std::string name = lua_tostring(L, lua_upvalueindex(1));
    const auto* self = static_cast<Object*>(luaL_testudata(L, 1, kObject));
    if (!self) fail(L, tr("Call methods with a colon: object:", "调用方法要用冒号：对象:") + name + "(...)");
    const Object o = *self;
    const auto args = read_from(L, 2);
    LuaScript& s = of(L);
    Results r;
    game(L, [&] { r = s.call_method({o.object, o.cls}, name, args); });
    return push_all(L, r);
}

int LuaScript::object_newindex(lua_State* L) {
    const Object o = object_at(L, 1);
    LuaScript& s = of(L);
    const Value v = read(L, 3);
    if (lua_type(L, 2) == LUA_TNUMBER) {
        const lua_Integer i = luaL_checkinteger(L, 2);
        game(L, [&] { s.set_item({o.object, o.cls}, static_cast<std::size_t>(i), v); });
    } else {
        const std::string name = luaL_checkstring(L, 2);
        game(L, [&] { s.set({o.object, o.cls}, name, v); });
    }
    return 0;
}

// Arrays, and lists: anything with Count and an indexer.
lua_Integer LuaScript::length_of(lua_State* L, const Object& o) {
    LuaScript& s = of(L);
    Value v;
    game(L, [&] { v = s.get({o.object, o.cls}, s.rt_.is_array(o.cls) ? "Length" : "Count").value; });
    return static_cast<lua_Integer>(v.integer);
}
int LuaScript::object_length(lua_State* L) {
    const Object o = object_at(L, 1);
    lua_pushinteger(L, length_of(L, o));
    return 1;
}
int LuaScript::object_pairs(lua_State* L) {
    object_at(L, 1);
    lua_pushcfunction(L, object_next);
    lua_pushvalue(L, 1);
    lua_pushinteger(L, -1);
    return 3;
}
int LuaScript::object_next(lua_State* L) {
    const Object o = object_at(L, 1);
    const lua_Integer i = luaL_checkinteger(L, 2) + 1;
    if (i >= length_of(L, o)) return 0;
    LuaScript& s = of(L);
    Value v;
    game(L, [&] {
        const Target on{o.object, o.cls};
        v = s.rt_.is_array(o.cls) ? s.item(on, static_cast<std::size_t>(i)) : s.call(on, "get_Item", {Value::of(static_cast<std::int64_t>(i))});
    });
    lua_pushinteger(L, i);
    push(L, v);
    return 2;
}

int LuaScript::object_text(lua_State* L) {
    const Object o = object_at(L, 1);
    LuaScript& s = of(L);
    std::string text;
    game(L, [&] { text = s.rt_.text_of(o.object); });
    lua_pushlstring(L, text.data(), text.size());
    return 1;
}

int LuaScript::concat(lua_State* L) {
    luaL_tolstring(L, 1, nullptr);
    luaL_tolstring(L, 2, nullptr);
    lua_concat(L, 2);
    return 1;
}

// ---- classes ----

int LuaScript::class_index(lua_State* L) {
    const Handle cls = class_at(L, 1).handle;
    const std::string name = luaL_checkstring(L, 2);
    LuaScript& s = of(L);
    if (name == "$name") {
        lua_pushstring(L, class_at(L, 1).name.c_str());
        return 1;
    }
    if (name == "$type") {
        lua_settop(L, 1);
        return type_object(L);
    }
    bool method = name == "$instances" || name == "$hook";
    Member found;
    if (!method) {
        game(L, [&] { found = s.get({nullptr, cls}, name); });
        method = found.method;
    }
    if (!method) {
        push(L, found.value);
        return 1;
    }
    lua_pushvalue(L, 1);
    lua_pushstring(L, name.c_str());
    lua_pushcclosure(L, class_method, 2);
    return 1;
}

int LuaScript::class_method(lua_State* L) {
    const Handle cls = class_at(L, lua_upvalueindex(1)).handle;
    const std::string name = lua_tostring(L, lua_upvalueindex(2));
    if (lua_gettop(L) && lua_rawequal(L, 1, lua_upvalueindex(1))) lua_remove(L, 1);  // Class:Method() means the same
    if (name[0] == '$') {
        lua_getglobal(L, "Lens");
        lua_getfield(L, -1, name.c_str() + 1);
        lua_insert(L, 1);
        lua_pop(L, 1);
        lua_pushvalue(L, lua_upvalueindex(1));
        lua_insert(L, 2);
        lua_call(L, lua_gettop(L) - 1, 1);
        return 1;
    }
    const auto args = read_from(L, 1);
    LuaScript& s = of(L);
    Results r;
    game(L, [&] { r = s.call_method({nullptr, cls}, name, args); });
    return push_all(L, r);
}

int LuaScript::class_newindex(lua_State* L) {
    const Handle cls = class_at(L, 1).handle;
    const std::string name = luaL_checkstring(L, 2);
    const Value v = read(L, 3);
    LuaScript& s = of(L);
    game(L, [&] { s.set({nullptr, cls}, name, v); });
    return 0;
}

int LuaScript::class_call(lua_State* L) {
    const Handle cls = class_at(L, 1).handle;
    const auto args = read_from(L, 2);
    LuaScript& s = of(L);
    Value v;
    game(L, [&] { v = s.create(cls, args); });
    push(L, v);
    return 1;
}

// ---- Lens ----

int LuaScript::find(lua_State* L) {
    const std::string name = luaL_checkstring(L, 1);
    LuaScript& s = of(L);
    ClassInfo info;
    game(L, [&] { info = s.find_class(name); });
    push_class(L, info);
    return 1;
}

int LuaScript::class_of(lua_State* L) {
    const Object o = object_at(L, 1);
    LuaScript& s = of(L);
    ClassInfo info;
    game(L, [&] { info = s.rt_.class_info(o.cls); });
    push_class(L, info);
    return 1;
}

int LuaScript::type_object(lua_State* L) {
    const Handle cls = class_at(L, 1).handle;
    LuaScript& s = of(L);
    Value v;
    game(L, [&] { v = s.type_of(cls); });
    push(L, v);
    return 1;
}

int LuaScript::all_instances(lua_State* L) {
    const Handle cls = class_at(L, 1).handle;
    LuaScript& s = of(L);
    std::vector<Value> found;
    game(L, [&] { found = s.instances(cls); });
    lua_createtable(L, static_cast<int>(found.size()), 0);
    for (std::size_t i = 0; i < found.size(); ++i) {
        push(L, found[i]);
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    return 1;
}

// ---- hooks ----

int LuaScript::add_hook(lua_State* L) {
    const Handle cls = class_at(L, 1).handle;
    const std::string name = luaL_checkstring(L, 2);
    for (int i : {3, 4})
        if (!lua_isnoneornil(L, i)) luaL_checktype(L, i, LUA_TFUNCTION);
    lua_settop(L, 4);
    const bool leave = !lua_isnil(L, 4);
    LuaScript& s = of(L);
    int id = 0;
    game(L, [&] { id = s.hook(cls, name, leave); });
    lua_getfield(L, LUA_REGISTRYINDEX, kHooks);
    lua_newtable(L);
    lua_pushvalue(L, 3);
    lua_setfield(L, -2, "enter");
    lua_pushvalue(L, 4);
    lua_setfield(L, -2, "leave");
    lua_rawseti(L, -2, id);
    lua_pushinteger(L, id);
    return 1;
}

int LuaScript::remove_hook(lua_State* L) {
    const int id = static_cast<int>(luaL_checkinteger(L, 1));
    lua_getfield(L, LUA_REGISTRYINDEX, kHooks);
    lua_pushnil(L);
    lua_rawseti(L, -2, id);
    LuaScript& s = of(L);
    game(L, [&] { s.unhook(id); });
    return 0;
}

// Object, name, handler; the handler receives the same as that of a hook.
int LuaScript::add_listener(lua_State* L) {
    const Object& o = object_at(L, 1);
    const Target on{o.object, o.cls};
    const std::string name = luaL_checkstring(L, 2);
    luaL_checktype(L, 3, LUA_TFUNCTION);
    LuaScript& s = of(L);
    int id = 0;
    game(L, [&] { id = s.listen(on, name); });
    lua_getfield(L, LUA_REGISTRYINDEX, kHooks);
    lua_newtable(L);
    lua_pushvalue(L, 3);
    lua_setfield(L, -2, "enter");
    lua_rawseti(L, -2, id);
    lua_pushinteger(L, id);
    return 1;
}

// native.leave() has something to do when the script ends.
int LuaScript::clean_up(lua_State* L) {
    of(L).cleans_up_ = true;
    return 0;
}

void LuaScript::on_enter(int hook, std::int64_t token, const std::string& method, Call& call, bool keep) {
    const Value self = call.has_self() ? call.self() : Value{};
    std::vector<Value> args;
    for (std::size_t i = 0; i < call.argument_count(); ++i) args.push_back(call.argument(i));
    std::vector<std::pair<std::size_t, Value>> changes;
    Value new_self;
    bool self_changed = false;
    std::string error;
    {
        Entry e(*this);
        error = protect(e.L, [&](lua_State* L) {
            lua_getfield(L, LUA_REGISTRYINDEX, kHooks);
            if (lua_rawgeti(L, -1, hook) != LUA_TTABLE) return;
            lua_newtable(L);
            const int table = lua_gettop(L);
            lua_pushstring(L, method.c_str());
            lua_setfield(L, table, "method");
            push(L, self);
            const Value self_before = read(L, -1);
            lua_setfield(L, table, "self");
            std::vector<Value> before;
            lua_createtable(L, static_cast<int>(args.size()), 1);
            for (std::size_t i = 0; i < args.size(); ++i) {
                push(L, args[i]);
                before.push_back(read(L, -1));  // as Lua sees it, to notice changes
                lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
            }
            lua_pushinteger(L, static_cast<lua_Integer>(args.size()));
            lua_setfield(L, -2, "n");
            lua_setfield(L, table, "args");
            if (keep) {
                lua_pushvalue(L, table);
                calls_[token] = luaL_ref(L, LUA_REGISTRYINDEX);
            }
            if (lua_getfield(L, table - 1, "enter") != LUA_TFUNCTION) return;
            lua_pushvalue(L, table);
            lua_call(L, 1, 0);
            if (lua_getfield(L, table, "args") == LUA_TTABLE) {
                for (std::size_t i = 0; i < args.size(); ++i) {
                    lua_rawgeti(L, -1, static_cast<lua_Integer>(i + 1));
                    Value after = read(L, -1);
                    if (!same(before[i], after)) changes.emplace_back(i, std::move(after));
                    lua_pop(L, 1);
                }
            }
            lua_getfield(L, table, "self");
            new_self = read(L, -1);
            self_changed = !same(self_before, new_self);
        });
    }
    if (!error.empty()) {
        if (!stop_) complain(method, error);
        return;
    }
    for (const auto& [i, v] : changes) complain(method, call.set_argument(i, v));
    if (self_changed) complain(method, call.set_self(new_self));
}

void LuaScript::on_leave(int hook, std::int64_t token, const std::string& method, Call& call) {
    const bool returns = call.returns();
    const Value result = returns ? call.result() : Value{};
    Value after;
    bool changed = false;
    std::string error;
    {
        Entry e(*this);
        const auto known = calls_.find(token);
        if (known == calls_.end()) return;
        const int reference = known->second;
        calls_.erase(known);
        error = protect(e.L, [&](lua_State* L) {
            lua_rawgeti(L, LUA_REGISTRYINDEX, reference);
            luaL_unref(L, LUA_REGISTRYINDEX, reference);
            lua_getfield(L, LUA_REGISTRYINDEX, kHooks);
            if (lua_rawgeti(L, -1, hook) != LUA_TTABLE || lua_getfield(L, -1, "leave") != LUA_TFUNCTION) return;
            push(L, result);
            const Value before = read(L, -1);
            lua_setfield(L, 1, "result");
            lua_pushvalue(L, 1);
            lua_call(L, 1, 0);
            if (!returns) return;
            lua_getfield(L, 1, "result");
            after = read(L, -1);
            changed = !same(before, after);
        });
    }
    if (!error.empty()) {
        if (!stop_) complain(method, error);
    } else if (changed) complain(method, call.set_result(after));
}

void LuaScript::on_dropped(std::int64_t token) {
    Entry e(*this);
    const auto known = calls_.find(token);
    if (known == calls_.end()) return;
    luaL_unref(e.L, LUA_REGISTRYINDEX, known->second);
    calls_.erase(known);
}

// ---- the rest ----

int LuaScript::write_log(lua_State* L) {
    const lua_Integer level = luaL_checkinteger(L, 1);
    of(L).log(level == 2 ? LogKind::Error : level == 1 ? LogKind::Warning : LogKind::Info, luaL_checkstring(L, 2));
    return 0;
}

// Asks for native.run() on the main thread after so many milliseconds. Replaces an earlier wish.
int LuaScript::wake(lua_State* L) {
    LuaScript& s = of(L);
    const double ms = luaL_checknumber(L, 1);
    if (ms <= 0) {
        s.post_tasks();
        return 0;
    }
    const auto ticks = -static_cast<std::int64_t>(std::min(ms, 1e9) * 10000);
    LARGE_INTEGER due;
    due.QuadPart = ticks;
    if (s.alarm_ && SetWaitableTimer(s.clock_, &due, 0, nullptr, nullptr, FALSE)) SetThreadpoolWait(s.alarm_, s.clock_, nullptr);
    return 0;
}

int LuaScript::now(lua_State* L) {
    LARGE_INTEGER t, f;
    QueryPerformanceCounter(&t);
    QueryPerformanceFrequency(&f);
    lua_pushnumber(L, static_cast<double>(t.QuadPart) * 1000 / static_cast<double>(f.QuadPart));
    return 1;
}

// ---- mouse and keyboard ----

int LuaScript::pick_at(lua_State* L) {
    std::optional<std::pair<double, double>> at;
    if (!lua_isnoneornil(L, 1)) at.emplace(luaL_checknumber(L, 1), luaL_checknumber(L, 2));
    LuaScript& s = of(L);
    Value hit;
    game(L, [&] { hit = s.pick(at); });
    push(L, hit);
    return 1;
}

int LuaScript::selected_object(lua_State* L) {
    Value object;
    game(L, [&] { object = of(L).selected(); });
    push(L, object);
    return 1;
}

int LuaScript::show_object(lua_State* L) {
    const Value object = read(L, 1);
    game(L, [&] { of(L).show(object, true); });
    return 0;
}

int LuaScript::frame_object(lua_State* L) {
    const Value object = read(L, 1);
    game(L, [&] { of(L).show(object, false); });
    return 0;
}

static std::vector<double> numbers(lua_State* L, int at) {
    luaL_checktype(L, at, LUA_TTABLE);
    const lua_Integer n = luaL_len(L, at);
    for (lua_Integer i = 1; i <= n; ++i) {  // before anything exists that an error would leave behind
        if (lua_geti(L, at, i) != LUA_TNUMBER) luaL_error(L, "lines are a list of numbers, but number %d is a %s", static_cast<int>(i), luaL_typename(L, -1));
        lua_pop(L, 1);
    }
    std::vector<double> out(static_cast<std::size_t>(n));
    for (lua_Integer i = 1; i <= n; ++i) {
        lua_rawgeti(L, at, i);
        out[static_cast<std::size_t>(i - 1)] = lua_tonumber(L, -1);
        lua_pop(L, 1);
    }
    return out;
}

int LuaScript::draw_lines(lua_State* L) {
    const lua_Integer color = luaL_checkinteger(L, 3);
    int id = 0;
    std::vector<double> lines = numbers(L, 1);
    const Value on = read(L, 2);
    game(L, [&] { id = of(L).draw(std::move(lines), on, static_cast<std::uint32_t>(color)); });
    lua_pushinteger(L, id);
    return 1;
}

int LuaScript::redraw_lines(lua_State* L) {
    const int id = static_cast<int>(luaL_checkinteger(L, 1));
    bool there = false;
    std::vector<double> lines = numbers(L, 2);
    game(L, [&] { there = of(L).redraw(id, std::move(lines)); });
    lua_pushboolean(L, there);
    return 1;
}

int LuaScript::undraw_lines(lua_State* L) {
    of(L).undraw(static_cast<int>(luaL_checkinteger(L, 1)));
    return 0;
}

int LuaScript::play_sound(lua_State* L) {
    luaL_checktype(L, 1, LUA_TSTRING);
    int id = 0;
    const std::string file = lua_tostring(L, 1);
    const Value options = read(L, 2);
    game(L, [&] { id = of(L).play(file, options); });
    lua_pushinteger(L, id);
    return 1;
}

int LuaScript::change_sound_of(lua_State* L) {
    const int id = static_cast<int>(luaL_checkinteger(L, 1));
    bool there = false;
    const Value options = read(L, 2);
    game(L, [&] { there = of(L).change_sound(id, options); });
    lua_pushboolean(L, there);
    return 1;
}

int LuaScript::is_playing(lua_State* L) {
    lua_pushboolean(L, of(L).sound_playing(static_cast<int>(luaL_checkinteger(L, 1))));
    return 1;
}

int LuaScript::end_sound(lua_State* L) {
    of(L).stop_sound(static_cast<int>(luaL_checkinteger(L, 1)));
    return 0;
}

int LuaScript::key(lua_State* L) {
    const std::string name = luaL_checkstring(L, 1);
    int code = 0;
    game(L, [&] { code = key_of(name); });
    lua_pushinteger(L, code);
    return 1;
}

int LuaScript::pressed(lua_State* L) {
    lua_pushboolean(L, main_thread::key_down(static_cast<int>(luaL_checkinteger(L, 1))));
    return 1;
}

// How many steps the wheel was turned so far; nil for a key that is not the wheel.
int LuaScript::turned(lua_State* L) {
    const auto key = luaL_checkinteger(L, 1);
    if (key == main_thread::kWheelUp || key == main_thread::kWheelDown) lua_pushinteger(L, main_thread::wheel_steps(static_cast<int>(key)));
    else lua_pushnil(L);
    return 1;
}

int LuaScript::gamepad_sticks(lua_State* L) {
    gamepad::Sticks s;
    if (!main_thread::gamepad_sticks(s)) return lua_pushnil(L), 1;
    const std::pair<const char*, float> all[] = {{"leftX", s.left_x}, {"leftY", s.left_y}, {"rightX", s.right_x}, {"rightY", s.right_y}, {"leftTrigger", s.left_trigger}, {"rightTrigger", s.right_trigger}};
    lua_createtable(L, 0, static_cast<int>(std::size(all)));
    for (const auto& [name, value] : all) lua_pushnumber(L, value), lua_setfield(L, -2, name);
    return 1;
}

int LuaScript::hold(lua_State* L) {
    of(L).hold_back(static_cast<int>(luaL_checkinteger(L, 1)), lua_toboolean(L, 2) != 0);
    return 0;
}

// listens(mode, key, ...): tells the panel what the script waits for, and returns a number for deaf().
int LuaScript::listens(lua_State* L) {
    LuaScript& s = of(L);
    const char* const modes[] = {"always", "click", "game", nullptr};
    const auto when = static_cast<Input::When>(luaL_checkoption(L, 1, "always", modes));  // in the order of When
    const int count = lua_gettop(L);
    for (int i = 2; i <= count; ++i) luaL_checkinteger(L, i);
    int id = 0;
    game(L, [&] {
        std::vector<int> keys;
        for (int i = 2; i <= count; ++i) keys.push_back(static_cast<int>(lua_tointeger(L, i)));
        id = s.add_input(std::move(keys), when);
    });
    lua_pushinteger(L, id);
    return 1;
}

int LuaScript::deaf(lua_State* L) {
    of(L).remove_input(static_cast<int>(luaL_checkinteger(L, 1)));
    return 0;
}

// Who has mouse and keyboard now: 'click', 'panel' or 'game'.
int LuaScript::mode(lua_State* L) {
    lua_pushstring(L, main_thread::click_mode() ? "click" : main_thread::is_cursor_free() ? "panel" : "game");
    return 1;
}

int LuaScript::sleep(lua_State* L) {
    not_while_drawing(L);
    LuaScript& s = of(L);
    const auto end = GetTickCount64() + static_cast<ULONGLONG>(std::clamp(luaL_checknumber(L, 1), 0.0, 1e9));
    const Unlocked unlocked(s);
    for (auto now = GetTickCount64(); now < end && !s.stop_; now = GetTickCount64()) Sleep(static_cast<DWORD>(std::min<ULONGLONG>(end - now, 20)));
    return 0;
}

int LuaScript::in_main_thread(lua_State* L) {
    lua_pushboolean(L, main_thread::is_current());
    return 1;
}

// synchronize(f, ...): calls f on the main thread and waits for its results.
int LuaScript::synchronize(lua_State* L) {
    not_while_drawing(L);
    luaL_checktype(L, 1, LUA_TFUNCTION);
    if (main_thread::is_current()) {
        lua_call(L, lua_gettop(L) - 1, LUA_MULTRET);
        return lua_gettop(L);
    }
    static constexpr int Waiting = 0, Running = 1, Done = 2, GivenUp = 3;
    struct Job {
        std::atomic<int> state{0};
        bool ok = false;
    };
    LuaScript& s = of(L);
    const auto job = std::make_shared<Job>();
    lua_State* co = lua_newthread(L);
    const int reference = luaL_ref(L, LUA_REGISTRYINDEX);
    const int count = lua_gettop(L);
    lua_pushcfunction(co, trace);
    luaL_checkstack(co, count + 1, nullptr);
    lua_xmove(L, co, count);
    main_thread::post([job, co, count, script = s.self()] {
        int expected = Waiting;
        if (!job->state.compare_exchange_strong(expected, Running)) return;
        if (const Gate gate(*script); gate) {
            std::lock_guard lock(script->lock_);
            job->ok = lua_pcall(co, count - 1, LUA_MULTRET, 1) == LUA_OK;
        } else job->ok = false;
        job->state = Done;
    });
    {
        const Unlocked unlocked(s);
        for (int expected = Waiting; job->state != Done; expected = Waiting) {
            if (s.closing_ && job->state.compare_exchange_strong(expected, GivenUp)) break;
            Sleep(1);
        }
    }
    if (s.closing_) fail(L, "the script is being stopped");
    const int results = lua_gettop(co) - 1;
    luaL_checkstack(L, results, nullptr);
    lua_xmove(co, L, results);
    luaL_unref(L, LUA_REGISTRYINDEX, reference);
    if (!job->ok) return lua_error(L);
    return results;
}

// Wraps a message handler of xpcall(). Lua looks for no reason to stop while it handles the error that
// stops the script, so the script's own handler must not run then.
int LuaScript::handler(lua_State* L) {
    luaL_checktype(L, 1, LUA_TFUNCTION);
    lua_settop(L, 1);
    lua_pushcclosure(L, [](lua_State* l) {
        lua_settop(l, 1);
        if (of(l).stop_) return 1;
        lua_pushvalue(l, lua_upvalueindex(1));
        lua_insert(l, 1);
        lua_call(l, 1, 1);
        return 1;
    }, 1);
    return 1;
}

// Finds modules for require().
// ---- saves ----

Json json_of(lua_State* L, int at, int depth) {
    at = lua_absindex(L, at);
    Json out;
    switch (lua_type(L, at)) {
        case LUA_TBOOLEAN: return Json::of(lua_toboolean(L, at) != 0);
        case LUA_TNUMBER: out.kind = Json::Kind::Number, out.number = lua_tonumber(L, at); return out;
        case LUA_TSTRING: { std::size_t n = 0; const char* s = lua_tolstring(L, at, &n); return Json::of(std::string(s, n)); }
        case LUA_TTABLE: break;
        default: return out;
    }
    if (depth > 8) luaL_error(L, "the table is too deep");
    const auto length = static_cast<lua_Integer>(lua_rawlen(L, at));
    out.kind = length ? Json::Kind::List : Json::Kind::Table;
    for (lua_Integer i = 1; i <= length; ++i, lua_pop(L, 1)) lua_rawgeti(L, at, i), out.items.push_back(json_of(L, -1, depth + 1));
    if (length) return out;
    for (lua_pushnil(L); lua_next(L, at); lua_pop(L, 1))
        if (lua_type(L, -2) == LUA_TSTRING) out.at(lua_tostring(L, -2)) = json_of(L, -1, depth + 1);
    std::sort(out.fields.begin(), out.fields.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    return out;
}

void push_text(lua_State* L, const std::string& s) { lua_pushlstring(L, s.data(), s.size()); }

void push_json(lua_State* L, const Json& json) {
    luaL_checkstack(L, 4, nullptr);
    switch (json.kind) {
        case Json::Kind::Null: lua_pushnil(L); return;
        case Json::Kind::Bool: lua_pushboolean(L, json.truth); return;
        case Json::Kind::Text: push_text(L, json.text); return;
        case Json::Kind::Number:
            if (lua_Integer n; lua_numbertointeger(json.number, &n) && static_cast<double>(n) == json.number) lua_pushinteger(L, n);
            else lua_pushnumber(L, json.number);
            return;
        default: break;
    }
    lua_newtable(L);
    for (std::size_t i = 0; i < json.items.size(); ++i) push_json(L, json.items[i]), lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    for (const auto& [name, value] : json.fields) push_json(L, value), lua_setfield(L, -2, name.c_str());
}

void push_place(lua_State* L, const saves::Place& place) {
    lua_newtable(L);
    push_text(L, slashed(place.folder));
    lua_setfield(L, -2, "folder");
    push_text(L, place.source);
    lua_setfield(L, -2, "source");
    push_json(L, Json::of(place.files));
    lua_setfield(L, -2, "files");
}

saves::Place place_at(lua_State* L, int at) {
    luaL_checktype(L, at, LUA_TTABLE);
    const Json json = json_of(L, at);
    return {from_utf8(json.text_of("folder")).make_preferred(), json.texts_of("files"), json.text_of("source")};
}

void push_backup(lua_State* L, const saves::Backup& b) {
    lua_newtable(L);
    push_text(L, b.id), lua_setfield(L, -2, "id");
    push_text(L, b.name), lua_setfield(L, -2, "name");
    lua_pushboolean(L, b.automatic), lua_setfield(L, -2, "automatic");
    lua_pushinteger(L, b.made), lua_setfield(L, -2, "made");
    lua_pushinteger(L, b.saved), lua_setfield(L, -2, "saved");
    lua_pushinteger(L, static_cast<lua_Integer>(b.size)), lua_setfield(L, -2, "size");
    lua_pushinteger(L, static_cast<lua_Integer>(b.count)), lua_setfield(L, -2, "count");
    if (b.info.kind == Json::Kind::Table) push_json(L, b.info), lua_setfield(L, -2, "info");
}

// Runs one of the functions of Lens.saves. What goes wrong there is no mistake of the script: it gets nil and the reason.
int answer(lua_State* L, const std::function<int()>& work) {
    std::string problem;
    try {
        return work();
    } catch (const std::runtime_error& e) {
        problem = e.what();
    }
    lua_pushnil(L);
    push_text(L, problem);
    return 2;
}

// What was kept for this script, as a table.
int LuaScript::remembered(lua_State* L) {
    LuaScript& s = of(L);
    Json own;
    if (!s.around_.memory.empty()) {
        const Json json = settings::read(s.around_.memory);
        if (const Json* all = json.find("options"))
            if (const Json* it = all->find(s.around_.key)) own = *it;
    }
    own.kind = Json::Kind::Table;
    push_json(L, own);
    return 1;
}
int LuaScript::remember(lua_State* L) {
    const std::string name = luaL_checkstring(L, 1);
    Json value = json_of(L, 2);
    LuaScript& s = of(L);
    std::lock_guard lock(s.kept_lock_);
    s.kept_[name] = std::move(value);
    return 0;
}

// open_data(slot, starts): what is kept for this slot, as a table, which the data is of from now on; nil for no slot.
int LuaScript::open_data(lua_State* L) {
    LuaScript& s = of(L);
    const std::string slot = luaL_optstring(L, 1, "");
    if (!slot.empty() && !is_file_name(slot)) luaL_error(L, "this cannot be a slot: %s", slot.c_str());
    const std::uint64_t now = mod_data::restored();
    {
        std::lock_guard lock(s.kept_lock_);
        s.slot_ = slot, s.read_at_ = now;
        s.data_.reset();
    }
    if (!s.has_data_) {
        s.cleans_up_ = true;
        s.asked_ = mod_data::written();  // what the game saved before is no reason to write
        mod_data::follow(&s, s.asked_);
        s.has_data_ = true;
    }
    Json out;
    out.kind = Json::Kind::Table;
    if (!slot.empty() && !s.around_.memory.empty()) {
        std::optional<Handed> handed;
        if (lua_toboolean(L, 2)) {
            std::lock_guard lock(g_handed_lock);
            if (const auto it = g_handed.find(s.around_.key); it != g_handed.end()) handed = std::move(it->second), g_handed.erase(it);
        }
        if (handed && handed->slot == slot && handed->read_at == now && std::chrono::steady_clock::now() - handed->at < std::chrono::seconds(10)) out = std::move(handed->data);
        else {
            int line = 0;
            const fs::path file = mod_data::file(s.saves_folder(), slot, s.around_.key);
            out = settings::read(file, &line);
            if (line) s.log(LogKind::Error, tr("The kept data has a mistake, so the script begins anew. The file will be kept with .broken at its end: ", "保存的数据有错误，脚本从头开始。原文件会加上 .broken 保留：") + slashed(file));
        }
    }
    push_json(L, out);
    return 1;
}

int LuaScript::watch_saves(lua_State* L) {
    mod_data::watch(place_at(L, 1));
    return 0;
}

void LuaScript::add_saves(lua_State* L) {
    static const auto store = [](lua_State* l) { return saves::Store(of(l).saves_folder()); };
    static const auto settings = [] { return settings::of_game(game_names().front()); };
    const luaL_Reg functions[] = {
        {"find", [](lua_State* l) {
             const fs::path usual = from_utf8(luaL_optstring(l, 1, ""));
             return answer(l, [&] {
                 wchar_t program[MAX_PATH];
                 const auto places = saves::find(std::wstring(program, GetModuleFileNameW(nullptr, program, MAX_PATH)), usual);
                 lua_newtable(l);
                 for (std::size_t i = 0; i < places.size(); ++i) push_place(l, places[i]), lua_rawseti(l, -2, static_cast<lua_Integer>(i + 1));
                 return 1;
             });
         }},
        {"place", [](lua_State* l) {
             const auto place = saves::remembered(settings());
             if (place) push_place(l, *place);
             else lua_pushnil(l);
             return 1;
         }},
        {"use", [](lua_State* l) {
             std::optional<saves::Place> place;
             if (!lua_isnoneornil(l, 1)) place = place_at(l, 1);
             return answer(l, [&] {
                 if (place) saves::files(*place);  // says if it cannot be right
                 lua_pushboolean(l, saves::remember(settings(), place));
                 return 1;
             });
         }},
        {"files", [](lua_State* l) {
             const saves::Place place = place_at(l, 1);
             return answer(l, [&] {
                 const auto files = saves::files(place);
                 lua_newtable(l);
                 for (std::size_t i = 0; i < files.size(); ++i) {
                     lua_newtable(l);
                     push_text(l, files[i].path), lua_setfield(l, -2, "file");
                     lua_pushinteger(l, static_cast<lua_Integer>(files[i].size)), lua_setfield(l, -2, "size");
                     lua_pushinteger(l, saves::seconds(files[i].time)), lua_setfield(l, -2, "time");
                     lua_pushinteger(l, files[i].time.time_since_epoch().count()), lua_setfield(l, -2, "stamp");
                     lua_rawseti(l, -2, static_cast<lua_Integer>(i + 1));
                 }
                 return 1;
             });
         }},
        {"list", [](lua_State* l) {
             const auto all = store(l).list();
             lua_newtable(l);
             for (std::size_t i = 0; i < all.size(); ++i) push_backup(l, all[i]), lua_rawseti(l, -2, static_cast<lua_Integer>(i + 1));
             return 1;
         }},
        {"backup", [](lua_State* l) {
             const saves::Place place = place_at(l, 1);
             const Json options = lua_istable(l, 2) ? json_of(l, 2) : Json();
             const Json* automatic = options.find("automatic");
             const Json* info = options.find("info");
             return answer(l, [&] {
                 const mod_data::Hold hold;
                 if (mod_data::behind()) return lua_pushboolean(l, false), 1;
                 const auto made = store(l).make(place, options.text_of("name"), automatic && automatic->truth, info ? *info : Json());
                 if (made) return push_backup(l, *made), 1;
                 lua_pushboolean(l, false);  // the game was writing: again, a little later
                 return 1;
             });
         }},
        {"restore", [](lua_State* l) {
             const std::string id = luaL_checkstring(l, 1);
             const saves::Place place = place_at(l, 2);
             return answer(l, [&] {
                 mod_data::Hold hold;
                 const auto before = store(l).restore(id, place);
                 hold.replaced();
                 lua_pushboolean(l, true);
                 if (before) push_backup(l, *before);
                 return before ? 2 : 1;
             });
         }},
        {"rename", [](lua_State* l) {
             const std::string id = luaL_checkstring(l, 1), name = luaL_checkstring(l, 2);
             return answer(l, [&] { store(l).rename(id, name); lua_pushboolean(l, true); return 1; });
         }},
        {"remove", [](lua_State* l) {
             const std::string id = luaL_checkstring(l, 1);
             return answer(l, [&] { store(l).remove(id); lua_pushboolean(l, true); return 1; });
         }},
        // lock(true) is true if no other script works with the saves; lock(false) gives them free again
        {"lock", [](lua_State* l) {
             const void *mine = &of(l), *owner = nullptr;
             if (lua_toboolean(l, 1)) lua_pushboolean(l, g_saving.compare_exchange_strong(owner, mine) || owner == mine);
             else lua_pushboolean(l, g_saving.compare_exchange_strong(owner = mine, nullptr));
             return 1;
         }},
        // The module that knows the save system of this game, as require() wants it: saves/<name of the game>
        {"script", [](lua_State* l) {
             std::error_code error;
             for (fs::directory_iterator it(of(l).around_.scripts / "lib" / "saves", error), end; !error && it != end; it.increment(error)) {
                 if (it->path().extension() != L".lua" || !is_for(utf8(it->path().stem()), game_names())) continue;
                 push_text(l, "saves/" + utf8(it->path().stem()));
                 return 1;
             }
             lua_pushnil(l);
             return 1;
         }},
        {nullptr, nullptr}};
    luaL_newlib(L, functions);
    if (!of(L).around_.tell) return;
    lua_pushcfunction(L, [](lua_State* l) {
        of(l).around_.tell(json_of(l, 1));
        return 0;
    });
    lua_setfield(L, -2, "tell");
}

int LuaScript::searcher(lua_State* L) {
    std::string name = luaL_checkstring(L, 1);
    std::replace(name.begin(), name.end(), '.', '/');
    std::string tried;
    for (const std::string& place : of(L).around_.modules) {
        const std::string path = place + name + ".lua", file = shown(path);
        std::string source;
        if (!read_file(of(L).around_.scripts / from_utf8(path), source)) {
            tried += "\n\tno file '" + file + "'";
            continue;
        }
        if (luaL_loadbufferx(L, source.data(), source.size(), ("@" + file).c_str(), "t") != LUA_OK) return lua_error(L);
        lua_pushstring(L, file.c_str());
        return 2;
    }
    lua_pushstring(L, tried.c_str());
    return 1;
}

}  // namespace

std::string check_lua(const std::string& name, const std::string& source) {
    const std::unique_ptr<lua_State, void (*)(lua_State*)> L(luaL_newstate(), lua_close);
    if (!L) return "not enough memory";
    if (luaL_loadbufferx(L.get(), source.data(), source.size(), ("@" + name).c_str(), "t") == LUA_OK) return {};
    return lua_tostring(L.get(), -1);
}

std::shared_ptr<Script> make_lua(IRuntime& rt, std::string name, std::string source, Surroundings around) {
    return std::make_shared<LuaScript>(rt, std::move(name), std::move(source), std::move(around));
}

}  // namespace lens::script
