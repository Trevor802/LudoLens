// Checks loading, reloading and stopping of scripts, with a made-up runtime instead of a game.
// Pass the name of one group to run only that one: basics, reload, hang, objects, enable, unload, and for Lua
// draw, lua, lua-threads, lua-hang, lua-memory, console. And mods, sounds, saves, ai.
#include <windows.h>
#include <xinput.h>
#include <fcntl.h>
#include <io.h>
#include <bcrypt.h>
#include <tlhelp32.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

#include "agent/ai_chat.h"
#include "agent/chat_history.h"
#include "agent/ai_link.h"
#include "common/ai_pipe.h"
#include "common/json.h"
#include "common/language.h"
#include "common/saves.h"
#include "agent/gamepad.h"
#include "agent/main_thread.h"
#include "agent/mouse.h"
#include "agent/drawings.h"
#include "agent/requests.h"
#include "agent/sounds.h"
#include "hook/hook.h"
#include "script/files.h"
#include "script/folders.h"
#include "common/settings.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "injector/zip.h"
#include "script/host.h"
#include "script/lua_imgui.h"
#include "script/script.h"

#pragma comment(lib, "bcrypt.lib")

using namespace lens;
using script::ScriptInfo;

static int g_failures;
// A gamepad that is not there. It is put in the way that other programs do it, such as Steam: with a jump at the start of the function.
static XINPUT_GAMEPAD g_pad{};
static DWORD WINAPI made_up_pad(DWORD user, XINPUT_STATE* state) {
    if (user != 1) return ERROR_DEVICE_NOT_CONNECTED;
    state->dwPacketNumber = GetTickCount();
    state->Gamepad = g_pad;
    return ERROR_SUCCESS;
}
static bool make_up_pad(void* target) {
    const auto from = reinterpret_cast<std::uintptr_t>(target);
    auto to = reinterpret_cast<std::uintptr_t>(&made_up_pad);
#ifdef _WIN64
    // The jump does not reach far, so it goes by way of a place nearby.
    std::uint8_t* near_by = nullptr;
    for (std::uintptr_t at = (from & ~std::uintptr_t{0xFFFF}) - 0x10000; target && !near_by && from - at < 0x70000000; at -= 0x10000)
        near_by = static_cast<std::uint8_t*>(VirtualAlloc(reinterpret_cast<void*>(at), 4096, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    if (!near_by) return false;
    const std::uint8_t far_jump[6] = {0xFF, 0x25};  // to the address that follows
    std::memcpy(near_by, far_jump, 6);
    std::memcpy(near_by + 6, &to, 8);
    to = reinterpret_cast<std::uintptr_t>(near_by);
#endif
    std::uint8_t jump[5] = {0xE9};
    const auto distance = static_cast<std::int32_t>(to - from - 5);
    std::memcpy(jump + 1, &distance, 4);
    DWORD before = 0;
    if (!target || !VirtualProtect(target, sizeof(jump), PAGE_EXECUTE_READWRITE, &before)) return false;
    std::memcpy(target, jump, sizeof(jump));
    VirtualProtect(target, sizeof(jump), before, &before);
    return FlushInstructionCache(GetCurrentProcess(), target, sizeof(jump)) != 0;
}

static std::atomic<int> g_downs, g_ups;  // keys and mouse buttons that the game's window hears of
static void check(bool ok, const char* what) { std::printf("%s %s\n", ok ? "ok  " : "FAIL", what); g_failures += !ok; }

struct FakeRef : ObjectRef {
    explicit FakeRef(int* p) : at(p) { ++alive; }
    bool is_same(const ObjectRef& other) const override { return at == other.identity() && made == static_cast<const FakeRef&>(other).made; }
    ~FakeRef() override { --alive; }
    const void* identity() const override { return at; }
    int* at;
    static inline std::atomic<int> alive{0}, generation{0};
    const int made = generation;  // another object may get the address of an earlier one
};

// One class, "Game.Player", with a field `health`, a method Hit(int) and a method Throw().
// Three assets, two of them with the same name, handed out in two parts.
struct FakeAssets final : GameAssets {
    FakeAssets(IRuntime& rt, std::vector<ObjectPtr> of) : GameAssets(rt), objects(std::move(of)) {}
    std::vector<ObjectPtr> objects;
    int step = 0;
    const std::vector<AssetKind>& kinds() const override {
        static const std::vector<AssetKind> all{{"Textures", "", {}, true}, {"Sounds", "", {}}};
        return all;
    }
    AssetPart list(std::size_t kind, bool restart) override {
        step = restart ? 0 : step + 1;
        const auto one = [&](std::size_t i, const char* name) { return GameAsset{objects[i], name, "Texture2D", {}, "UnityEngine.Texture2D"}; };
        AssetPart p;
        if (kind == 1) p.assets = {{nullptr, "Hero shout", "AudioClip", {}, "UnityEngine.AudioClip"}};
        else if (step) p.assets = {one(1, "atlas0")};
        else p.assets = {one(0, "atlas0"), one(1, "Red hero")}, p.done = false;
        return p;
    }
    // 2 by 1: red, and a green that cannot be seen. The other object has no picture.
    AssetPicture picture(const ObjectPtr& o, unsigned, bool) override {
        AssetPicture p;
        if (o->identity() != objects[0]->identity()) p.error = "no picture here";
        else p.width = 2, p.height = 1, p.pixels = {200, 0, 0, 255, 0, 255, 0, 0};
        return p;
    }
    AssetDetails details(const ObjectPtr&) override { return {true, {{"Width", "2"}}, {}}; }
};

class FakeRuntime final : public IRuntime {
public:
    int player = 100, other = 50, half_code = 0;
    std::atomic<int> wrong_thread{0};
    std::atomic<std::shared_ptr<CallObserver>> observer;
    std::mutex mutex;
    std::vector<std::string> lines;
    ClassInfo cls{&player, "Game", "Player", "Game.dll"};
    ClassInfo lost{&lost, "Game", "Lost", "Game.dll"};  // the game was built without it

    Value object(int* p) { Value v; v.kind = Value::Kind::Object; v.object = std::make_shared<FakeRef>(p); v.cls = cls.handle; return v; }
    int* at(const ObjectPtr& o) { wrong_thread += !main_thread::is_current(); return static_cast<FakeRef&>(*o).at; }
    bool logged(const std::string& text) {
        std::lock_guard lock(mutex);
        for (const auto& l : lines) if (l.find(text) != l.npos) return true;
        return false;
    }
    bool logged_again(const std::string& text) {
        std::lock_guard lock(mutex);
        return std::count_if(lines.begin(), lines.end(), [&](const std::string& l) { return l.find(text) != l.npos; }) > 1;
    }
    // Long, for slow machines; it goes on as soon as the text is there.
    bool wait(const std::string& text, int seconds = 20) {
        for (int i = 0; i < seconds * 100; ++i, Sleep(10)) if (logged(text)) return true;
        std::printf("     never logged: %s\n", text.c_str());
        std::lock_guard lock(mutex);
        for (std::size_t i = lines.size() > 3 ? lines.size() - 3 : 0; i < lines.size(); ++i) std::printf("     | %s\n", lines[i].c_str());
        return false;
    }

    const char* backend() const override { return "fake"; }
    std::vector<ClassInfo> classes() override { return {cls}; }
    bool left_out(Handle c) override { return c == &lost; }
    std::vector<MethodInfo> left_out_methods(const ClassInfo& c) override {
        if (!left_out(c.handle)) return {};
        MethodInfo load;
        load.handle = &lost; load.name = "Load"; load.is_static = load.has_code = true; load.return_type = "System.Int32"; load.params = {{"a", "System.Int32"}};
        return {load};
    }
    std::vector<MethodInfo> methods(const ClassInfo& c) override {
        if (left_out(c.handle)) return {};
        MethodInfo hit, thrower;
        hit.handle = hit.address = this; hit.name = "Hit"; hit.return_type = "System.Int32"; hit.params = {{"amount", "System.Int32"}};
        thrower.handle = thrower.address = &player; thrower.name = "Throw";
        MethodInfo split, half, two;  // int Split(int amount, out int half, ref int total), void Half(out int), void Half(out int, out int)
        split.handle = split.address = &other; split.name = "Split"; split.return_type = "System.Int32";
        split.params = {{"amount", "System.Int32"}, {"half", "System.Int32&", ParamInfo::Out}, {"total", "System.Int32&", ParamInfo::Ref}};
        half.handle = half.address = &half_code; half.name = "Half"; half.return_type = "System.Void"; half.params = {{"a", "System.Int32&", ParamInfo::Out}};
        two = half; two.params.push_back({"b", "System.Single&", ParamInfo::Out});
        return {hit, thrower, split, two, half};
    }
    MethodHits find_methods(const MemberSearch&) override { return {}; }
    FieldHits find_fields(const MemberSearch&) override { return {}; }
    std::vector<Row> statics(const ClassInfo&) override { return {}; }
    ObjectView inspect(const ObjectPtr& o, std::size_t) override {
        ObjectView v;
        v.alive = true; v.cls = cls; v.label = text_of(o);
        Row health;
        health.field.name = "health"; health.field.type = "System.Int32"; health.text = std::to_string(*at(o));
        v.rows = {health};
        return v;
    }
    Life life_of(const ObjectPtr&) override { return Life::Plain; }
    std::vector<Instance> instances(const ClassInfo&, std::string&) override {
        std::vector<Instance> all(2);
        all[0].object = object(&player).object; all[1].object = object(&other).object;
        for (auto& i : all) i.cls = cls.handle, i.label = text_of(i.object);
        return all;
    }
    std::string write(const ObjectPtr&, const FieldInfo&, const Argument&) override { return {}; }
    Row read_field(const ObjectPtr&, const FieldInfo&, std::string&) override { return {}; }
    Property read_property(const ObjectPtr&, const Property& p) override { return p; }
    std::string write_property(const ObjectPtr&, const Property&, const Argument&) override { return {}; }
    InvokeResult invoke(const ObjectPtr&, const MethodInfo&, const std::vector<Argument>&) override { return {}; }
    std::vector<Handle> object_params(const MethodInfo&) override { return {}; }
    bool accepts(Handle, const ObjectPtr&) override { return false; }
    std::string watch(const ClassInfo&, const MethodInfo&) override { return {}; }
    void unwatch(Handle) override {}
    std::string set_condition(Handle, const std::string&) override { return {}; }
    std::string capture_game_log() override { return {}; }
    void set_filter(const InstanceFilter&) override {}
    InstanceFilter::Parent parent_of() const override { return [](void*) -> void* { return nullptr; }; }
    std::vector<WatchInfo> watches() override { return {}; }
    std::vector<LogEntry> entries;
    void take_log(std::vector<LogEntry>& out) override { std::lock_guard lock(mutex); out = std::move(entries); entries.clear(); }
    void write_log(LogKind kind, LogSource source, std::string text) override {
        std::lock_guard lock(mutex);
        LogEntry e;
        e.kind = kind; e.source = source; e.text = text;
        entries.push_back(std::move(e));
        lines.push_back(std::move(text));
    }
    ClassInfo find_class(const std::string& name) override { return name == "Game.Lost" ? lost : name == "Game.Player" || name == "UnityEngine.GameObject" ? cls : ClassInfo{}; }
    ClassInfo class_info(Handle c) override { return left_out(c) ? lost : cls; }
    std::vector<FieldInfo> fields(const ClassInfo& c) override { if (left_out(c.handle)) return {}; FieldInfo f; f.handle = this; f.name = stamp ? "mana" : "health"; return {f}; }
    std::atomic<std::uint64_t> stamp{0};  // another class is now where this one was
    std::uint64_t class_stamp(Handle) override { return stamp; }
    CallResult get(const ObjectPtr& o, const FieldInfo&) override { return {{}, Value::of(static_cast<std::int64_t>(*at(o)))}; }
    std::string set(const ObjectPtr& o, const FieldInfo&, const Value& v) override {
        if (v.kind != Value::Kind::Int) return "not a number";
        *at(o) = static_cast<int>(v.integer);
        return {};
    }
    int fit(const MethodInfo& m, const std::vector<Value>& args, std::string& error) override {
        if (args.size() == m.given()) return 8 - static_cast<int>(m.returned());
        error = "count";
        return 0;
    }
    // Makes the call the way the hub would.
    int hit(int* who, int amount) {
        struct Made final : Call {
            Made(FakeRuntime& r, int* w, int a) : rt(r), who(w), amount(a) {}
            FakeRuntime& rt;
            int* who;
            int amount, after = 0;
            const void* id() const override { return this; }
            bool has_self() const override { return true; }
            Value self() override { return rt.object(who); }
            std::size_t argument_count() const override { return 1; }
            Value argument(std::size_t) override { return Value::of(static_cast<std::int64_t>(amount)); }
            bool returns() const override { return true; }
            Value result() override { return Value::of(static_cast<std::int64_t>(after)); }
            std::string set_self(const Value&) override { return "no"; }
            std::string set_argument(std::size_t, const Value& v) override { amount = static_cast<int>(v.integer); return {}; }
            std::string set_result(const Value& v) override { after = static_cast<int>(v.integer); return {}; }
        } call(*this, who, amount);
        const auto o = observer.load();
        if (o) o->enter(call);
        *who -= call.amount;
        call.after = *who;
        if (o) o->leave(call);
        return call.after;
    }
    CallResult call(const ObjectPtr& o, const MethodInfo& m, const std::vector<Value>& args) override {
        const auto n = [](int v) { return Value::of(static_cast<std::int64_t>(v)); };
        const int a = args.empty() ? 0 : static_cast<int>(args[0].integer);
        if (m.name == "Load") return {{}, n(a * 2)};
        if (m.name == "Split") return {{}, n(a), {n(a / 2), n(static_cast<int>(args[1].integer) + a)}};
        if (m.name == "Half") return {{}, {}, m.params.size() == 1 ? std::vector<Value>{n(*at(o) / 2)} : std::vector<Value>{n(1), n(2)}};
        if (m.name == "Throw") throw std::runtime_error("thrown by the game");
        return {{}, Value::of(static_cast<std::int64_t>(hit(at(o), static_cast<int>(args[0].integer))))};
    }
    CallResult allocate(const ClassInfo&) override { return {"no", {}}; }
    CallResult type_object(const ClassInfo&) override { return {"no", {}}; }
    CallResult objects(const ClassInfo&, std::vector<Value>& out) override { out = {object(&player), object(&other)}; return {}; }
    Handle class_of(const ObjectPtr&) override { return cls.handle; }
    CallResult make_array(const ClassInfo&, std::size_t) override { return {"no", {}}; }
    std::string fill_array(const ObjectPtr&, const void*, std::size_t) override { return "no"; }
    bool call_engine(const char*, const ObjectPtr&, bool, void*) override { return false; }
    bool is_array(Handle) override { return false; }
    std::size_t array_length(const ObjectPtr&) override { return 0; }
    CallResult get_element(const ObjectPtr&, std::size_t) override { return {}; }
    std::string set_element(const ObjectPtr&, std::size_t, const Value&) override { return {}; }
    std::string text_of(const ObjectPtr& o) override { return at(o) == &player ? "player" : "other"; }
    std::string observe(const ClassInfo&, const MethodInfo& m, std::shared_ptr<CallObserver> o) override { if (m.name == "Load") return "left out"; observer = std::move(o); return {}; }
    bool events = false;
    Features features() const override { Features f; f.events = events; return f; }
    std::string listen(const ObjectPtr&, const FieldInfo& f, std::shared_ptr<CallObserver> o) override { if (f.name != "health") return "not an event"; observer = std::move(o); return {}; }
    void unobserve(const CallObserver* o) override { if (observer.load().get() == o) observer = nullptr; }
    bool stop_watching() override { return true; }
    void collect() override {}
};

int g_bytes[4] = {0x11223344, -5, 0, 0};  // for the memory functions
static std::filesystem::path g_folder;
static void save(const char* name, const std::string& text) { std::ofstream(g_folder / name, std::ios::binary) << text; }
template <class F> static auto on_main(F f) {
    std::atomic<bool> done{false};
    decltype(f()) out{};
    main_thread::post([&] { out = f(); done = true; });
    while (!done) Sleep(1);
    return out;
}
static ScriptInfo info(script::ScriptHost& host, const char* file) {
    for (const auto& s : host.list()) if (s.file == file) return s;
    return {};
}
static bool reaches(script::ScriptHost& host, const char* file, ScriptInfo::State state) {
    for (int i = 0; i < 2000; ++i, Sleep(10)) if (info(host, file).state == state) return true;
    return false;
}

static void run(const std::string& group) {
    const auto all = group.empty();
    FakeRuntime rt;
    // Not into the recycle bin of whoever runs the tests.
    script::ScriptHost host(rt, g_folder, [](const std::filesystem::path& p) { std::error_code error; return std::filesystem::remove(p, error); });
    using S = ScriptInfo::State;
    save("probe.lua", "");
    host.start("probe.lua");
    const bool works = reaches(host, "probe.lua", S::Running);
    check(works, "the engine starts");
    if (!works) {
        std::printf("     state %d, main thread answers: ", static_cast<int>(info(host, "probe.lua").state));
        std::atomic<bool> alive{false};
        main_thread::post([&] { alive = true; });
        for (int i = 0; i < 50 && !alive; ++i) Sleep(10);
        std::printf("%d\n", static_cast<int>(alive));
        rt.wait("(details)");
        check(host.shutdown(), "clean shutdown");
        return;
    }
    if (all || group == "basics") {
        save("idle.lua", "createTimer(5, function() print('the others go on') end)");
        save("syntax.lua", "local a = 1\nlocal b = = 2\n");
        save("throws.lua", "\nlocal function inner() error('oops') end\ninner()\n");
        save("late.lua", "createTimer(1, function() missing() end)\n");
        host.start("syntax.lua"); host.start("throws.lua"); host.start("late.lua"); host.start("idle.lua");
        check(reaches(host, "syntax.lua", S::Failed) && info(host, "syntax.lua").error.find("syntax.lua:2") != std::string::npos, "syntax error with its line");
        check(reaches(host, "throws.lua", S::Failed), "error at the start");
        std::printf("     %s\n", info(host, "throws.lua").error.c_str());
        check(info(host, "throws.lua").error.find("throws.lua:2") != std::string::npos && info(host, "throws.lua").error.find("prelude") == std::string::npos, "the error names the file and line");
        check(rt.wait("missing") && reaches(host, "late.lua", S::Running), "an error in a timer is reported and the script goes on");
        check(rt.wait("the others go on"), "other scripts are not affected");
        save("flood.lua", "for i = 0, 4999 do print('flood', i) end");
        host.start("flood.lua");
        reaches(host, "flood.lua", S::Running);
        check(rt.wait("too many messages") && !rt.logged("flood 4000"), "flood is cut off");
        host.stop("idle.lua");
        check(reaches(host, "idle.lua", S::Stopped), "stopped");
        save("old.js", "console.log('no longer a script')");
        Sleep(500);
        check(info(host, "old.js").file.empty(), "other files are not listed");
    }
    if (all || group == "reload") {
        save("again.lua", "Lens.hook(Lens.class('Game.Player'), 'Hit', { enter = function(c) c.args[1] = 1 end, leave = function(c) c.result = c.result + 1000 end }) print('one')");
        host.start("again.lua");
        check(rt.wait("one") && reaches(host, "again.lua", S::Running) && info(host, "again.lua").hooks == 1, "hooked");
        // The scripts go on when the test says so: after a fixed time, a busy computer may not be ready.
        const auto go_on = [](const char* file, const std::string& code) {
            return "local t = createTimer() t.Interval = 20 t.OnTimer = function() local f = io.open('" + (g_folder / file).generic_string() + "') if f then f:close() t.destroy() " + code + " end end";
        };
        save("gone.lua", "h = Lens.hook(Lens.class('Game.Player'), 'Hit', function() end) print('waits') " + go_on("gone.txt", "h.remove() print('goes on')"));
        const auto kept = rt.observer.load();
        host.start("gone.lua");
        check(rt.wait("waits") && reaches(host, "gone.lua", S::Running), "a hook on a class that will be unloaded");
        rt.observer.load()->lost();
        check(rt.wait("[gone.lua] This hook has ended") && rt.logged("Player.Hit"), "the log tells that a hook has ended");
        for (int i = 0; i < 100 && info(host, "gone.lua").hooks; ++i) Sleep(10);
        check(info(host, "gone.lua").hooks == 0, "and it is no longer counted");
        save("gone.txt", "now");
        check(rt.wait("goes on"), "removing it afterwards does nothing");
        save("reuse.lua", "local P = Lens.class('Game.Player') local known = {} known[Lens.instances(P)[1]] = true print('same', known[Lens.instances(P)[1]]) " + go_on("reuse.txt", "print('then', known[Lens.instances(P)[1]])"));
        host.start("reuse.lua");
        check(rt.wait("same true"), "an object is the same each time");
        ++FakeRef::generation;
        save("reuse.txt", "now");
        check(rt.wait("then nil"), "a new object at the address of an earlier one is another one");
        host.stop("reuse.lua");
        reaches(host, "reuse.lua", S::Stopped);
        host.stop("gone.lua");
        reaches(host, "gone.lua", S::Stopped);
        rt.observer = kept;
        rt.player = 100;
        check(on_main([&] { return rt.hit(&rt.player, 40); }) == 1099, "argument and result changed");
        save("again.lua", "Lens.hook(Lens.class('Game.Player'), 'Hit', function(c) c.args[1] = 2 c.self:Hit(0) end) print('second')");
        check(rt.wait("second"), "reloaded when saved");
        rt.player = 100;
        check(on_main([&] { return rt.hit(&rt.player, 40); }) == 98, "old hook gone, new one works and may call its own method");
        std::thread([&] { rt.other = 10; check(rt.hit(&rt.other, 5) == 8, "hook on another thread"); }).join();
        save("again.lua", "this is not lua");
        check(rt.wait("again.lua:1:") && info(host, "again.lua").state == S::Running, "a broken version leaves the old one running");
        rt.player = 100;
        check(on_main([&] { return rt.hit(&rt.player, 40); }) == 98, "and its hook works");
        save("again.lua", "local h = Lens.hook(Lens.class('Game.Player'), 'Hit', function() end) h.remove() h.remove() print('third')");
        check(rt.wait("third") && !rt.observer.load(), "remove()");
        std::filesystem::remove(g_folder / "again.lua");
        for (int i = 0; i < 200 && !info(host, "again.lua").file.empty(); ++i) Sleep(10);
        check(info(host, "again.lua").file.empty(), "a deleted file stops its script");
    }
    if (all || group == "hang") {
        save("endless.lua", "print('looping') while true do end");
        host.start("endless.lua");
        check(rt.wait("looping"), "endless loop started");
        host.stop("endless.lua");
        check(reaches(host, "endless.lua", S::Stopped), "endless loop stopped from outside");
        check(on_main([] { return 7; }) == 7, "the game goes on");
        save("endless.lua", "local t = createTimer() t.Interval = 1 t.OnTimer = function() pcall(function() while true do end end) end print('again')");
        host.start("endless.lua");
        rt.wait("again");
        Sleep(50);
    }
    if (all || group == "objects") {
        save("many-objects.lua", "local P = Lens.class('Game.Player') for i = 1, 2000 do Lens.instances(P) end print('objects done')");
        host.start("many-objects.lua");
        check(rt.wait("objects done"), "many objects");
        for (int i = 0; i < 2000 && FakeRef::alive > 4; ++i) Sleep(10);
        check(FakeRef::alive <= 4, "unused objects are released");
        host.stop("many-objects.lua");
        reaches(host, "many-objects.lua", S::Stopped);
        check(FakeRef::alive == 0, "none left after stopping");
        host.evaluate("H = Lens.instances(Lens.class('Game.Player'))[1] print('before', pcall(function() return H.health end))");
        const bool before = rt.wait("before true");
        rt.stamp = 1;
        host.evaluate("print('after', pcall(function() return H.health end)) print('mana', pcall(function() return H.mana end)) H = nil");
        check(before && rt.wait("after false") && rt.wait("mana true"), "the members of a class are read anew when another takes its place");
        rt.stamp = 0;
        host.reset_console();
    }
    if (all || group == "draw") {
        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2(400, 400);
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        io.Fonts->AddFontDefault();
        // One picture with the onDraw() of a script. The first widget is at the top left.
        const auto picture = [&](const char* file, bool pressed = false) {
            io.DeltaTime = 1 / 60.0f;
            io.AddMousePosEvent(12, 12);
            io.AddMouseButtonEvent(0, pressed);
            ImGui::NewFrame();
            ImGui::SetNextWindowPos(ImVec2(0, 0));
            ImGui::SetNextWindowSize(ImVec2(400, 400));
            ImGui::Begin("panel", nullptr, ImGuiWindowFlags_NoDecoration);
            const bool drawn = host.draw(file);
            const bool inside = std::string(ImGui::GetCurrentWindowRead()->Name) == "panel" && ImGui::GetCurrentContext()->CurrentWindowStack.Size == 2 && !ImGui::GetCurrentTable();
            ImGui::End();
            ImGui::Render();
            return drawn && inside;
        };
        const auto shown = [&](const char* file) {
            for (int i = 0; i < 2000; ++i, Sleep(10)) if (info(host, file).draws) return true;
            return false;
        };
        save("draw.lua", "clicks, on, height = 0, true, 2.5\n"
             "function onDraw() N = (N or 0) + 1\n if ImGui.Button('Do it') then clicks = clicks + 1 queue(function() print('clicked', clicks, inMainThread()) end) end\n"
             " on = ImGui.Checkbox('On', on) local h, changed = ImGui.SliderFloat('Height', height, 1, 10) same = h == height and not changed\n"
             " choice = ImGui.Combo('Kind', 2, { 'a', 'b' }) name = ImGui.InputText('Name', 'me')\n"
             " if ImGui.BeginTable('t', 2) then ImGui.TableNextColumn() ImGui.Text(1) ImGui.TableNextColumn() ImGui.Text('two') ImGui.EndTable() end end");
        host.start("draw.lua");
        check(shown("draw.lua"), "draw: a script with onDraw() is found");
        bool fine = picture("draw.lua") && picture("draw.lua") && picture("draw.lua", true) && picture("draw.lua", false);
        check(fine && rt.wait("clicked 1 true"), "draw: a click gets to the main thread");
        host.stop("draw.lua");
        reaches(host, "draw.lua", S::Stopped);
        check(picture("draw.lua"), "draw: nothing after it was stopped");

        const auto fails = [&](const char* code, const char* why) {
            save("bad.lua", code);
            host.start("bad.lua");
            const bool found = shown("bad.lua");
            const bool whole = picture("bad.lua") && picture("bad.lua");
            const bool told = rt.wait(why);
            host.stop("bad.lua");
            reaches(host, "bad.lua", S::Stopped);
            return found && whole && told;
        };
        check(fails("local p = Lens.instances(Lens.class('Game.Player'))[1] function onDraw() ImGui.Text(p.health) end", "cannot use it"), "draw: the game is out of bounds");
        check(fails("function onDraw() ImGui.BeginTable('t', 2) ImGui.TreeNode('x') ImGui.PushID('y') end", "has to end each PushID"), "draw: what is left open is closed");
        check(fails("function onDraw() ImGui.EndTable() end", "no BeginTable to end"), "draw: nothing of the panel can be ended");
        check(fails("function onDraw() while true do pcall(function() while true do end end) end end", "takes too long"), "draw: an endless loop is ended");
        check(fails("function onDraw() sleep(1000) end", "cannot use it"), "draw: no waiting");
        save("outside.lua", "print('outside', pcall(ImGui.Button, 'x'))");
        host.start("outside.lua");
        check(rt.wait("outside false ImGui only works"), "draw: only in onDraw()");
        host.stop("outside.lua");

        // A key is chosen with the button. It counts when it is up again, so that the new hotkey does not run at once.
        static int down_key = 0, short_key = 0;  // the second was pressed and let go between two pictures
        script::g_key_state = [](int key) -> short { return key == down_key ? -32768 : key == std::exchange(short_key, key == short_key ? 0 : short_key) ? 1 : 0; };
        save("key.lua", "key = VK_F6 function onDraw() local c key, c = ImGui.KeyButton('Save', key) if c then print('key is', key == VK_F8) end end");
        host.start("key.lua");
        shown("key.lua");
        const auto press = [&](int key) { down_key = key; picture("key.lua"); picture("key.lua"); down_key = 0; };
        const auto choose = [&] { picture("key.lua"); picture("key.lua", true); for (int i = 0; i < 3; ++i) picture("key.lua"); };
        press(VK_F8);
        picture("key.lua");
        check(!rt.logged("key is"), "draw: a key alone changes nothing");
        choose();
        const bool holds = ImGui::GetIO().WantTextInput;
        press(VK_ESCAPE);
        picture("key.lua");
        check(holds && !rt.logged("key is"), "draw: Escape leaves the key");
        choose();
        press(VK_F8);
        const bool early = rt.logged("key is");
        picture("key.lua");
        check(!early && rt.logged("key is true"), "draw: a new key");
        short_key = VK_F9;
        choose();
        picture("key.lua");
        check(!rt.logged("key is false"), "draw: not one from before the click");
        short_key = VK_F9;
        picture("key.lua");
        picture("key.lua");
        check(rt.logged("key is false"), "draw: a short press counts");
        host.stop("key.lua");
        script::g_key_state = nullptr;
        check(script::Script::key_name(VK_F6) == "F6" && script::Script::key_name('U') == "U" && script::Script::key_name(VK_NEXT) == "PageDown" && script::Script::key_name(VK_CONTROL) == "Ctrl", "draw: names of keys");

        save("slow.lua", "function onDraw() local t = os.clock() while os.clock() - t < 0.004 do end end");
        host.start("slow.lua");
        shown("slow.lua");
        for (int i = 0; i < 250; ++i) picture("slow.lua");
        check(rt.logged("onDraw() is slow") && !rt.logged_again("onDraw() is slow"), "draw: one warning if it is slow");
        check(!rt.logged("[key.lua] onDraw() is slow"), "draw: none for others");
        host.stop("slow.lua");

        // The game stays in the script for long: the panel skips it, and goes on after that.
        save("busy.lua", "function onDraw() end queue(function() local t = getTickCount() while getTickCount() - t < 1500 do end print('free again') end)");
        host.start("busy.lua");
        shown("busy.lua");
        ImGui::NewFrame();
        const auto before = GetTickCount64();
        const bool skipped = !host.draw("busy.lua");
        const auto took = GetTickCount64() - before;
        ImGui::Render();
        check(skipped && took < 1000 && rt.wait("free again") && picture("busy.lua"), "draw: a busy script does not hold up the panel");
        host.stop("busy.lua");
        reaches(host, "busy.lua", S::Stopped);

        // Both at once, and objects of the game that become garbage meanwhile.
        save("both.lua", "local P = Lens.class('Game.Player') n = 0 local t = createTimer() t.Interval = 1 t.OnTimer = function() for i = 1, 200 do n = n + Lens.instances(P)[1].health * 0 + 1 end end\n"
             "function onDraw() for i = 1, 300 do ImGui.Text('row ' .. i .. ' ' .. n) end D = (D or 0) + 1 if D >= 200 and n > 0 and not told then told = true print('drew 200') end end");
        host.start("both.lua");
        shown("both.lua");
        fine = true;
        int tries = 0, drawn = 0;
        for (const auto start = GetTickCount64(); GetTickCount64() - start < 20000 && !rt.logged("drew 200"); ++tries) fine &= ImGui::GetCurrentContext() != nullptr, drawn += picture("both.lua");
        const std::string trouble = info(host, "both.lua").error;
        host.stop("both.lua");
        check(fine && rt.logged("drew 200") && reaches(host, "both.lua", S::Stopped), "draw: beside the game's own thread");
        if (!rt.logged("drew 200")) std::printf("     after %d pictures, %d drawn: %s\n", tries, drawn, trouble.c_str());
        for (int i = 0; i < 2000 && FakeRef::alive > 0; ++i) Sleep(10);
        check(FakeRef::alive == 0, "draw: no objects are left");
        ImGui::DestroyContext();
    }
    if (all || group == "config") {
        const auto memory = g_folder / "game.json";
        std::filesystem::remove(memory);
        std::ofstream(memory, std::ios::binary) << "{\"favorites\": [\"a\"], \"options\": {\"scripts/other.lua\": {\"x\": 1}, \"scripts/config.lua\": {\"name\": 5, \"count\": 7}}}";
        const auto kept = [&] { std::string text; script::read_file(memory, text); return text; };
        script::ScriptHost own(rt, g_folder, {}, memory);
        const std::string start = "c = Lens.config { on = true, height = 2.5, name = 'a', count = 3, key = VK_F6 }\n";
        const auto run = [&](const std::string& code) {
            save("config.lua", start + code);
            own.start("config.lua");
            const bool ran = reaches(own, "config.lua", S::Running);
            if (!ran) std::printf("     state %d %s\n", static_cast<int>(info(own, "config.lua").state), info(own, "config.lua").error.c_str());
            own.stop("config.lua");
            return ran && reaches(own, "config.lua", S::Stopped);
        };
        check(run("print('first', c.on, c.height, c.name, c.count, c.key)") && rt.wait("first true 2.5 a 7 117"), "config: defaults, kept values, and none of another kind");
        check(kept().find("\"on\"") == std::string::npos, "config: nothing is written without a change");
        check(run("c.on = false c.height = 0.1 c.name = '\u6728 \"x\"' c.count = 3") && kept().find("false") != std::string::npos, "config: written when it stops");
        check(kept().find("count") == std::string::npos && kept().find("0.1") != std::string::npos && kept().find("favorites") != std::string::npos && kept().find("other.lua") != std::string::npos,
              "config: the default again is not kept, and the rest of the file stays");
        check(run("print('second', c.on, c.height, c.name == '\u6728 \"x\"', c.count)") && rt.wait("second false 0.1 true 3"), "config: there the next time");
        check(run("print('wrong', pcall(function() c.other = 1 end)) print('kind', pcall(function() c.on = 1 end)) print('bad', pcall(function() c.height = 1/0 end)) print('table', pcall(Lens.config, { a = {} }))") &&
              rt.wait("wrong false") && rt.wait("no setting other") && rt.wait("on is a boolean") && rt.wait("cannot be this number") && rt.wait("a setting has a name"), "config: mistakes are told");
        save("config.lua", start + "createTimer(50, function() c.key = VK_F9 end) local n = 0 for k in pairs(c) do n = n + 1 end print('fields', n)");
        own.start("config.lua");
        bool written = false;
        for (int i = 0; i < 500 && !written; ++i, Sleep(10)) written = kept().find("120") != std::string::npos;
        check(written && rt.wait("fields 5"), "config: written while it runs");
        own.stop("config.lua");
        reaches(own, "config.lua", S::Stopped);
        run("c.on = true c.height = 2.5 c.name = 'a' c.key = VK_F6");
        check(kept().find("config.lua") == std::string::npos && kept().find("other.lua") != std::string::npos, "config: nothing of a script that has only defaults");
        check(own.shutdown(), "config: clean shutdown");
    }
    if (all || group == "lua") {
        save("a.lua", "local P = Lens.class('Game.Player')\nlocal list = Lens.instances(P)\nlocal p, q = list[1], list[2]\n"
             "p.health = 90 print('health', p.health, 'hit', p:Hit(5), 'text', p, q, P, 'join ' .. p)\nprint('same', Lens.instances(P)[1] == p, Lens.classof(p) == P, P['$instances']()[2] == q)\n"
             "local function err(f, ...) local ok, e = pcall(f, ...) return e end\n"
             "print('caught', err(function() p:Throw() end))\nprint('typo:', err(function() return p.helth end))\n"
             "print('set:', err(function() p.health = 'x' end))\nprint('colon:', err(function() p.Hit(5) end))\nprint('null:', err(function() Lens.hook(nil, 'Hit', print) end))\n"
             "print('table', {1, 2.5, x = 'a', y = {z = true}})\n"
             "local n, t = 0, createTimer() t.Interval = 5 t.OnTimer = function(self) n = n + 1 if n == 3 then self.destroy() print('interval done', self == t, t.enabled) end end\n"
             "createTimer(1, function(a, b) print('args', a, b) end, 'x', 2)\ncreateTimer(5, function() print('cleared timer ran') end):destroy()\n"
             "queue(function(a) print('queued', a, inMainThread(), synchronize(function(v) return v, nil, 3 end, 7)) end, 'q')\n"
             "print('exit', os.exit, 'ints', 10 // 3, 10 / 2)\n");
        host.start("a.lua");
        check(reaches(host, "a.lua", S::Running), "lua: a script runs");
        check(rt.wait("[a.lua] health 90 hit 85 text player other Game.Player join player"), "lua: fields, methods and text");
        save("out.lua", "local p = Lens.instances(Lens.class('Game.Player'))[2]\nprint('split', p:Split(10, 5)) print('half', p:Half()) print('both', p['Half(Int32&,Single&)'](p)) print('count', select('#', p:Half()), select('#', p:Hit(0)))\nprint('bad', pcall(function() p:Split(1, 2, 3) end))");
        host.start("out.lua");
        check(rt.wait("split 10 5 15") && rt.wait("half 25") && rt.wait("both 1 2") && rt.wait("count 1 1") && rt.wait("bad false"), "lua: ref and out parameters are returned");
        host.stop("out.lua"); reaches(host, "out.lua", S::Stopped);
        check(rt.wait("same true true true"), "lua: one object, one identity");
        check(rt.wait("caught a.lua:7: thrown by the game") && rt.wait("typo: a.lua:8: Game.Player") && rt.wait("set: a.lua:9: health: not a number"), "lua: errors name the line");
        check(rt.wait("colon: a.lua:10:") && rt.wait("null: a.lua:11:"), "lua: misuse is explained at the script's line");
        check(rt.wait("table {1, 2.5, x = \"a\", y = {z = true}}"), "lua: tables are printed");
        check(rt.wait("interval done true false") && rt.wait("args x 2") && rt.wait("queued q true 7 nil 3"), "lua: timers, queue and synchronize");
        check(!rt.logged("cleared timer ran") && rt.wait("exit nil ints 3 5.0"), "lua: cleared timer, no os.exit");
        check(!rt.wrong_thread, "lua: always on the main thread");
        save("lost.lua", "local L = Lens.class('Game.Lost') print('lost', L.Load(21), pcall(function() return L.Hit end)) print('no hook', pcall(Lens.hook, L, 'Load', print))");
        host.start("lost.lua");
        check(rt.wait("lost 42 false") && rt.wait("no hook false") && rt.logged("left out"), "lua: a method the game was built without can be called, but not hooked");
        host.stop("lost.lua"); reaches(host, "lost.lua", S::Stopped);
        save("assets.lua", "print('assets', Lens.assets)");
        host.start("assets.lua");
        std::string assets = (std::filesystem::path(g_folder).parent_path() / "assets").string();
        std::replace(assets.begin(), assets.end(), '\\', '/');
        check(rt.wait("[assets.lua] assets " + assets), "where the assets are");
        save("lists.lua", "local t = {} for i = 1, 5000 do t[i] = {i, 0.5, 0} end print('long list', pcall(Lens.class('Game.Lost').Load, t))\n"
                          "local holes = {1} holes[100000] = 2 print('holes', pcall(Lens.class('Game.Lost').Load, holes))\n"
                          "local name = Lens.assets .. '/../\u6a21\u578b.txt' local f = assert(io.open(name, 'wb')) f:write('model') f:close()\n"
                          "for line in io.lines(name) do print('read', line) end print('none', io.open(name .. 'x'))");
        host.start("lists.lua");
        check(rt.wait("long list true") && rt.wait("holes false"), "lua: long lists can be passed, but none with holes");
        check(rt.wait("read model") && rt.wait("none nil") && std::filesystem::exists(std::filesystem::path(g_folder).parent_path() / L"\u6a21\u578b.txt"), "lua: file names are UTF-8");
        std::filesystem::remove(std::filesystem::path(g_folder).parent_path() / L"\u6a21\u578b.txt");
        // The game has to be able to write its saves while a script reads them.
        const auto held = g_folder / "shared.sav";
        std::ofstream(held) << "old";
        save("reader.lua", "F = assert(io.open([[" + held.generic_string() + "]])) print('holds it', F:read('a'))");
        host.start("reader.lua");
        const bool holds = rt.wait("holds it old");
        const bool wrote = static_cast<bool>(std::ofstream(held) << "new" << std::flush);
        check(holds && wrote, "lua: the game can write a file that a script has open");
        // Many games, such as Hollow Knight, write a new file and put it in place of the old one.
        const auto fresh = g_folder / "shared.new", backup = g_folder / "shared.bak";
        std::ofstream(fresh) << "newer";
        const bool replaced = ReplaceFileW(held.c_str(), fresh.c_str(), backup.c_str(), 0, nullptr, nullptr);
        std::string now;
        std::ifstream(held) >> now;
        check(replaced && now == "newer", "lua: and replace it");
        host.stop("reader.lua"); reaches(host, "reader.lua", S::Stopped);
        std::filesystem::create_directories(g_folder / "lib");
        std::filesystem::copy_file(std::filesystem::path(LIBRARY) / "lib" / "obj.lua", g_folder / "lib" / "obj.lua", std::filesystem::copy_options::overwrite_existing);
        save("shape.obj", "mtllib shape.mtl\nv 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\nv 0 0 5 # a comment\nvt 0 0\nvt 1 0\nvt 1 1\nvn 0 0 1\nusemtl wood\nf 1/1/1 2/2/1 3/3/1 4//1\nusemtl nothing\nusemtl stone\nf -5 -4 -1\nf 1 2 \\\n 3\nf 1 1 1\n");
        save("shape.mtl", "newmtl wood\nmap_Kd C:\\old\\shape.obj\nnewmtl stone\nKd 1 0.5 0\n");
        save("model.lua", "local folder = Lens.assets:gsub('/assets$', '') local m = require('obj')(folder .. '/" + g_folder.filename().string() + "/shape.obj', function(x, y, z) return {x, z, y} end)\n"
                          "local a, b = m.parts[1], m.parts[2] print('parts', #m.parts, a.name, #a.points, table.concat(a.triangles, ' '), b.name, #b.points, table.concat(b.triangles, ' '))\n"
                          "print('normals', table.concat(a.normals[1], ' '), table.concat(b.normals[1], ' ')) print('size', table.concat(m.size, ' '), b.colour[2], a.picture:match('[^/]*$'))\n"
                          "local few = require('obj')(folder .. '/" + g_folder.filename().string() + "/shape.obj', function(x, y, z) return {x, z, y} end, 4) local t = {} for i, p in ipairs(few.parts) do t[i] = p.name .. #p.points end print('split', table.concat(t, ' '))\n"
                          "print('missing', require('obj')('nothing.obj'))");
        host.start("model.lua");
        check(rt.wait("parts 2 wood 4 0 1 2 0 2 3 stone 6 0 1 2 3 4 5"), "obj.lua: faces, materials and numbers from the end");
        check(rt.wait("normals 0 1 0 0.0 0.0 -1.0") || rt.wait("normals 0 1 0 -0.0 -0.0 -1.0") || rt.wait("normals 0 1 0 -0.0 0.0 -1.0") || rt.wait("normals 0 1 0 0.0 -0.0 -1.0"), "obj.lua: normals, also where the file has none");
        check(rt.wait("split wood4 stone3 stone3"), "obj.lua: no part has more points than wanted");
        check(rt.wait("size 1 5 1 0.5 shape.obj") && rt.wait("missing nil"), "obj.lua: size, colour and picture");
        for (const char* f : {"glb.lua", "json.lua", "model-files.lua", "model-animation.lua", "model-shapes.lua", "shape-lines.lua", "collision-view.lua"}) std::filesystem::copy_file(std::filesystem::path(LIBRARY) / "lib" / f, g_folder / "lib" / f, std::filesystem::copy_options::overwrite_existing);
        const auto glb = [&](const char* name, std::string json, const std::string& bytes) {
            json.resize((json.size() + 3) / 4 * 4, ' ');
            const auto number = [](std::size_t n) { const auto v = static_cast<std::uint32_t>(n); return std::string(reinterpret_cast<const char*>(&v), 4); };
            save(name, "glTF" + number(2) + number(28 + json.size() + bytes.size()) + number(json.size()) + "JSON" + json + number(bytes.size()) + std::string("BIN\0", 4) + bytes);
        };
        // A triangle of three points and its corners as shorts. Two objects show it: one moved, one that is its mirror image
        // and has whole numbers for its points, no normals, and a bone.
        const float at[] = {0, 0, 0, 1, 0, 0, 0, 1, 0}, up[] = {0, 0, 1, 0, 0, 1, 0, 0, 1}, uv[] = {0, 0, 1, 0, 0, 0.25f}, weights[] = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
        const float bind[] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, -5, 1};
        const std::uint16_t corner[] = {0, 1, 2, 0}, small[] = {0, 0, 0, 0, 65535, 0, 0, 0, 0, 65535, 0, 0};
        const std::uint8_t joints[12] = {};
        std::string bytes;
        const auto add = [&](const auto& data) { bytes.append(reinterpret_cast<const char*>(&data), sizeof(data)); };
        add(at); add(up); add(uv); add(corner); add(small); add(joints); add(weights); add(bind);  // from 0, 36, 72, 96, 104, 128, 140, 188
        bytes += "\x89PNG....";  // 252
        const std::string shared = R"("asset":{"version":"2.0"},"buffers":[{"byteLength":260}],"bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":104},{"buffer":0,"byteOffset":104,"byteLength":24,"byteStride":8},{"buffer":0,"byteOffset":128,"byteLength":124},{"buffer":0,"byteOffset":252,"byteLength":8}],
            "accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3"},{"bufferView":0,"byteOffset":36,"componentType":5126,"count":3,"type":"VEC3"},{"bufferView":0,"byteOffset":72,"componentType":5126,"count":3,"type":"VEC2"},{"bufferView":0,"byteOffset":96,"componentType":5123,"count":3,"type":"SCALAR"},
            {"bufferView":1,"componentType":5123,"normalized":true,"count":3,"type":"VEC3"},{"bufferView":2,"componentType":5121,"count":3,"type":"VEC4"},{"bufferView":2,"byteOffset":12,"componentType":5126,"count":3,"type":"VEC4"},{"bufferView":2,"byteOffset":60,"componentType":5126,"count":1,"type":"MAT4"}],)";
        glb("two.glb", "{" + shared + R"("scenes":[{"nodes":[0,2]}],"nodes":[{"translation":[0,0,10],"children":[1]},{"mesh":0,"scale":[2,2,2]},{"scale":[-1,1,1],"translation":[0,0,7],"children":[3]},{"mesh":1,"skin":0,"translation":[99,99,99]},{"mesh":0,"translation":[1000,0,0]}],
            "skins":[{"joints":[2],"inverseBindMatrices":7}],"images":[{"bufferView":3}],"textures":[{"source":0}],"materials":[{"name":"\u6728 \"a\"","pbrMetallicRoughness":{"baseColorTexture":{"index":0}}},{"name":"b","alphaMode":"MASK","doubleSided":true,"normalTexture":{"index":0,"scale":0.25},"pbrMetallicRoughness":{"baseColorFactor":[1,0.5,0,0.75],"roughnessFactor":0.5,"metallicRoughnessTexture":{"index":0,"texCoord":1}}}],
            "meshes":[{"primitives":[{"attributes":{"POSITION":0,"NORMAL":1,"TEXCOORD_0":2},"indices":3,"material":0},{"attributes":{"POSITION":0},"mode":1}]},{"primitives":[{"attributes":{"POSITION":4,"JOINTS_0":5,"WEIGHTS_0":6},"indices":3,"material":1}]}]})", bytes);
        glb("packed.glb", "{" + shared + R"("extensionsRequired":["KHR_draco_mesh_compression"]})", bytes);
        glb("bad.glb", "{" + shared + R"("nodes":[{"mesh":0}],"meshes":[{"primitives":[{"attributes":{"POSITION":0},"indices":3}]}],"accessors":[{"bufferView":0,"componentType":5126,"count":300,"type":"VEC3"}]})", bytes);
        glb("fan.glb", "{" + shared + R"("nodes":[{"mesh":0}],"meshes":[{"primitives":[{"attributes":{"POSITION":0},"mode":6}]},{"primitives":[]}]})", bytes);
        // Triangles whose first places on the picture are all 0 0, by mistake or not, and one that is all of one colour.
        const float middle[] = {0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f};
        std::string flat = shared;
        flat.replace(flat.find("\"byteLength\":260"), 16, "\"byteLength\":284");
        flat.insert(flat.find("],\n            \"accessors\""), R"(,{"buffer":0,"byteOffset":260,"byteLength":24})");
        flat.insert(flat.rfind("],"), R"(,{"bufferView":2,"componentType":5121,"count":3,"type":"VEC2"},{"bufferView":4,"componentType":5126,"count":3,"type":"VEC2"})");
        glb("places.glb", "{" + flat + R"("nodes":[{"mesh":0}],"images":[{"bufferView":3}],"textures":[{"source":0},{}],"materials":[{"name":"skin","emissiveFactor":[1,0.5,0],"emissiveTexture":{"index":0},"extensions":{"KHR_materials_emissive_strength":{"emissiveStrength":4}},"occlusionTexture":{"index":0,"strength":0.5},"pbrMetallicRoughness":{"baseColorTexture":{"index":0}}},{"name":"plain"},{"name":"broken","emissiveFactor":[1,1,1],"emissiveTexture":{"index":1}}],
            "meshes":[{"primitives":[{"attributes":{"POSITION":0,"TEXCOORD_0":8,"TEXCOORD_1":2},"material":0},{"attributes":{"POSITION":0,"TEXCOORD_0":9,"TEXCOORD_1":2},"material":0},
            {"attributes":{"POSITION":0,"TEXCOORD_0":8,"TEXCOORD_1":9},"material":0},{"attributes":{"POSITION":0,"TEXCOORD_0":8,"TEXCOORD_1":2},"material":1},{"attributes":{"POSITION":0},"material":2}]}]})", bytes + std::string(reinterpret_cast<const char*>(middle), sizeof(middle)));
        // An arm that turns by a quarter in a second, with a triangle further down, and the bone of another one.
        const float moves[] = {0, 1, 0, 0, 0, 1, 0, 0, 0.70710678f, 0.70710678f};
        const std::size_t moves_at = bytes.size();
        std::string moving = bytes;
        moving.append(reinterpret_cast<const char*>(moves), sizeof(moves));
        std::string more = shared;
        more.replace(more.find("\"byteLength\":260"), 16, "\"byteLength\":" + std::to_string(moving.size()));
        more.insert(more.find("],\n            \"accessors\""), ",{\"buffer\":0,\"byteOffset\":" + std::to_string(moves_at) + ",\"byteLength\":40}");
        more.insert(more.rfind("],"), R"(,{"bufferView":4,"componentType":5126,"count":2,"type":"SCALAR"},{"bufferView":4,"byteOffset":8,"componentType":5126,"count":2,"type":"VEC4"})");
        glb("moves.glb", "{" + more + R"("nodes":[{"name":"arm","translation":[1,0,0],"children":[1]},{"translation":[0,0,3],"mesh":0},{"mesh":0},{"mesh":1,"skin":0}],
            "skins":[{"joints":[0],"inverseBindMatrices":7}],"meshes":[{"primitives":[{"attributes":{"POSITION":0},"indices":3}]},{"primitives":[{"attributes":{"POSITION":0,"JOINTS_0":5,"WEIGHTS_0":6},"indices":3}]}],
            "animations":[{"name":"Swing","channels":[{"sampler":0,"target":{"node":0,"path":"rotation"}}],"samplers":[{"input":8,"output":9}]}]})", moving);
        save("meshes.lua", "local folder = Lens.assets:gsub('/assets$', '') .. '/" + g_folder.filename().string() + "/' local read = require('model-files')\n"
                        "local function all(format, bytes) local out, at = {}, 1 while at <= #bytes do local v v, at = string.unpack(format, bytes, at) out[#out + 1] = ('%g'):format(v + 0.0) end return table.concat(out, ' ') end\n"
                        "local m = assert(read(folder .. 'two.glb', { convert = function(x, y, z) return { -x, y, z } end, flip = true })) local a, b = m.parts[1], m.parts[2]\n"
                        "print('glb a', #m.parts, a.name, a.count, all('<f', a.points)) print('glb a2', all('<f', a.uvs), all('<i4', a.triangles), all('<f', a.normals), #a.image)\n"
                        "print('glb b', b.name, all('<f', b.points)) print('glb b2', all('<i4', b.triangles), all('<f', b.normals), ('%.3f'):format(b.colour[2]), b.linear[2]) print('glb size', table.concat(m.size, ' '))\n"
                        "local l, k = b.look, a.look print('glb look', #l.bumps, l.bumpy, l.surface, l.metal, l.rough, l.alpha, l.see, l.cutoff, l.double, k.bumps, k.metal, k.rough, k.see)\n"
                        "local d = read(folder .. 'two.glb', { convert = function(x, y, z) return { x, z, y } end, uvFromTop = true, real = 'd', most = 3 }) print('glb d', #d.parts, all('<d', d.parts[1].points), all('<d', d.parts[1].uvs), all('<i4', d.parts[1].triangles))\n"
                        "for _, f in ipairs { 'packed.glb', 'bad.glb', 'none.glb', 'x.fbx' } do print('glb no', f, read(folder .. f, { convert = function(x, y, z) return { x, y, z } end })) end\n"
                        "print('glb fan', all('<i4', read(folder .. 'fan.glb', { convert = function(x, y, z) return { x, y, z } end }).parts[1].triangles))\n"
                        "local q = read(folder .. 'places.glb', { convert = function(x, y, z) return { x, y, z } end }).parts print('glb places', #q, all('<f', q[1].uvs), all('<f', q[2].uvs)) local l, k = q[1].look, q[3].look print('glb light', #l.glow, l.light[1], l.light[2], l.light[3], #l.shade, l.shady, k.glow, k.light[1], k.shade, k.shady)\n"
                        "local o = read(folder .. 'shape.obj', { convert = function(x, y, z) return { x, z, y } end, flip = true, uvFromTop = true }) print('glb obj', #o.parts, #o.parts[1].points, all('<i4', o.parts[1].triangles), all('<f', o.parts[1].uvs))\n"
                        "for _, how in ipairs { 'bones', 'objects' } do local m = assert(read(folder .. 'moves.glb', { convert = function(x, y, z) return { -x, y, z } end, flip = true, animate = how }))\n"
                        "  local t = {} for i, p in ipairs(m.parts) do t[i] = (p.node or '-') .. (p.skin and 's' .. p.skin.nodes[1] .. ' ' .. all('<f', p.skin.binds):sub(-9) .. ' ' .. #p.bones or '') .. ' ' .. all('<f', p.points):sub(1, 6) end\n"
                        "  print('moves', how, m.nodes and #m.nodes, #m.animations, m.stiff, table.concat(t, ' | '))\n"
                        "  if how == 'bones' then local now, player = 0 player = require('model-animation')(m, function(i, node, changed) if now > 0 then print('turned', i, m.nodes[i].name, ('%.3f %.3f'):format(node.rotation[3], node.rotation[4]), changed.rotation, changed.scale) error('enough') end end, function() return now end)\n"
                        "    print('plays', player:play('Run'), player:play('Swing'), player.names[1]) now = 1.5 end end\n"
                        "local j = require('json') print('json', j('{\"a\": [1, -2.5e1, null, true], \"b\": {}, \"c\": \"\\\\ud83d\\\\ude00\\\\n\"}').a[2], pcall(j, '[1,]'))");
        save("shapes.lua", "local shapes = require('model-shapes') local pack = string.pack\n"
                           "local function part(list, node) local t = {} for i, p in ipairs(list) do t[i] = pack('<ddd', p[1], p[2], p[3]) end return { count = #list, points = table.concat(t), node = node } end\n"
                           "local box = { { 1, 0.5, 1 } } for x = 0, 2, 2 do for y = 0, 1 do for z = 0, 2, 2 do box[#box + 1] = { x, y, z } end end end\n"
                           "local model = { parts = { part(box) }, size = { 2.0, 1.0, 2.0 }, low = { 0, 0, 0 } }\n"
                           "local function span(list, k) local low, high = math.huge, -math.huge for _, p in ipairs(list) do low, high = math.min(low, p[k]), math.max(high, p[k]) end return high - low end\n"
                           "print('body', shapes.body(), shapes.body('loose'), (select(2, shapes.body({ nil, bounce = 1 }))).bounce, (shapes.body({ 'loose', weight = 20, friction = 0 })))\n"
                           "print('body bad', select(2, shapes.body('bouncy')), select(2, shapes.body({ 'loose', weight = 0 })), select(2, shapes.body({ 'loose', bounce = 2 })), select(2, shapes.body({ 'loose', mass = 1 })))\n"
                           "local hulls, c = shapes.hulls(model, 'd', 0.1), shapes.capsule(model, 2) local h = hulls[1] print('shape', #hulls, #h, span(h, 1), span(h, 2), span(h, 3), c.radius, c.half)\n"
                           "local out = {} for _, p in ipairs(shapes.outline(h)) do out[#out + 1] = ('%g %g'):format(p[1], p[2]) end print('shape seen', #out, table.concat(out, ' '))\n"
                           "local sheet = shapes.hulls({ parts = { part { { 0, 0, 0 }, { 1, 0, 0 }, { 1, 1, 0 }, { 0, 1, 0 } } } }, 'd', 0.1) print('shape sheet', #sheet, #sheet[1], ('%g'):format(span(sheet[1], 3)))\n"
                           "local r = 0.5 ^ 0.5 local nodes = { { translation = { 5, 0, 0 }, rotation = { 0, 0, r, r }, scale = { 2, 2, 2 } }, { parent = 1, translation = { 3, 0, 0 }, rotation = { 0, 0, 0, 1 }, scale = { 1, 1, 1 } } }\n"
                           "local moved = shapes.hulls({ nodes = nodes, parts = { part({ { 0.5, 0, 0 } }, 2) } }, 'd', 0)[1][1] print(('shape moved %.1f %.1f'):format(moved[1], moved[2]))\n"
                           "local many = {} for i = 1, 20 do many[i] = part(box) end print('shape many', #shapes.hulls({ parts = many }, 'd', 0.1))");
        save("outlines.lua", "local lines = require('shape-lines')\n"
                             "local function about(name, l) local far = {} for k = 1, 3 do local high = 0 for i = k, #l, 3 do high = math.max(high, math.abs(l[i])) end far[k] = ('%g'):format(high) end print('outline ' .. name, #l // 6, table.concat(far, ' ')) end\n"
                             "local box, ball, pill, skin, flat, sheet = {}, {}, {}, {}, {}, {} lines.box(box, function(x, y, z) return x + 1, y, z end, 1, 2, 3) about('box', box)\n"
                             "lines.sphere(ball, nil, 2) about('ball', ball) lines.capsule(pill, nil, 1, 2, 3) about('pill', pill)\n"
                             "local corners = { { 0.1, 0.2, 0.3 } } for x = -1, 1, 2 do for y = -1, 1, 2 do for z = -1, 1, 2 do corners[#corners + 1] = { x, y, z } end end end\n"
                             "lines.hull(skin, nil, corners) about('skin', skin) print('outline flat', lines.hull(flat, nil, { { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 }, { 1, 1, 0 } }))\n"
                             "lines.mesh(sheet, nil, { { 0, 0, 0 }, { 1, 0, 0 }, { 1, 1, 0 }, { 0, 1, 0 } }, { 1, 2, 3, 1, 3, 4 }) about('sheet', sheet)\n"
                             // Three colliders of a made-up engine: a zone, one that is destroyed later, and one that moves by itself.
                             "local all, near, moves = { zone = 'zone', still = 'still', loose = 'loose' }, { 'zone', 'still', 'loose' }, 0\n"
                             "local view = require('collision-view') { key = function(o) return o end, of = function(o) return { o } end, near = function() return near end,\n"
                             "  read = function(o) return { { { 0, 0, 0, 1, 1, 1 }, kind = all[o], now = o == 'loose' and function() moves = moves + 1 return { 0, 0, 0, moves, 1, 1 } end or nil } } end }\n"
                             "local steps, t = {}, createTimer() local function count() local n, m = view.count() return n .. ' ' .. m end\n"
                             "steps[1] = function() view.around(5, { still = true, loose = true }) end steps[2] = function() print('view solid', count(), moves > 1) view.around(5) end\n"
                             "steps[3] = function() print('view all', count()) near = { 'zone' } end steps[6] = function() print('view fewer', count()) view.around(nil) print('view none', count(), view.toggle('still')) end\n"
                             "steps[7] = function() print('view one', count(), view.toggle('still')) print('view end', count()) view.toggle('zone') view.remove() print('view removed', count()) t.destroy() end\n"
                             "local n = 0 t.Interval = 200 t.OnTimer = function() n = n + 1 if steps[n] then steps[n]() end end");
        // What the engine hands to Physics.OnSceneContact, laid out here as its structs are, and as much of the engine as the script asks for.
        std::filesystem::copy_file(std::filesystem::path(LIBRARY) / "lib" / "unity-collisions.lua", g_folder / "lib" / "unity-collisions.lua", std::filesystem::copy_options::overwrite_existing);
        static std::uint64_t contacts[64];
        save("contacts.lua", "local at, P = " + std::to_string(reinterpret_cast<std::uintptr_t>(contacts)) + ", targetIs64Bit() and 8 or 4\n"
                             "local bodies, hook, removed = {}, nil, 0 local function body(id, name) local o = { name = name } local c = { gameObject = o, isTrigger = false, GetInstanceID = function() return id end }\n"
                             "  o['GetComponentsInChildren(Type)'] = function() return { c } end bodies[id] = c return o end\n"
                             "local real = Lens Lens = { class = function() return { GetColliderByInstanceID = function(id) return bodies[id] end } end, typeof = function(c) return c end, hook = function(_, name, f) hook = f return { remove = function() removed = removed + 1 end } end }\n"
                             "local collisions = require('unity-collisions')\n"
                             "local floor, crate, other = body(-10, 'floor'), body(20, 'crate'), body(30, 'other')\n"
                             "local function vector(p, x, y, z) writeFloat(p, x) writeFloat(p + 4, y) writeFloat(p + 8, z) end\n"
                             "local function pair(k, one, two, events, points) local p = at + 64 + k * (P == 8 and 40 or 32) writeInteger(p, one) writeInteger(p + 4, two) writePointer(p + 8, at + 256) writeInteger(p + 8 + P, points) writeSmallInteger(p + 12 + P, 0) writeSmallInteger(p + 14 + P, events) vector(p + 16 + P, 0, 3, 4) end\n"
                             "local function step(pairs) writePointer(at + 8, at + 64) writeInteger(at + 8 + P, pairs) hook { args = { nil, at, 1 } } end\n"
                             "vector(at + 256, 1, 2, 3) vector(at + 272, 0, 1, 0)\n"
                             "local function on(who) return { began = function(c) print('touch', who, c.object.name, c.impulse, c.point and c.point.z, c.normal and c.normal.y) end, ended = function(c) print('apart', who, c.object.name) end } end\n"
                             "local a, b = collisions.watch(floor, on('floor')), collisions.watch(crate, on('crate')) print('contacts', a.exact, b.exact)\n"
                             "pair(0, 20, 0x100000000 - 10, 4, 1) pair(1, 30, 40, 4, 1) step(2) pair(0, 20, 0x100000000 - 10, 8, 1) step(1) print('contacts still')\n"
                             "pair(0, 20, 0x100000000 - 10, 16, 0) step(1) a.remove() print('contacts kept', removed) b.remove() b.remove() Lens = real print('contacts removed', removed)");
        host.start("meshes.lua");
        host.start("contacts.lua");
        host.start("outlines.lua");
        check(rt.wait("contacts removed 1") && rt.wait("contacts true true") && rt.wait("contacts kept 0"), "unity-collisions.lua: one hook for all, until the last is gone");
        check(rt.wait("touch crate floor 5.0 3.0 1.0") && rt.wait("touch floor crate 5.0 3.0 -1.0") && rt.wait("apart crate floor") && rt.wait("apart floor crate"), "unity-collisions.lua: both sides are told what the engine reports");
        host.start("shapes.lua");
        check(rt.wait("body still loose") && rt.wait("1 loose") && rt.wait("body can be 'still', 'loose' or 'none', not bouncy") && rt.wait("weight must be a number") && rt.wait("bounce must be a number from 0 to 1, not 2") && rt.wait("body has no mass"), "model-shapes.lua: weight, friction and bounce");
        check(rt.wait("shape many 1"), "model-shapes.lua: one shape for a model of very many parts");
        check(rt.wait("shape 1 8 2.0 1.0 2.0 0.5 0.5") && rt.wait("shape sheet 1 8 0.1") && rt.wait("shape seen 4 0 0 2 0 2 1 0 1"), "model-shapes.lua: a box with a point inside, a sheet that gets thicker, and seen from the front");
        check(rt.wait("outline box 12 2 2 3") && rt.wait("outline ball 72 2 2 2") && rt.wait("outline pill 100 1 1 3") && rt.wait("outline skin 12 1 1 1") && rt.wait("outline flat false") && rt.wait("outline sheet 4 1 1 0"),
              "shape-lines.lua: a box, a ball, a capsule, the skin around points, and no line across a flat side");
        check(rt.wait("view solid 3 2 true") && rt.wait("view all 3 3") && rt.wait("view fewer 1 1") && rt.wait("view none 0 0 true 1") && rt.wait("view one 1 1 false") && rt.wait("view end 0 0") && rt.wait("view removed 0 0"),
              "collision-view.lua: shows what is near, only the kinds asked for, follows changes and takes all away");
        check(rt.wait("shape moved 5.0 7.0"), "model-shapes.lua: parts of objects that move are where they are at first");
        check(rt.wait("glb a 2 \u6728 \"a\" 3 0 0 10 -2 0 10 0 2 10"), "glb.lua: objects in objects; only those of the scene, and no lines");
        check(rt.wait("glb a2 0 1 1 1 0 0.75 0 2 1 0 0 1 0 0 1 0 0 1 8"), "glb.lua: uvs, corners, normals and the picture");
        check(rt.wait("glb b b 0 0 2 1 0 2 0 1 2"), "glb.lua: bones move the points, which may be whole numbers");
        check(rt.wait("glb b2 0 1 2 0 0 1 0 0 1 0 0 1 0.735 0.5") && rt.wait("glb size 3.0 2.0 8.0"), "glb.lua: a mirror image, normals that are missing, a colour");
        check(rt.wait("glb look 8 0.25 nil 0 0.5 0.75 MASK 0.5 true nil 1 1 nil") && rt.wait("b: its metal and roughness map is left out"), "glb.lua: normal maps, metal, transparency and both sides");
        check(rt.wait("glb d 2 0 10 0 2 10 0 0 10 2 0 0 1 0 0 0.25 0 1 2"), "glb.lua: doubles, and other axes");
        check(rt.wait("glb no packed.glb nil this file is compressed with Draco") && rt.wait("glb no bad.glb nil") && rt.wait("glb no none.glb nil cannot open") && rt.wait("glb no x.fbx nil use a GLB"), "glb.lua: files that cannot be read");
        check(rt.wait("glb fan 0 1 2") && rt.wait("glb obj 2 48 0 2 1 0 3 2 0 1 1 1 1 0 0 1"), "model-files.lua: fans, and OBJ files in the same form");
        check(rt.wait("glb places 3 0 1 1 1 0 0.75 0.5 0.5 0.5 0.5 0.5 0.5 0 1 0 1 0 1 0 1 0 1 0 1") && rt.wait("skin: every point has the same place on its pictures (TEXCOORD_0)"), "glb.lua: another list of places if the first is empty, and only then");
        check(rt.wait("glb light 8 4 2.0 0 8 0.5 nil 0 nil 1"), "glb.lua: what shines and dark corners; nothing shines if its picture is missing");
        check(rt.wait("moves bones 1 1 nil 1 0 0 3"), "glb.lua: what moves stays apart, with its bones");
        check(rt.wait("moves objects nil 0 true"), "glb.lua: bones that cannot move, nor what they carry");
        check(rt.wait("plays false true Swing") && rt.wait("turned 1 arm -0.383 0.924 true nil"), "model-animation.lua: half of a turn, in the axes of the game");
        check(rt.wait("json -25.0 false the JSON is wrong at character 4"), "json.lua: values and mistakes");
        // unreal-characters.lua: files of the engine made from the arm, once for each version. The fake engine only keeps the pak.
        for (const char* f : {"unreal-characters.lua", "unreal-iostore.lua", "unreal-paks.lua", "unreal-shows.lua", "unreal-textures.lua", "png.lua"}) std::filesystem::copy_file(std::filesystem::path(LIBRARY) / "lib" / f, g_folder / "lib" / f, std::filesystem::copy_options::overwrite_existing);
        save("characters.lua", R"(
local folder = Lens.assets:gsub('/assets$', '') .. '/)" + g_folder.filename().string() + R"(/'
local version, mounted, played, contained = '4.26', {}, {}, false
local component = { PlayAnimation = function(_, asset, loop) played[#played + 1] = asset .. tostring(loop) end, SetPlayRate = function(_, rate) played[#played + 1] = rate end }
Lens = { class = function(name)
  if name == 'Engine.KismetSystemLibrary' then return { GetGameName = function() return 'Proj' end, GetProjectContentDirectory = function() return contained and folder or folder .. 'none/' end,
    ConvertToAbsolutePath = function(path) return path end, GetEngineVersion = function() return version .. '.2-0+++UE' end, LoadAsset_Blocking = function(path) return path end } end
  if name ~= 'Core.CoreDelegates' then return {} end
  return { MountPak = function(file) mounted[#mounted + 1] = file return true end }
end }
os.getenv = function() return folder:sub(1, -2) end
local paks = require('unreal-paks')
local kinds = {}
paks.make = function(path) kinds[#kinds + 1] = path return { SkeletalMeshComponent = component } end
local characters, read = require('unreal-characters'), require('model-files')
local dots = require('png')(2, 1, function(x) return x * 255, 7, 0 end) print('png', #dots, (string.unpack('>I4', dots, #dots - 15)))
local file = folder .. 'moves.glb'
local model = assert(read(file, characters.options))
for _, v in ipairs { '4.26', '4.27', '5.3', '5.4' } do
  version = v
  local actor, part, player = characters.make(file, model, { 0, 0, 0 }, 1, 0, nil)
  if not actor then print('characters ' .. v, part) break end
  print('characters ' .. v, part == component, player:play('Run'), player:play('Swing', { loop = false, speed = 2 }), played[1]:gsub('^.*/', ''), played[2], kinds[#kinds]:gsub('_%x+/', '_#/'))
  played = {}
  local pak = mounted[#mounted]
  print('characters list ' .. v, table.concat(paks.list(pak), ' '):gsub('_%x+/', '_#/'))
  local f = io.open(pak, 'rb') local all = f:read('a') f:close()
  f = io.open(folder .. 'made' .. v .. '.pak', 'wb') f:write(all) f:close()
  local at, count, good = 1, 0, 0
  local ends = string.unpack('<i8', all, #all - 35)
  local head
  while at <= ends do   -- a header, and then what it describes
    local size = string.unpack('<i8', all, at + 8)
    local data = all:sub(at + 53, at + 52 + size)
    at, count = at + 53 + size, count + 1
    if count % 2 == 1 then head = data
    else
      local five = v == '5.3'
      local total, name = string.unpack('<i4s4', head, five and 29 or 25)
      local q = (five and 33 or 29) + #name
      local names, from = string.unpack('<i4i4', head, q + 8)
      local exports, where = string.unpack('<i4i4', head, q + (five and 32 or 24))
      local size, offset = string.unpack('<i8i8', head, where + (exports - 1) * (five and 96 or 104) + 29)
      local right = #head == total and offset + size == total + #data - 4 and data:sub(-4) == '\xC1\x83\x2A\x9E' and names > 5
      local text = string.unpack('<s4', head, from + 1)
      good = good + (right and text:find('^[%g ]+%z$') and 1 or 0)
    end
  end
  print('characters files ' .. v, count, good)
end
version = '5.3'
package.loaded['unreal-characters'] = nil
local before = #mounted
require('unreal-characters').make(file, model, { 0, 0, 0 }, 1, 0, nil)
print('characters again', #mounted - before, mounted[#mounted] == mounted[before])
local moved = {}
local player = require('model-animation')(model, function(i, node) moved[i] = ('%.3f'):format(node.rotation[4]) end, function() return 0 end)
print('animation at', player:at('Swing', 0.5), moved[1], player:at('Run', 0))
for i = 1, 3 do os.remove(mounted[i]) end
-- With global.utoc in the game: 5.4 gets containers. Everything in them is found by numbers, so follow those.
contained = true
version = '5.3'
print('containers other', select(2, characters.make(file, model, { 0, 0, 0 }, 1, 0, nil)))
version = '5.4'
local actor = characters.make(file, model, { 0, 0, 0 }, 1, 0, nil)
local base = mounted[#mounted]:gsub('%.pak$', '')
local function whole(name) local f = io.open(name, 'rb') local all = f:read('a') f:close() return all end
local toc, data = whole(base .. '.utoc'), whole(base .. '.ucas')
local magic, kind, size, count, blocks = string.unpack('<c16I4I4I4I4', toc)
local at, good, names = 145 + count * 22, 0, {}
for i = 0, count - 1 do
  local id, _, last = string.unpack('<i8I3B', toc, 145 + i * 12)
  local from, long = string.unpack('>I5I5', toc, 145 + count * 12 + i * 10)
  local start, packed = string.unpack('<I5I3', toc, at + from // 65536 * 12)
  local chunk = data:sub(start + 1, start + long)
  if last == 6 then good = good + (string.unpack('<I4', chunk) == 0x496f436e and select(5, string.unpack('<I4I4i8i4', chunk)) == 21 and string.unpack('<i4', chunk, 17) == count - 1 and 1 or 0)
  else
    local _, head = string.unpack('<I4I4', chunk)
    local exports, order = string.unpack('<i4i4', chunk, 33)
    local total = 0
    for e = exports, order - 72, 72 do total = total + string.unpack('<i8', chunk, e + 9) end
    local text = chunk:match('/Game/LudoLens/moves_%x+/%a+%d*', 1)
    good = good + (head + total + 4 == #chunk and long == #chunk and chunk:sub(-4) == '\xC1\x83\x2A\x9E' and text and 1 or 0)
  end
end
print('containers files', magic, kind, size, count, good, actor ~= nil, #whole(base .. '.pak'), #toc == at - 1 + blocks * 12 + count * 33)
for _, kind in ipairs { '.pak', '.utoc', '.ucas' } do os.remove(base .. kind) end)");
        std::filesystem::create_directories(g_folder / "Paks");
        std::ofstream(g_folder / "Paks" / "global.utoc") << "x";
        host.start("characters.lua");
        for (const char* v : {"4.26", "4.27", "5.3"}) {
            const std::string of = v;
            check(rt.wait("png 77 2399449823"), "png.lua: a picture that other programs can read");
        check(rt.wait(("characters " + of + " true false true Animation1.Animation1false").c_str()), ("unreal-characters.lua: makes and plays a character for " + of).c_str());
            check(rt.wait(("characters list " + of + " /Game/LudoLens/moves_#/Animation1.Animation1 /Game/LudoLens/moves_#/Mesh.Mesh /Game/LudoLens/moves_#/Skeleton.Skeleton").c_str()), ("unreal-characters.lua: what is in the pak for " + of).c_str());
            check(rt.wait(("characters files " + of + " 6 3").c_str()), ("unreal-characters.lua: the sizes in the files for " + of).c_str());
            std::ifstream in(g_folder / ("made" + of + ".pak"), std::ios::binary);
            const std::string pak{std::istreambuf_iterator<char>(in), {}};
            in.close();
            bool same = false;
            if (pak.size() > 44) {   // the engine refuses a pak whose list has another checksum
                std::int64_t from = 0, size = 0;
                std::memcpy(&from, pak.data() + pak.size() - 36, 8);
                std::memcpy(&size, pak.data() + pak.size() - 28, 8);
                std::string hash(20, '\0');
                if (from > 0 && size > 0 && from + size + 44 == static_cast<std::int64_t>(pak.size()))
                    BCryptHash(BCRYPT_SHA1_ALG_HANDLE, nullptr, 0, reinterpret_cast<PUCHAR>(const_cast<char*>(pak.data() + from)), static_cast<ULONG>(size), reinterpret_cast<PUCHAR>(hash.data()), 20);
                same = hash == pak.substr(pak.size() - 20);
            }
            check(same, ("unreal-characters.lua: the checksum of the pak for " + of).c_str());
        }
        check(rt.wait("characters 5.4 characters can only move in games made with Unreal 4.26, 4.27 and 5.3, or with 5.4 and .utoc files; this is 5.4 with paks"), "unreal-characters.lua: another version of the engine");
        check(rt.wait("characters again 1 true"), "unreal-characters.lua: uses the pak that is there");
        check(rt.wait("containers other characters can only move in games made with Unreal 4.26, 4.27 and 5.3, or with 5.4 and .utoc files; this is 5.3 with .utoc files"), "unreal-characters.lua: containers of another version");
        check(rt.wait("containers files -==--==--==--==- 6 144 4 4 true 75 true"), "unreal-iostore.lua: what is in the containers, and the sizes");
        std::filesystem::remove_all(g_folder / "Paks");
        check(rt.wait("animation at true 0.924 false"), "model-animation.lua: one moment of an animation");
        for (const char* f : {"lib/unreal-characters.lua", "lib/unreal-iostore.lua", "lib/unreal-paks.lua", "lib/unreal-shows.lua", "lib/unreal-textures.lua", "lib/png.lua", "characters.lua", "made4.26.pak", "made4.27.pak", "made5.3.pak"}) std::filesystem::remove(g_folder / f);
        for (const char* f : {"shape.obj", "shape.mtl", "lib/obj.lua", "lib/glb.lua", "lib/json.lua", "lib/model-files.lua", "lib/model-animation.lua", "lib/model-shapes.lua", "lib/shape-lines.lua", "lib/collision-view.lua", "outlines.lua", "moves.glb", "places.glb", "two.glb", "packed.glb", "bad.glb", "fan.glb", "meshes.lua", "shapes.lua"}) std::filesystem::remove(g_folder / f);
        // unity-bundles.lua with a Unity that has only what the script asks for. `later`: without the functions that load at once.
        for (const char* f : {"unity-bundles.lua", "unity-textures.lua"}) std::filesystem::copy_file(std::filesystem::path(LIBRARY) / "lib" / f, g_folder / "lib" / f, std::filesystem::copy_options::overwrite_existing);
        const std::string bundle_head("UnityFS\0\0\0\0\x08" "5.x.x\0" "2021.3.18f1\0", 30);
        save("good.bundle", bundle_head);
        save("newer.bundle", bundle_head);
        save("other.bundle", "PK something else");
        save("bundles.lua", R"(
local folder = Lens.assets:gsub('/assets$', '') .. '/)" + g_folder.filename().string() + R"(/'
for _, later in ipairs { false, true } do
  local how = later and 'later' or 'now'
  local unloaded = 0
  local things = { ['assets/a/totem.prefab'] = { name = 'Totem' }, ['assets/a/ball.fbx'] = { name = 'Ball' }, ['assets/a/ball.prefab'] = { name = 'Ball', best = true } }
  local all = { [0] = { name = 'Totem' }, { name = 'Ball', best = true } }
  local function missing(t, k) error('it has no member ' .. k, 0) end
  local handle = setmetatable({ isStreamedSceneAssetBundle = false, ['Unload(Boolean)'] = function(_, everything) unloaded = unloaded + (everything and 1 or 100) end }, { __index = missing })
  local AssetBundle = setmetatable({}, { __index = missing })
  local function open(file) if not file:find('newer') then return handle end end
  if later then
    AssetBundle['LoadFromFileAsync(String)'] = function(file) return { assetBundle = open(file) } end
    handle['LoadAllAssetsAsync(Type)'] = function() return { allAssets = all } end
    handle['LoadAssetAsync(String,Type)'] = function(_, name) return { asset = nil } end
  else
    AssetBundle['LoadFromFile(String)'] = open
    handle['LoadAllAssets(Type)'] = function() return all end
    handle['LoadAsset(String,Type)'] = function(_, name) return things[name] end
    handle.GetAllAssetNames = function() return { [0] = 'assets/a/totem.prefab', 'assets/a/ball.fbx', 'assets/a/ball.prefab', 'assets/a/skin.png' } end
  end
  Lens = { typeof = function(c) return c end, class = function(name)
    if name == 'UnityEngine.AssetBundle' then return AssetBundle end
    if name == 'UnityEngine.Application' then return { unityVersion = '2019.4.24f1' } end
    return {}
  end }
  package.loaded['unity-bundles'] = nil
  local bundles = require('unity-bundles')
  print('bundle none', how, bundles.open(folder .. 'none.bundle'))
  print('bundle other', how, bundles.open(folder .. 'other.bundle'))
  print('bundle newer', how, bundles.open(folder .. 'newer.bundle'))
  local b = assert(bundles.open(folder .. 'good.bundle'))
  print('bundle names', how, b:describe(), bundles.open(folder .. 'good.bundle') == b)
  print('bundle load', how, b:load().name, b:load('Ball' == b:names()[1] and 'Ball' or 'ball').best, b:load('Nothing'))
  bundles.close() bundles.close()
  print('bundle closed', how, unloaded)
end)");
        host.start("bundles.lua");
        for (const std::string how : {"now", "later"}) {
            check(rt.wait("bundle none " + how + " nil there is no file") && rt.wait("bundle other " + how + " nil other.bundle is not an AssetBundle"), ("unity-bundles.lua: files that are none, " + how).c_str());
            check(rt.wait("bundle newer " + how + " nil Unity cannot open newer.bundle. It was made with Unity 2021.3.18f1, and the game has 2019.4.24f1"), ("unity-bundles.lua: says which versions, " + how).c_str());
            check(rt.wait("bundle load " + how + " Ball true nil"), ("unity-bundles.lua: finds objects, prefabs first, " + how).c_str());
            check(rt.wait("bundle closed " + how + " 1"), ("unity-bundles.lua: closed once, " + how).c_str());
        }
        check(rt.wait("bundle names now ball, totem true") && rt.wait("bundle names later Ball, Totem true"), "unity-bundles.lua: lists objects only, and opens a file once");
        for (const char* f : {"lib/unity-bundles.lua", "lib/unity-textures.lua", "good.bundle", "newer.bundle", "other.bundle", "bundles.lua"}) std::filesystem::remove(g_folder / f);
        // unreal-paks.lua: the lists of files at the end of paks, of an old kind and of the one since 4.25.
        {
            const auto raw = [](auto v) { return std::string(reinterpret_cast<const char*>(&v), sizeof(v)); };
            const auto text = [&](const std::string& s) { return raw(static_cast<std::int32_t>(s.size() + 1)) + s + '\0'; };
            const auto pak = [&](std::int32_t version, bool encrypted, const std::string& before, const std::string& index) {
                return before + index + (version >= 7 ? std::string(16, '\0') : "") + (version >= 4 ? std::string(1, encrypted ? '\1' : '\0') : "") + raw(0x5A6F12E1) + raw(version) + raw(static_cast<std::int64_t>(before.size())) +
                       raw(static_cast<std::int64_t>(index.size())) + std::string(20, '\0') + (version >= 8 ? std::string(160, '\0') : "");
            };
            const auto entry = [&](bool packed) {
                return std::string(24, '\0') + raw(static_cast<std::int32_t>(packed)) + std::string(20, '\0') + (packed ? raw(std::int32_t{2}) + std::string(32, '\0') : "") + std::string(5, '\0');
            };
            const std::string wide = raw(std::int32_t{-15}) + std::string("A\0/\0\x2D\x4E.\0u\0a\0s\0s\0e\0t\0\0\0", 22);
            const std::string name = raw(std::int32_t{-11}) + wide.substr(4);
            save("old.pak", pak(3, false, "", text("../../../Proj/Content/") + raw(std::int32_t{4}) + text("My/Robot.uasset") + entry(true) + text("My/Robot.uexp") + entry(false) + name + entry(false) + text("B.uasset") + entry(false)));
            const std::string folders = raw(std::int32_t{2}) + text("Engine/Content/") + raw(std::int32_t{1}) + text("E.uasset") + raw(std::int32_t{0}) + text("/Proj/Content/My/") + raw(std::int32_t{2}) + text("Robot.uasset") + raw(std::int32_t{0}) +
                                        text("Robot.uexp") + raw(std::int32_t{0});
            const std::string index = text("../../../") + raw(std::int32_t{3}) + std::string(8, '\0') + raw(std::int32_t{1}) + std::string(36, '\0') + raw(std::int32_t{1}) + raw(std::int64_t{0}) + raw(static_cast<std::int64_t>(folders.size())) + std::string(20, '\0');
            save("new.pak", pak(11, false, folders, index));
            save("locked.pak", pak(11, true, folders, index));
            save("cut.pak", pak(3, false, "", text("../../../Proj/Content/") + raw(std::int32_t{9})));
            save("other.pak", std::string(500, 'x'));
        }
        std::filesystem::copy_file(std::filesystem::path(LIBRARY) / "lib" / "unreal-paks.lua", g_folder / "lib" / "unreal-paks.lua", std::filesystem::copy_options::overwrite_existing);
        save("paks.lua", R"(
local folder = Lens.assets:gsub('/assets$', '') .. '/)" + g_folder.filename().string() + R"(/'
Lens = { class = function(name)
  if name == 'Engine.KismetSystemLibrary' then return { GetGameName = function() return project end } end
  if name ~= 'Core.CoreDelegates' then return {} end
  return { MountPak = function(file, order) if file:find('other') then error('lib/x.lua:9: not a pak', 0) end return order == 1000 and not file:find('cut') end }
end }
local paks = require('unreal-paks')
for _, name in ipairs { 'old', 'new', 'locked', 'cut', 'other', 'none' } do
  local list, why = paks.list(folder .. name .. '.pak')
  print('pak ' .. name, list and table.concat(list, ' ') or why:gsub('file .*', 'file'):gsub('files: .*', 'files'))
end
project = 'proj' print('pak same', #paks.list(folder .. 'old.pak'))
project = 'Game' print('pak project', select(2, paks.list(folder .. 'old.pak')))
print('pak open', paks.open('a/old.pak'), select(2, paks.open('a/cut.pak')), select(2, paks.open('a/other.pak'))))");
        host.start("paks.lua");
        check(rt.wait("pak old /Game/A/\xE4\xB8\xAD.\xE4\xB8\xAD /Game/B.B /Game/My/Robot.Robot"), "unreal-paks.lua: lists an old pak");
        check(rt.wait("pak new /Engine/E.E /Game/My/Robot.Robot"), "unreal-paks.lua: lists a new pak");
        check(rt.wait("pak locked its list of files is encrypted") && rt.wait("pak cut cannot read its list of files") && rt.wait("pak other this is not a pak") && rt.wait("pak none there is no file"), "unreal-paks.lua: says why it cannot");
        check(rt.wait("pak same 3") && rt.wait("pak project it was made in a project named Proj, but this game only looks into Game"), "unreal-paks.lua: the name of the project");
        check(rt.wait("pak open true cannot open cut.pak: the engine refused it; there is no .utoc file beside it, which many games since Unreal 5 need; there is no .ucas file beside it, which many games since Unreal 5 need cannot open other.pak: not a pak"), "unreal-paks.lua: opening");
        for (const char* f : {"lib/unreal-paks.lua", "old.pak", "new.pak", "locked.pak", "cut.pak", "other.pak", "paks.lua"}) std::filesystem::remove(g_folder / f);
        save("syntax.lua", "local a = 1\nlocal b = = 2\n");
        save("throws.lua", "\nlocal function inner() error('oops') end\nlocal function outer() inner() end\nouter()\n");
        save("late.lua", "createTimer(1, function() missing() end)");
        std::filesystem::create_directories(g_folder / "lib");
        save("lib/helper.lua", "return {v = 42}");
        save("uses.lua", "print('module', require('helper').v) require('nothing')");
        for (const char* f : {"syntax.lua", "throws.lua", "late.lua", "uses.lua"}) host.start(f);
        check(reaches(host, "syntax.lua", S::Failed) && info(host, "syntax.lua").error.starts_with("syntax.lua:2:"), "lua: syntax error with its line");
        check(reaches(host, "throws.lua", S::Failed), "lua: error at the start");
        std::printf("     %s\n", info(host, "throws.lua").error.c_str());
        check(info(host, "throws.lua").error.starts_with("throws.lua:2: oops\n") && info(host, "throws.lua").error.find("outer (throws.lua:3)") != std::string::npos, "lua: stack names the functions");
        check(rt.wait("late.lua:1: attempt to call a nil value (global 'missing')") && reaches(host, "late.lua", S::Running), "lua: an error in a timer is reported and the script goes on");
        check(rt.wait("module 42") && rt.wait("module 'nothing' not found"), "lua: require");
        save("r.lua", "Lens.hook(Lens.class('Game.Player'), 'Hit', {enter = function(c) c.args[1] = 1 end, leave = function(c) c.result = c.result + 1000 end}) print('one')");
        host.start("r.lua");
        check(rt.wait("one") && reaches(host, "r.lua", S::Running) && info(host, "r.lua").hooks == 1, "lua: hooked");
        rt.player = 100;
        check(on_main([&] { return rt.hit(&rt.player, 40); }) == 1099, "lua: argument and result changed");
        save("r.lua", "Lens.hook(Lens.class('Game.Player'), 'Hit', function(c) c.args[1] = 2 c.self:Hit(0) end) print('version two')");
        check(rt.wait("version two"), "lua: reloaded when saved");
        rt.player = 100;
        check(on_main([&] { return rt.hit(&rt.player, 40); }) == 98, "lua: old hook gone, new one works and may call its own method");
        save("r.lua", "this is not lua");
        check(rt.wait("r.lua:1: syntax error") && info(host, "r.lua").state == S::Running, "lua: a broken version leaves the old one running");
        save("r.lua", "local h = Lens.hook(Lens.class('Game.Player'), 'Hit', print) h.remove() h:remove() print('third')");
        check(rt.wait("third") && !rt.observer.load(), "lua: remove()");
        rt.events = true;  // before the script is loaded
        save("e.lua", "local p = Lens.instances(Lens.class('Game.Player'))[1] print('mistakes', select(2, pcall(Lens.on, p, 'nope', print)), select(2, pcall(Lens.on, p, 'health')))\n"
                      "first = Lens.on(p, 'health', function(...) print('event', select('#', ...), ...) end) print('listens')");
        host.start("e.lua");
        check(rt.wait("listens") && reaches(host, "e.lua", S::Running) && rt.wait("mistakes") && rt.logged("no event nope") && rt.logged("the name of an event") && info(host, "e.lua").hooks == 1, "lua: listens to an event, and mistakes are explained");
        on_main([&] { return rt.hit(&rt.player, 7); });
        check(rt.wait("event 1 7"), "lua: the handler gets the arguments");
        host.stop("e.lua");
        check(reaches(host, "e.lua", S::Stopped) && !rt.observer.load(), "lua: the listener ends with the script");
        save("e.lua", "local h = Lens.on(Lens.instances(Lens.class('Game.Player'))[1], 'health', print) h.remove() h.remove() print('no longer')");
        host.start("e.lua");
        check(rt.wait("no longer") && !rt.observer.load(), "lua: remove() of a listener");
        host.stop("e.lua");
        reaches(host, "e.lua", S::Stopped);
        rt.events = false;
        save("o.lua", "local P = Lens.class('Game.Player') for i = 1, 2000 do Lens.instances(P) end for i = 1, 5 do Lens.instances(P)[1].health = i end print('objects done')");
        for (const char* f : {"a.lua", "r.lua", "uses.lua", "late.lua"}) { host.stop(f); reaches(host, f, S::Stopped); }
        host.start("o.lua");
        check(rt.wait("objects done"), "lua: many objects");
        for (int i = 0; i < 2000 && FakeRef::alive > 0; ++i) Sleep(10);
        check(FakeRef::alive == 0, "lua: unused objects are released while it runs");
    }
    if (all || group == "lua-threads") {
        // Hooks on four threads, while the main thread runs the same script and calls the same method.
        save("t.lua", "local P = Lens.class('Game.Player') local n = 0\nlocal h = Lens.hook(P, 'Hit', {enter = function(c) n = n + 1 c.tag = {c.args[1]} end, leave = function(c) assert(c.tag[1] == c.args[1]) c.result = c.args[1] * 2 end})\n"
             "local p = Lens.instances(P)[1] local t = createTimer() t.Interval = 1 t.OnTimer = function() for i = 1, 50 do assert(p:Hit(i) == i * 2) local s = {} for k = 1, 20 do s[k] = tostring(k) end end end\nprint('threads ready')");
        host.start("t.lua");
        check(rt.wait("threads ready"), "lua threads: hooked");
        std::atomic<int> bad{0}, made{0};
        std::vector<std::thread> pool;
        for (int k = 0; k < 4; ++k) pool.emplace_back([&, k] {
            int mine = 0;
            for (int i = 0; i < 3000; ++i, ++made) bad += rt.hit(&mine, i % 100 + k) != (i % 100 + k) * 2;
        });
        for (auto& t : pool) t.join();
        check(made == 12000 && !bad, "lua threads: every call is handled with its own data");
        check(!rt.logged("assertion failed") && !rt.logged("t.lua:"), "lua threads: no errors");
        save("s.lua", "Lens.hook(Lens.class('Game.Player'), 'Hit', function(c) c.args[1] = synchronize(function(v) assert(inMainThread()) return v + 1 end, c.args[1]) end) print('sync ready')");
        host.stop("t.lua"); reaches(host, "t.lua", S::Stopped);
        host.start("s.lua");
        rt.wait("sync ready");
        std::thread([&] { int mine = 10; check(rt.hit(&mine, 4) == 5, "lua threads: synchronize from a hook on another thread"); }).join();
        std::atomic<bool> stop{false};
        std::thread t([&] { int mine = 0; while (!stop) rt.hit(&mine, 0); });
        for (int i = 0; i < 10; ++i) {
            host.stop("s.lua"); reaches(host, "s.lua", S::Stopped);
            host.start("s.lua"); reaches(host, "s.lua", S::Running);
        }
        check(host.shutdown(), "lua threads: shut down while calls keep coming");
        stop = true;
        t.join();
    }
    if (all || group == "lua-hang") {
        const char* loops[] = {"while true do end", "while true do pcall(function() while true do end end) end",
                               "while true do coroutine.resume(coroutine.create(function() while true do end end)) end", "sleep(1e9)",
                               "createTimer(1, function() while true do xpcall(function() while true do end end, function() while true do end end) end end)"};
        for (int i = 0; i < 5; ++i) {
            const std::string file = "h" + std::to_string(i) + ".lua", mark = "looping " + std::to_string(i);
            save(file.c_str(), "print('" + mark + "') " + loops[i]);
            host.start(file);
            rt.wait(mark);
            Sleep(30);
            host.stop(file);
            check(reaches(host, file.c_str(), S::Stopped) && on_main([] { return 7; }) == 7, ("lua: stopped from outside: " + std::string(loops[i])).c_str());
        }
    }
    if (all || group == "lua-memory") {
        char address[32];
        std::snprintf(address, sizeof(address), "%llX", static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(g_bytes)));
        char exe[32];
        std::snprintf(exe, sizeof(exe), "%llX", static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(g_bytes) - reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr))));
        // A module with a minus in its name, like Mono's.
        const auto dashed = std::filesystem::temp_directory_path() / ("lens-" + std::to_string(GetCurrentProcessId()) + ".0-x.dll");
        wchar_t system[MAX_PATH];
        GetSystemDirectoryW(system, MAX_PATH);
        std::error_code copied;
        std::filesystem::copy_file(std::filesystem::path(system) / "version.dll", dashed, copied);
        const HMODULE module = LoadLibraryW(dashed.c_str());
        const std::string dll = dashed.filename().string();
        save("dash.lua", "local b = getAddress('" + dll + "') print('dash', getAddress('" + dll + "+10-8') == b + 8, getAddress('" + dll.substr(0, dll.size() - 4) + ".VerQueryValueW-1') > b, getAddressSafe('" + dll + "x'))");
        host.start("dash.lua");
        check(module && rt.wait("dash true true nil"), "lua memory: a module with a minus in its name");
        if (module) FreeLibrary(module);
        std::filesystem::remove(dashed, copied);
        save("m.lua", "local began = getTickCount() local function took(what) print('took', what, getTickCount() - began) began = getTickCount() end\n"
             "local a = getAddress('" + std::string(address) + "')\nprint('read', readInteger(a) == 0x11223344, readInteger(a + 4), readInteger(a + 4, true), readBytes(a, 2), #readBytes(a, 4, true), readByte('" + address + "+1'))\n"
             "print('expr', getAddress('script_test.exe+" + exe + "') == a, getAddress('kernel32.Sleep') == getAddress('Sleep'), getAddressSafe('no such thing'), pcall(getAddress, 'nope!'))\n"
             "print('bad', readInteger(8), readString(8), writeInteger(8, 1), readInteger('[8]+4'))\n"
             "writeFloat(a + 8, 1.5) print('float', readFloat(a + 8), writePointer(a + 8, a), getAddress('[" + address + "+8]+4') == a + 4)\n"
             "registerSymbol('mine', a) print('symbol', readInteger('mine') == 0x11223344) unregisterSymbol('mine') print('gone', getAddressSafe('mine'))\n"
             "writeString(a + 8, 'h\\u{4e2d}\\0', true) print('wide', readString(a + 8, 10, true)) writeBytes(a + 8, 0x68, 0x69, 0) print('text', readString(a + 8, 10), #readString(a + 8, 1))\n"
             "local s = AOBScan('44 33 22 11 FB ?? F* FF', '+W-X') local found = false for i = 0, s.Count - 1 do found = found or tonumber(s[i], 16) == a end print('scan', found, s.Count) took('data')\n"
             "local one = AOBScanModuleUnique('script_test.exe', '44 33 22 11 FB FF') took('module') local none = AOBScan('44 33 22 11 FB FF 01 02 03 04 05 99 98') took('everything')\n"
             "print('unique', one == a, none, targetIs64Bit())\n"
             "print('modules', #enumModules() > 3, getModuleSize('script_test.exe') > 1000, VK_F1, VK_A, isKeyPressed(VK_F24))\nprint('memory done')");
        host.start("m.lua");  // the first scan of everything has Windows read all DLLs from the disk: 20 s have been seen
        check(rt.wait("memory done", 120), "lua memory: runs to the end");
        check(rt.logged("read true 4294967291 -5 68 4 51"), "lua memory: reading");
        check(rt.logged("expr true true nil false m.lua") || rt.logged("expr true true nil false"), "lua memory: address expressions");
        check(rt.logged("bad nil nil false nil"), "lua memory: bad addresses are harmless");
        check(rt.logged("float 1.5 true true") && rt.logged("symbol true") && rt.logged("gone nil"), "lua memory: writing, pointers and symbols");
        check(rt.logged("wide h\xE4\xB8\xAD") && rt.logged("text hi 1"), "lua memory: strings");
        check(rt.logged("scan true 1") && rt.logged(sizeof(void*) == 8 ? "unique true nil true" : "unique true nil false"), "lua memory: scanning");
        check(rt.logged("modules true true 112 65 false"), "lua memory: modules and keys");
        std::lock_guard lock(rt.mutex);
        for (const auto& l : rt.lines) if (g_failures || l.find("took") != l.npos) std::printf("     | %s\n", l.c_str());
    }
    if (all || group == "console") {
        host.evaluate("1 + 1, 'two'");
        check(rt.wait("> 1 + 1, 'two'") && rt.wait("[console] 2 two"), "console: an expression shows its value");
        host.evaluate("x = Lens.instances(Lens.class('Game.Player'))[2]");
        host.evaluate("x.health");
        check(rt.wait("[console] 50"), "console: variables stay");
        host.evaluate("x..");
        check(rt.wait("[console] console:1:"), "console: a mistake is explained");
        host.evaluate("while true do end");
        rt.wait("> while true");
        Sleep(50);
        host.reset_console();
        host.evaluate("'fresh ' .. tostring(x)");
        check(rt.wait("[console] fresh nil"), "console: reset ends a loop and forgets");
    }
    if (all || group == "input") {
        {   // The game must not minimise itself when it is only a panel of ours that took the keyboard.
            const HWND game = main_thread::game_window();
            const auto minimise = [&] {
                std::atomic<int> gone{-1};
                main_thread::post([&] { ShowWindow(game, SW_MINIMIZE); const int is = IsIconic(game); ShowWindow(game, SW_RESTORE); ShowWindow(game, SW_HIDE); gone = is; });
                for (int i = 0; i < 500 && gone < 0; ++i) Sleep(10);
                return gone.load();
            };
            check(minimise() == 1, "input: the game can minimise itself");
            const HWND panel = CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", L"", WS_POPUP | WS_VISIBLE, 0, 0, 20, 20, nullptr, nullptr, nullptr, nullptr);
            const DWORD here = GetCurrentThreadId(), other = GetWindowThreadProcessId(GetForegroundWindow(), nullptr);
            const bool joined = other && other != here && AttachThreadInput(here, other, TRUE);  // else Windows may refuse
            SetForegroundWindow(panel);
            if (joined) AttachThreadInput(here, other, FALSE);
            const auto in_front = [&] { MSG msg; while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg); return GetForegroundWindow() == panel; };
            for (int i = 0; i < 50 && !in_front(); ++i) Sleep(10);
            // Windows does not let every program come to the front, so there may be nothing to see here.
            if (in_front()) check(minimise() == 0, "input: but not because of a panel");
            else std::printf("     not checked: the window of the test could not come to the front\n");
            DestroyWindow(panel);
        }
        const auto post = [](std::initializer_list<UINT> messages, WPARAM key) {
            for (const UINT m : messages) PostMessageW(main_thread::game_window(), m, key, 0);
            Sleep(60);
            return std::make_pair(g_downs.exchange(0), g_ups.exchange(0));
        };
        using Heard = std::pair<int, int>;
        check(post({WM_LBUTTONDOWN, WM_LBUTTONUP, WM_MOUSEWHEEL}, 0) == Heard{2, 1}, "input: the game hears of the mouse");
        post({WM_KEYDOWN}, 'W');
        main_thread::free_cursor(true);
        check(post({}, 0) == Heard{0, 1}, "input: what is held is let go of when the user takes the keys");
        check(post({WM_KEYDOWN, WM_KEYUP, WM_CHAR}, 'Q') == Heard{0, 0} && post({WM_SYSKEYDOWN, WM_SYSKEYUP}, VK_MENU) == Heard{0, 0}, "input: no keys while the user has them");
        check(post({WM_LBUTTONDOWN, WM_LBUTTONUP, WM_MOUSEWHEEL}, 0) == Heard{0, 0}, "input: no clicks and no wheel either");
        check(post({WM_KEYDOWN, WM_KEYDOWN, WM_KEYUP}, 'W') == Heard{0, 0}, "input: and it goes on unheard");
        post({WM_KEYDOWN}, 'R');
        main_thread::free_cursor(false);
        check(post({WM_KEYUP}, 'R') == Heard{0, 0} && post({WM_KEYDOWN, WM_KEYUP}, 'R') == Heard{1, 1}, "input: then the game has them again, without stray releases");
        {
            // The state of keys belongs to a thread, so nothing is pressed for anyone else.
            mouse::install();
            const auto state = [] {
                std::pair<bool, bool> down;
                std::thread([&] {
                    BYTE keys[256]{};
                    keys['Q'] = 0x80, keys[VK_CAPITAL] = 1;
                    SetKeyboardState(keys);
                    const bool key = GetKeyState('Q') < 0;
                    BYTE all[256]{};
                    GetKeyboardState(all);
                    down = {key, (all['Q'] & 0x80) != 0};
                }).join();
                return down;
            };
            check(state() == std::pair{true, true}, "input: the game can ask for the state of keys");
            mouse::set_free(true, false);
            check(state() == std::pair{false, false}, "input: none is down while the user has them");
            POINT before{}, after{}, told{}, others{};
            GetCursorPos(&before);  // this thread is the overlay's
            std::thread([&] { SetCursorPos(-4321, 1234), GetCursorPos(&told); }).join();
            GetCursorPos(&after);
            std::thread([&] { mouse::position(others); }).join();
            check(told.x == -4321 && told.y == 1234, "input: the game believes that it moves the cursor");
            check(after.x != -4321 && others.x == after.x && others.y == after.y, "input: but it does not, and we know better");
            mouse::set_free(false, false);
            check(state() == std::pair{true, true}, "input: and then they are again");
            mouse::uninstall();
        }
        {
            const std::string file = "input.lua", title = "input: ";
            const auto ok = [&](bool good, const char* what) { check(good, (title + what).c_str()); };
            ok(post({WM_KEYDOWN, WM_KEYUP}, 'Q') == Heard{1, 1}, "the game hears of keys");
            post({WM_KEYDOWN}, 'E');
            const Heard rights = post({WM_RBUTTONDOWN, WM_RBUTTONUP}, 0);
            const WPARAM up = MAKEWPARAM(0, WHEEL_DELTA), down = MAKEWPARAM(0, -WHEEL_DELTA);
            save(file.c_str(), "k = Lens.onKey('q', function() end, { block = true })\nLens.onKey('E', function() end, { block = true })\nLens.onKey(VK_F5, function() end)\n"
                                     "local c = Lens.onClick(function() end, { block = true })\nc.remove() c.remove()\n"
                                     "Lens.onClick(function() end, { button = 'right', mode = 'click', block = true })\nh = createHotkeyEx(nil, nil, VK_CONTROL, VK_F6) h.setKeys(VK_CONTROL, VK_F7) createHotkey(print, VK_F8).destroy()\nLens.onKey('G', print, { mode = 'game', block = true })\nLens.onKey('wheeldown', function() print('step') end, { block = true })\n"
                                     "print('mode', select(2, pcall(Lens.onKey, 'F', print, { mode = 'x' })))\n"
                                     "print('nothing', Lens.pick(), select(2, pcall(Lens.onKey, 'Nope', print)), select(2, pcall(Lens.onClick, print, { button = 'x' })))");
            host.start(file);
            ok(reaches(host, file.c_str(), S::Running), "runs");
            const std::vector<script::Input> inputs{{"Q"}, {"E"}, {"F5"}, {tr("right click", "右键"), script::Input::When::Click}, {"Ctrl+F7"}, {"G", script::Input::When::Game}, {tr("wheel down", "滚轮向下")}};
            for (int i = 0; i < 100 && info(host, file.c_str()).inputs != inputs; ++i) Sleep(20);
            ok(info(host, file.c_str()).inputs == inputs, "it is known what a script waits for and when, without what was removed");
            ok(rt.wait("the mode is 'click' or 'game'"), "there is no other mode");
            ok(rights == Heard{1, 1} && post({WM_RBUTTONDOWN, WM_RBUTTONUP}, 0) == rights, "what is only for click mode is never kept from the game");
            ok(post({WM_KEYDOWN, WM_KEYUP}, 'G') == Heard{0, 0}, "what is only for play can be");
            ok(rt.wait("nothing nil ") && rt.wait("Unknown key: Nope") && rt.wait("one of left, right and middle"), "nothing to pick, and mistakes are explained");
            ok(post({WM_KEYUP}, 'E') == Heard{0, 1}, "the release of a key that was down before gets through");
            ok(post({WM_KEYDOWN, WM_KEYDOWN, WM_KEYUP}, 'Q') == Heard{0, 0}, "a blocked key is kept from the game");
            ok(post({WM_KEYDOWN, WM_KEYUP}, 'W') == Heard{1, 1} && post({WM_KEYDOWN, WM_KEYUP}, VK_F5) == Heard{1, 1}, "others are not");
            ok(post({WM_MOUSEWHEEL}, down) == Heard{0, 0} && post({WM_MOUSEWHEEL}, up) == Heard{1, 0}, "the wheel is kept from the game only in the direction that is blocked");
            ok(post({WM_LBUTTONDOWN, WM_LBUTTONUP}, 0) == Heard{1, 1}, "a removed handler lets clicks through again");
            host.stop(file);
            ok(reaches(host, file.c_str(), S::Stopped) && post({WM_KEYDOWN, WM_KEYUP}, 'Q') == Heard{1, 1}, "stopping the script frees the key");
            ok(post({WM_MOUSEWHEEL}, down) == Heard{1, 0}, "and the wheel");
            ok(info(host, file.c_str()).inputs.empty(), "and it waits for nothing any more");
            std::lock_guard lock(rt.mutex);
            rt.lines.clear();
        }
    }
    if (all || group == "gamepad") {
        hook::startup();  // the overlay does this in a game; Gum does not start again after it has ended
        const HMODULE xinput = LoadLibraryW(L"xinput1_4.dll");
        const auto ask = xinput ? reinterpret_cast<DWORD(WINAPI*)(DWORD, XINPUT_STATE*)>(GetProcAddress(xinput, "XInputGetState")) : nullptr;
        const auto told = [&] { XINPUT_STATE state{}; ask(1, &state); return state.Gamepad; };  // what the game finds
        const auto set = [](WORD buttons, BYTE trigger = 0, SHORT x = 0, SHORT y = 0) { g_pad = {buttons, trigger, 0, x, y, 0, 0}; Sleep(20); };
        check(make_up_pad(reinterpret_cast<void*>(ask)), "gamepad: one is made up");
        set(XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_START, 255, -32768, 16000);
        check(gamepad::is_down(VK_GAMEPAD_A) && gamepad::is_down(VK_GAMEPAD_MENU) && !gamepad::is_down(VK_GAMEPAD_B), "gamepad: its buttons");
        check(gamepad::is_down(VK_GAMEPAD_LEFT_TRIGGER) && !gamepad::is_down(VK_GAMEPAD_RIGHT_TRIGGER), "gamepad: its triggers");
        check(gamepad::is_down(VK_GAMEPAD_LEFT_THUMBSTICK_LEFT) && !gamepad::is_down(VK_GAMEPAD_LEFT_THUMBSTICK_UP), "gamepad: its sticks, if they are pushed far enough");
        check(mouse::is_down(VK_GAMEPAD_A) && !gamepad::is_down('A') && !gamepad::is_down(0), "gamepad: like other keys");
        gamepad::Sticks s;
        check(gamepad::sticks(s) && s.left_x == -1 && s.left_y > 0.2f && s.left_y < 0.5f && s.right_x == 0 && s.left_trigger == 1 && s.right_trigger == 0, "gamepad: how far they are pushed");
        set(0, 0, 0, 20000);
        const bool far_up = gamepad::is_down(VK_GAMEPAD_LEFT_THUMBSTICK_UP);
        set(0, 0, 0, 16000);
        const bool still = gamepad::is_down(VK_GAMEPAD_LEFT_THUMBSTICK_UP);
        set(0, 0, 0, 5000);
        check(far_up && still && !gamepad::is_down(VK_GAMEPAD_LEFT_THUMBSTICK_UP), "gamepad: a stick does not flutter");

        const std::string file = "pad.lua";
        set(XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_B, 255, -30000, 30000);
        save(file.c_str(), "Lens.onKey('pada', print, { block = true }) Lens.onKey('PadLT', print, { block = true }) Lens.onKey('PadLSUp', print, { block = true })\n"
                           "Lens.onKey('PadLSRight', print, { block = true }) Lens.onKey(VK_GAMEPAD_DPAD_UP, print)\n"
                           "local p = Lens.gamepad() print('pad', p and p.leftX ~= nil and p.rightTrigger ~= nil, isKeyPressed(VK_GAMEPAD_B), isKeyPressed(VK_GAMEPAD_X))\n"
                           "for _, k in ipairs { ';', '-', '[' } do Lens.onKey(k, print).remove() end print('signs', pcall(Lens.onKey, ' ', print))\nLens.onKey('/', print)");
        host.start(file);
        check(reaches(host, file.c_str(), S::Running) && rt.wait("pad true true false"), "gamepad: scripts can ask for it");
        check(rt.wait("signs false"), "input: signs are keys, too");
        const std::vector<script::Input> inputs{{"PadA"}, {"PadLT"}, {"PadLSUp"}, {"PadLSRight"}, {"PadUp"}, {script::Script::key_name(VkKeyScanA('/') & 0xFF)}};
        for (int i = 0; i < 100 && info(host, file.c_str()).inputs != inputs; ++i) Sleep(20);
        check(info(host, file.c_str()).inputs == inputs, "gamepad: the names of its buttons");
        const XINPUT_GAMEPAD less = told();
        check(less.wButtons == XINPUT_GAMEPAD_B && less.bLeftTrigger == 0 && less.sThumbLX == -30000 && less.sThumbLY == 0, "gamepad: the game does not get what is blocked, but the rest");
        check(gamepad::is_down(VK_GAMEPAD_A) && gamepad::is_down(VK_GAMEPAD_LEFT_TRIGGER), "gamepad: scripts still do");
        host.stop(file);
        const bool stopped = reaches(host, file.c_str(), S::Stopped);
        const XINPUT_GAMEPAD all_of_it = told();
        check(stopped && std::memcmp(&all_of_it, &g_pad, sizeof(g_pad)) == 0, "gamepad: and the game has it all again when the script stops");
        gamepad::uninstall();
        const XINPUT_GAMEPAD after = told();
        check(std::memcmp(&after, &g_pad, sizeof(g_pad)) == 0, "gamepad: nothing of ours stays behind");
        std::lock_guard lock(rt.mutex);
        rt.lines.clear();
        hook::shutdown();
    }
    if (all || group == "library") {
        using namespace script;
        namespace fs = std::filesystem;
        const auto names = names_from("C:/Steam/steamapps/common/Expedition 33/Sandfall/Binaries/Win64/SandFall-Win64-Shipping.exe");
        check(names == std::vector<std::string>{"Expedition 33", "SandFall"} && names_from("D:/x/My Game.exe") == std::vector<std::string>{"My Game"}, "folders: names of a game");
        check(is_for("expedition-33", names) && is_for("Sandfall", names) && !is_for("Expedition", names) && !is_for("---", names), "folders: which are for a game");
        check(description("\r\n-- \r\n--  What it does. \r\nx = 1") == "What it does." && description("-- A\n-- B") == "A" && description("// A").empty() && description("x = 1 -- no").empty() && description("--").empty(), "folders: descriptions");
        const fs::path shipped = LIBRARY;
        bool described = true, valid = true, english = true;
        int count = 0;
        for (const auto& entry : fs::recursive_directory_iterator(shipped)) {
            const std::string file = utf8(entry.path().filename());
            if (!entry.is_regular_file()) continue;
            std::string source;
            described &= ScriptHost::is_script(file) && read_file(entry.path(), source) && !description(source).empty();
            english &= std::all_of(source.begin(), source.end(), [](char c) { return static_cast<unsigned char>(c) < 0x80; });
            if (const std::string error = check_lua(file, source); !error.empty()) valid = false, std::printf("     %s\n", error.c_str());
            ++count;
        }
        check(count >= 10 && described, "shipped scripts: each says what it does");
        check(english, "shipped scripts: in English only");
        check(valid, "shipped scripts: can be parsed");

        fs::create_directories(g_folder / "General" / "Deep");
        fs::create_directories(g_folder / "lib");
        fs::create_directories(g_folder / "script test");  // the program is called script_test
        save("General/Deep/near.lua", "return 'beside'");
        save("lib/hidden.lua", "return 'lib'");
        save("General/Deep/deep.lua", "print('deep', require('near'), require('hidden'))");
        host.start("General/Deep/deep.lua");
        check(rt.wait("deep beside lib"), "folders: a script in one runs, and finds modules beside it and in lib");
        const auto listed = [&](const std::string& name) { const auto l = host.list(); return std::any_of(l.begin(), l.end(), [&](const auto& s) { return s.file == name; }); };
        check(listed("General/Deep/near.lua") && !listed("lib/hidden.lua"), "folders: listed with their path, except lib");
        host.stop("deep.lua");
        check(reaches(host, "General/Deep/deep.lua", S::Stopped), "folders: the file name alone will do");
        check(host.create() == "script test/script1.lua" && host.create() == "script test/script2.lua", "folders: a new script goes to the game's");
        const auto gone = [&](const std::string& name) { for (int i = 0; i < 100 && listed(name); ++i) Sleep(20); return !listed(name) && !fs::exists(g_folder / name); };
        save("General/doomed.lua", "function onDisable() print('put back') end");
        save("doomed.lua", "print('the other one')");
        host.start("General/doomed.lua");
        check(reaches(host, "General/doomed.lua", S::Running), "delete: a script runs");
        host.remove("General/doomed.lua");
        check(gone("General/doomed.lua") && rt.logged("put back"), "delete: it is stopped properly, and its file and entry go");
        host.remove("near.lua");  // there is only General/Deep/near.lua
        Sleep(500);
        check(listed("doomed.lua") && listed("General/Deep/near.lua"), "delete: no other script");
        {
            const std::shared_ptr<void> busy(CreateFileW((g_folder / "doomed.lua").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr), CloseHandle);
            host.remove("doomed.lua");
            check(rt.wait("[doomed.lua] The file could not be deleted") && listed("doomed.lua"), "delete: a failure is told");
        }
        host.remove("doomed.lua");
        check(gone("doomed.lua"), "delete: works the next time");
        {
            const std::string file = "draw.lua";
            save(file.c_str(), "local p = Lens.instances(Lens.class('Game.Player'))[1] local a, b = Lens.draw({ 0, 0, 0, 1, 2.5, 3 }), Lens.draw({}, { on = p, color = 0x102030 }) print('set', b.set { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12 })\n"
                                     "local c = Lens.draw({}) c.remove() c.remove() print('gone', c.set {}) print('bad', pcall(Lens.draw, { 1, 2 })) print('bad', pcall(Lens.draw, { 1, 2, 3, 4, 5, 'x' })) print('bad', pcall(Lens.draw, {}, { on = 3 })) print('drawn')");
            host.start(file);
            const bool ran = rt.wait("drawn") && rt.logged("set true") && rt.logged("gone false") && rt.logged("six numbers") && rt.logged("list of numbers") && rt.logged("An object of the game is needed");
            const auto drawn = drawings::all();
            const auto first = drawn.begin(), last = drawn.empty() ? first : std::prev(drawn.end());
            check(ran && drawn.size() == 2 && *first->second.lines == std::vector<double>{0, 0, 0, 1, 2.5, 3} && !first->second.on && first->second.color == 0x33FF59 && last->second.lines->size() == 12 && last->second.on && last->second.color == 0x102030, (file + ": Lens.draw").c_str());
            host.stop(file);
            reaches(host, file.c_str(), S::Stopped);
            check(!drawings::any() && drawings::all().empty(), (file + ": the lines go with the script").c_str());
            std::lock_guard lock(rt.mutex);
            rt.lines.clear();
        }
        {
            const std::string file = "selected.lua";
            requests::select(nullptr);
            save(file.c_str(), "print('none', Lens.selected()) Lens.show(Lens.instances(Lens.class('Game.Player'))[1]) createTimer(50).OnTimer = function(t) local o = Lens.selected() if o then t.destroy() print('same', o == Lens.instances(Lens.class('Game.Player'))[1] and o.health == Lens.instances(Lens.class('Game.Player'))[1].health) end end");
            host.start(file);
            const bool none = rt.wait("none nil");
            for (auto& r : requests::take())
                if (r.open) requests::select(r.object);  // as the panel does
            check(none && rt.wait("same true"), (file + ": Lens.selected").c_str());
            requests::select(nullptr);
            host.stop(file);
            reaches(host, file.c_str(), S::Stopped);
            std::lock_guard lock(rt.mutex);
            rt.lines.clear();
        }
        {
            const std::string file = "show.lua";
            requests::take();
            save(file.c_str(), "local p = Lens.instances(Lens.class('Game.Player'))[1] Lens.show(p) Lens.frame(p) Lens.frame() print('bad', select(2, pcall(Lens.show, nil)), select(2, pcall(Lens.frame, 3))) print('asked')");
            host.start(file);
            const bool ran = rt.wait("asked") && rt.logged("An object of the game is needed");
            const auto r = requests::take();
            host.stop(file);
            reaches(host, file.c_str(), S::Stopped);
            const auto end = requests::take();
            check(ran && r.size() == 3 && r[0].open && r[0].object && !r[1].open && r[1].object && !r[2].object && r[0].owner == r[2].owner, (file + ": Lens.show and Lens.frame").c_str());
            check(end.size() == 1 && !end[0].object && end[0].owner == r[0].owner, (file + ": the frame goes with the script").c_str());
            std::lock_guard lock(rt.mutex);
            rt.lines.clear();
        }
    }
    if (all || group == "sounds") {
        // Everything is played with volume 0: nobody who runs the tests should have to hear it.
        const auto wav = [](const char* name, std::uint16_t kind, std::uint16_t channels, std::uint16_t bits, double seconds) {
            const std::uint32_t rate = 22050, block = channels * bits / 8u, size = static_cast<std::uint32_t>(rate * seconds) * block;
            const auto n = [](auto v) { return std::string(reinterpret_cast<const char*>(&v), sizeof(v)); };
            save(name, "RIFF" + n(36 + size) + "WAVEfmt " + n(std::uint32_t{16}) + n(kind) + n(channels) + n(rate) + n(rate * block) + n(static_cast<std::uint16_t>(block)) + n(bits) + "data" + n(size) + std::string(size, bits == 8 ? '\x80' : '\0'));
        };
        wav("short.wav", 1, 1, 16, 0.2), wav("\xE9\x93\x83.wav", 1, 2, 16, 0.2), wav("8.wav", 1, 1, 8, 0.2), wav("24.wav", 1, 2, 24, 0.2), wav("float.wav", 3, 2, 32, 0.2), wav("long.wav", 1, 2, 16, 20);
        save("broken.wav", "this is no sound");
        using P = sounds::Point;
        const auto near_to = [](std::array<double, 2> a, double l, double r) { return std::abs(a[0] - l) < 0.01 && std::abs(a[1] - r) < 0.01; };
        const auto right = sounds::loudness({2, 0, 0}, 2, 50), left = sounds::loudness({-2, 0, 0}, 2, 50), far_off = sounds::loudness({0, 0, 20}, 2, 50), twice = sounds::loudness({0, 0, 40}, 2, 50);
        check(near_to(sounds::loudness({0, 0, 1}, 2, 50), 1, 1) && near_to(sounds::loudness({0, 0, -2}, 2, 50), 1, 1) && near_to(sounds::loudness({0, 0, 0}, 0, 50), 1, 1), "loudness: full up to `near`, in front and behind");
        check(right[1] > 0.99 && right[0] < 0.3 && std::abs(left[0] - right[1]) < 1e-9 && std::abs(left[1] - right[0]) < 1e-9, "loudness: more in the ear on that side");
        check(far_off[0] > twice[0] && twice[0] > 0 && near_to(sounds::loudness({0, 50, 0}, 2, 50), 0, 0) && near_to(sounds::loudness({900, 0, 0}, 2, 50), 0, 0), "loudness: less with distance, and nothing from `far` on");

        const std::string folder = script::utf8(g_folder);
        const auto quoted = [&](const char* f) { std::string t = folder + "/" + f; std::replace(t.begin(), t.end(), '\\', '/'); return "'" + t + "'"; };
        const auto messages = [&](const char* text) {
            for (int i = 0; i < 300; ++i, Sleep(10))
                {
                sounds::update();
                for (const auto& m : sounds::take_messages()) if (m.find(text) != m.npos) return true; else std::printf("     | %s\n", m.c_str());
            }
            return false;
        };
        const auto silent = [] { for (int i = 0; i < 300 && sounds::any(); ++i, Sleep(10)) sounds::update(); return !sounds::any(); };
        const auto stays = [](int ms) { for (int i = 0; i < ms / 10; ++i, Sleep(10)) sounds::update(); return sounds::any(); };
        const bool speaker = [&] {
            save("first.lua", "Lens.play(" + quoted("short.wav") + ", { volume = 0 }) print('first')");
            host.start("first.lua");
            const bool started = rt.wait("first");
            check(started && silent(), "a sound ends by itself");
            const auto said = sounds::take_messages();
            for (const auto& m : said) std::printf("     | %s\n", m.c_str());
            return said.empty();
        }();
        if (!speaker) std::printf("     no sound device: the other checks of playing are left out\n");
        {
            const std::string file = "s.lua";
            const auto title = [&](const char* t) { return file + ": " + t; };
            const std::string one = quoted("long.wav"), short_one = quoted("short.wav");
            save(file.c_str(), "local p = Lens.instances(Lens.class('Game.Player'))[1] local s = Lens.play(" + one + ", { volume = 0, loop = true })\n"
                                     "print('set', s.set { pitch = 2, volume = 0, paused = true }, s.playing()) s.stop() s.stop() print('gone', s.set { volume = 0 }, s.playing())\n"
                                     "local function bad(...) local ok, e = pcall(Lens.play, ...) print('bad', ok, e) end bad('nothing.wav') bad(" + one + ", { volume = -1 }) bad(" + one + ", { loud = 1 }) bad(" + one + ", { at = { 1, 2 } })\n"
                                     "bad(" + one + ", { on = 3 }) bad(" + one + ", { on = p, at = { 1, 2, 3 } }) bad(" + one + ", { near = 5, far = 4 }) bad(" + one + ", { loop = 1 })\n"
                                     "Lens.play(" + one + ", { at = { x = 1, y = 2, z = 3 }, volume = 0 }) Lens.play(" + one + ", { on = p, ear = p, volume = 0, loop = true }) print('played')");
            host.start(file);
            check(rt.wait("played") && rt.logged("set true true") && rt.logged("gone false false"), title("change, stop and ask").c_str());
            check(rt.logged("There is no such file: nothing.wav") && rt.logged("volume: a number from 0 to 10") && rt.logged("There is no such option: loud") && rt.logged("at: a place with x, y and z") &&
                      rt.logged("on: An object of the game") && rt.logged("not both") && rt.logged("`far` must be larger") && rt.logged("loop: true or false") && !rt.logged("bad true"), title("mistakes are told").c_str());
            const auto placed = sounds::placed();
            check(!speaker || (placed.size() == 2 && placed[0].at == P{1, 2, 3} && !placed[0].on && placed[1].on && placed[1].ear && !placed[1].at), title("a place or an object").c_str());
            if (placed.size() == 2) {
                sounds::place(placed[0].id, P{0, 0, 1});
                sounds::lost(placed[1].id);
                check(sounds::placed().size() == 1, title("a loop ends with its object").c_str());
            }
            check(!speaker || stays(300), title("a long sound goes on").c_str());
            host.stop(file);
            reaches(host, file.c_str(), S::Stopped);
            check(!sounds::any(), title("sounds go with the script").c_str());
            std::lock_guard lock(rt.mutex);
            rt.lines.clear();
        }
        save("kinds.lua", "for _, f in ipairs { " + quoted("8.wav") + ", " + quoted("24.wav") + ", " + quoted("float.wav") + ", " + quoted("\xE9\x93\x83.wav") + " } do Lens.play(f, { volume = 0 }) end print('kinds')");
        host.start("kinds.lua");
        check(rt.wait("kinds") && silent() && (!speaker || sounds::take_messages().empty()), "WAV with 8, 24 and 32 bits, and a name in Chinese");
        if (speaker) {
            save("odd.lua", "Lens.play(" + quoted("broken.wav") + ", { volume = 0 }) Lens.play(" + quoted("short.wav") + ", { volume = 0, at = { 0, 0, 900 } }) print('odd')");
            host.start("odd.lua");
            check(rt.wait("odd") && messages("broken.wav"), "a file that is no sound is reported");
            for (const auto& p : sounds::placed()) sounds::place(p.id, P{0, 0, 900});
            check(messages("too far away") && silent(), "a sound that nobody could hear is reported");
            save("many.lua", "for i = 1, 100 do Lens.play(" + quoted("long.wav") + ", { volume = 0 }) end print('many') local p = Lens.play(" + quoted("short.wav") + ", { volume = 0, paused = true }) local t = createTimer() t.Interval = 600 t.OnTimer = function() t.destroy() print('paused', p.playing()) p.set { paused = false } end");
            host.start("many.lua");
            check(rt.wait("many") && rt.wait("paused true"), "100 sounds at once, and one that waits");
        }
        for (const char* f : {"first.lua", "kinds.lua", "odd.lua", "many.lua"}) host.stop(f), reaches(host, f, S::Stopped);
        for (const char* f : {"short.wav", "8.wav", "24.wav", "float.wav", "long.wav", "broken.wav", "first.lua", "kinds.lua", "odd.lua", "many.lua", "s.lua"}) std::filesystem::remove(g_folder / f);
        sounds::shutdown();
        check(true, "the player ends");
    }
    if (all || group == "saves") {
        namespace fs = std::filesystem;
        const fs::path root = g_folder / "saves test", game = root / "game", kept = root / "kept";
        fs::create_directories(game / "deep");
        const auto put = [](const fs::path& p, const std::string& text) { fs::create_directories(p.parent_path()); std::ofstream(p, std::ios::binary) << text; };
        const auto get = [](const fs::path& p) { std::string t; script::read_file(p, t); return t; };
        const auto failure = [](auto&& work) -> std::string { try { work(); } catch (const std::runtime_error& e) { return e.what(); } return {}; };
        const auto names = [](const saves::Place& p) { std::string t; for (const auto& f : saves::files(p)) t += f.path + " "; return t; };
        const auto leftovers = [&] { for (const auto& e : fs::recursive_directory_iterator(root)) if (e.path().extension() == L".new" || e.path().extension() == L".ludolens-new") return true; return false; };

        check(saves::matches("Save1.sav", "save?.SAV") && saves::matches("a/b.sav", "*/*.sav") && saves::matches("", "*") && !saves::matches("a/b.sav", "*.sav") && !saves::matches("Save10.sav", "Save?.sav") && !saves::matches("Save.sav", "Save?.sav"), "saves: patterns");
        const saves::Place whole{game, {}, "user"}, some{game, {"Save*", "!*_Backup_*"}, "script"};
        put(game / "Save1.sav", "one"), put(game / "Save1_Backup_2.sav", "old"), put(game / "deep" / "x.dat", "x"), put(game / "Player.log", "log"), put(game / "steam_autocloud.vdf", "s"), put(game / "Cache" / "c.bin", "c");
        check(names(whole) == "Save1.sav Save1_Backup_2.sav deep/x.dat " && names(some) == "Save1.sav ", "saves: which files count");
        put(game / "Game.exe", "MZ");
        check(!failure([&] { saves::files(whole); }).empty() && names(some) == "Save1.sav ", "saves: a folder with programs needs patterns");
        fs::remove(game / "Game.exe");
        check(!failure([&] { saves::files({"C:/", {}, ""}); }).empty() && !failure([&] { saves::files({"x", {}, ""}); }).empty() && saves::files({root / "nowhere", {}, ""}).empty(), "saves: no drives, no relative folders");

        saves::Store store(kept);
        Json info;
        info.at("slot") = Json::of("a \"b\"");
        const auto first = store.make(whole, "Before the boss", false, info);
        check(first && first->count == 3 && first->size == 7 && first->name == "Before the boss" && first->info.text_of("slot") == "a \"b\"" && first->saved > 1'700'000'000 && std::abs(first->saved - first->made) < 60, "saves: a backup");
        put(game / "Save1.sav", "changed"), put(game / "Save2.sav", "new"), fs::remove(game / "deep" / "x.dat");
        const auto before = store.restore(first->id, whole);
        check(get(game / "Save1.sav") == "one" && !fs::exists(game / "Save2.sav") && get(game / "deep" / "x.dat") == "x", "saves: put back, with what was gone and without what is newer");
        check(get(game / "Player.log") == "log" && get(game / "steam_autocloud.vdf") == "s" && get(game / "Cache" / "c.bin") == "c", "saves: the rest is left alone");
        check(before && before->automatic && store.list().size() == 2 && !leftovers(), "saves: what was there is backed up first");
        store.restore(before->id, whole);
        check(get(game / "Save1.sav") == "changed" && get(game / "Save2.sav") == "new" && !fs::exists(game / "deep" / "x.dat"), "saves: and that can be undone");

        const std::size_t count = store.list().size();
        {   // one file cannot be replaced: everything has to be as before
            put(game / "deep" / "x.dat", "now");
            const std::shared_ptr<void> busy(CreateFileW((game / "deep" / "x.dat").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr), CloseHandle);
            const std::string why = failure([&] { store.restore(first->id, whole); });
            check(why.find("deep/x.dat") != why.npos && why.find('\n') == why.npos && get(game / "Save1.sav") == "changed" && get(game / "Save2.sav") == "new" && get(game / "deep" / "x.dat") == "now" && !leftovers(), "saves: one file is in use: nothing changes");
            if (why.find('\n') != why.npos) std::printf("     %s\n", why.c_str());
        }
        put(kept / fs::path(first->id) / "files" / "Save1.sav", "oNe");
        check(!failure([&] { store.restore(first->id, whole); }).empty() && get(game / "Save1.sav") == "changed", "saves: a damaged backup is refused");
        put(kept / fs::path(first->id) / "files" / "Save1.sav", "one");
        check(!failure([&] { store.restore(first->id, some); }).empty() && !failure([&] { store.restore("..", whole); }).empty() && !failure([&] { store.restore("none", whole); }).empty(), "saves: files that do not belong there are refused");
        for (const char* bad : {"../out.dat", "C:/out.dat", "a/../../out.dat", "a\\\\out.dat", "/out.dat", "x."}) {
            put(kept / "evil" / "files" / "a", "x");
            put(kept / "evil" / "backup.json", std::string("{\"made\": 1, \"files\": [{\"file\": \"") + bad + "\", \"size\": 1, \"sum\": \"0\"}]}");
            const std::string why = failure([&] { store.restore("evil", whole); });
            if (why.find("does not belong") == why.npos) check(false, bad);
        }
        check(!fs::exists(root / "out.dat"), "saves: a list cannot lead out of the folder");
        fs::remove_all(kept / "evil");
        fs::create_directories(kept / "half.new");
        put(kept / "broken" / "backup.json", "{");
        check(store.list().size() == count + 1, "saves: what is not complete is not listed");

        store.rename(before->id, "Keep me");
        for (int i = 0; i < 12; ++i) store.make(whole, "", true, {});
        const auto all_of_them = store.list();
        check(std::count_if(all_of_them.begin(), all_of_them.end(), [](const auto& b) { return b.automatic; }) == 10 && std::any_of(all_of_them.begin(), all_of_them.end(), [](const auto& b) { return b.name == "Keep me"; }) && std::any_of(all_of_them.begin(), all_of_them.end(), [&](const auto& b) { return b.id == first->id; }), "saves: ten automatic ones stay, and all others");
        {   // the oldest automatic one is the one that is put back
            put(game / "Save1.sav", "newest");
            const std::string oldest = std::find_if(all_of_them.rbegin(), all_of_them.rend(), [](const auto& b) { return b.automatic; })->id;
            store.restore(oldest, whole);
            check(get(game / "Save1.sav") == "changed", "saves: one that is about to go can still be put back");
        }

        {   // the place is wider than when the backup was made: the rest is not newer, it just did not count
            put(game / "Save1.sav", "few"), put(game / "Settings.sav", "mine");
            const auto few = store.make(some, "", false, {});
            put(game / "Save1.sav", "more"), put(game / "Save7.sav", "new");
            store.restore(few->id, whole);
            check(few->patterns == some.files && get(game / "Save1.sav") == "few" && !fs::exists(game / "Save7.sav") && get(game / "Settings.sav") == "mine" && get(game / "Save1_Backup_2.sav") == "old", "saves: what did not count when the backup was made stays");
        }

        const saves::Roots roots{{}, root / "install", {}, root / "local", {}, {}, root / "low"};
        put(root / "low" / "Team" / "Game" / "user1.dat", "u"), put(root / "low" / "Team" / "Game" / "more" / "b.dat", "b"), put(root / "install" / "SaveFile.gwsave", "g"), put(root / "install" / "Game.exe", "MZ");
        const auto low = saves::from_steam("\"1\" { \"ChangeNumber\" \"3\" \"Team/Game/user1.dat\" { \"root\" \"12\" \"size\" \"1\" } \"Team/Game/more/b.dat\" { \"root\" \"12\" } \"Team/Game/gone.dat\" { \"root\" \"12\" } \"../x\" { \"root\" \"3\" } }", roots);
        check(low && low->folder == fs::path(root / "low" / "Team" / "Game").make_preferred() && low->files.empty(), "saves: from Steam's list, a folder of its own");
        const auto beside = saves::from_steam("\"1\" { \"SaveFile.gwsave\" { \"root\" \"1\" } }", roots);
        check(beside && beside->folder == fs::path(root / "install").make_preferred() && beside->files == std::vector<std::string>{"SaveFile.gwsave"} && !saves::from_steam("\"1\" { }", roots) && !saves::from_steam("{{{ \"", roots), "saves: from Steam's list, next to the program");
        const auto guessed = saves::find(root / "none.exe", (root / "low" / "Team" / "Game").wstring() + L"/");
        check(guessed.size() == 1 && guessed[0].source == "engine" && guessed[0].folder == low->folder, "saves: where the engine has them");
        const fs::path memory = root / "config" / "game.json";
        put(memory, "{\"layout\": 1}");
        const bool wrote = saves::remember(memory, some);
        const auto known = saves::remembered(memory);
        check(wrote && known && known->folder == fs::path(game).make_preferred() && known->files == some.files && get(memory).find("layout") != std::string::npos && saves::remember(memory, {}) && !saves::remembered(memory), "saves: the place is remembered");

        {   // Windows tells of changes
            saves::Watch watch;
            const auto told = [&] { for (int i = 0; i < 100; ++i, Sleep(10)) if (watch.changed()) return true; return false; };
            const auto quiet = [&] { Sleep(100); while (watch.changed()) {} Sleep(100); return !watch.changed(); };
            check(!watch.changed(), "saves: no changes without a place");
            watch.on(some);
            check(quiet(), "saves: nothing has changed yet");
            put(game / "Player.log", "more"), put(game / "Settings.sav", "other"), put(game / "Save1_Backup_9.sav", "b"), put(game / "steam_autocloud.vdf", "t");
            Sleep(200);
            check(!watch.changed(), "saves: other files are no change");
            put(game / "Save1.sav", "written");
            check(told() && quiet(), "saves: a save was written");
            store.restore(first->id, whole);
            check(told() && quiet(), "saves: and put back");
            fs::remove(game / "Save1.sav");
            check(told(), "saves: and removed");
            watch.on(whole);
            for (int i = 0; i < 2000; ++i) put(game / "deep" / ("a rather long name for a save, so that there is no room for all " + std::to_string(i % 200)), "x");
            check(told() && quiet(), "saves: more changes than there is room for");
            watch.on({root / "nowhere", {}, ""});
            check(!watch.changed(), "saves: a folder that is not there");
            watch.on(whole);
            put(game / "Save1.sav", "again");
            check(told(), "saves: another place, and back");
            fs::remove_all(game / "deep");
            fs::remove(game / "Save1_Backup_9.sav");
        }

        // ---- from Lua, with a made-up game that takes its time ----
        const fs::path mine = settings::of_game(script::game_names().front()), backups = g_folder.parent_path() / "saves" / script::game_names().front();
        fs::remove(mine);
        fs::remove_all(backups);
        fs::create_directories(g_folder / "lib" / "saves");
        fs::copy_file(fs::path(LIBRARY) / "lib" / "game-saves.lua", g_folder / "lib" / "game-saves.lua", fs::copy_options::overwrite_existing);
        put(game / "Save1.sav", "coins 4");
        save("lib/saves/script test.lua", ("local folder = [[" + script::slashed(game) + "]] local g = { folder = folder, files = { 'Save1.sav' } } STATE, COINS, ALLOWED = 'playing', 4, true\n"
            "local function later(ms, f) local t = createTimer() t.Interval = ms t.OnTimer = function() t.destroy() f() end end\n"
            "function g.slots(wait) wait(0.1) return { { slot = 1, current = STATE == 'playing', details = { { 'Coins', COINS } } } } end\n"
            "function g.save() if ALLOWED then later(100, function() local h = io.open(folder .. '/Save1.sav', 'wb') h:write('coins ' .. COINS) h:close() end) end end\n"
            "function g.leave(wait) later(100, function() STATE = 'menu' end) wait(function() return STATE == 'menu' end) end\n"
            "function g.load(slot, wait) assert(slot == 1 and STATE == 'menu') later(100, function() local h = io.open(folder .. '/Save1.sav') COINS = tonumber(h:read('a'):match('%d+')) h:close() STATE = 'playing' end) wait(function() return STATE == 'playing' end) end\n"
            "return g").c_str());
        save("flow.lua", "local s = require('game-saves')\n"
            "print('place', s.place().source, #s.files(), Lens.saves.script())\n"
            "COINS = 21 s.save(function(b, why) print('saved', b and b.name, why, b and b.info.slot, b and b.info.slots[1].details[1][2])\n"
            "  COINS = 0 s.restore(b.id, function(done, why) print('back', done and done.id == b.id, why, COINS, STATE, #s.backups())\n"
            "    COINS = 7 s.reload(function(ok, why) print('reloaded', ok, why, COINS)\n"
            "      ALLOWED = false s.save(function(b, why) print('refused', b, why, #s.backups())\n"
            "        s.restore('none', function(b, why) print('missing', b, why, STATE)\n"
            "          print('bad', Lens.saves.files({ folder = 'C:/' })) print('gone', Lens.saves.remove('none'))\n"
            "          print('used', Lens.saves.use({ folder = s.place().folder, files = { 'Save*' } }), s.place().source, s.place().files[1]) print('forgot', Lens.saves.use(), s.place().source) print('flow ends') end) end) end) end) end, 'by hand')\n"
            "s.backup(function(b, why) print('busy', b, why) end)");
        host.start("flow.lua");
        check(rt.wait("flow ends", 20), "saves in Lua: a whole round");
        check(rt.logged("place script 1 saves/script test") && rt.logged("busy nil something else"), "saves in Lua: the script of the game is found, one thing at a time");
        check(rt.logged("saved by hand nil 1 21") && rt.logged("back true nil 21 playing 3"), "saves in Lua: save, and go back to it");
        check(rt.logged("reloaded true nil 21") && rt.logged("refused nil the game has not saved 3") && rt.logged("missing nil there is no backup none playing"), "saves in Lua: load again, and what cannot be done");
        check(rt.logged("bad nil ") && rt.logged("gone nil ") && rt.logged("used true user Save*") && rt.logged("forgot true script"), "saves in Lua: reasons, and the place the user says");
        // ---- the helper of the panel, and only one at a time ----
        const auto told = [&](const char* what) {
            for (int i = 0; i < 1200; ++i, Sleep(10))
                for (const Json& a : host.answers())
                    if (a.text_of("kind") == what) return a;
            return Json();
        };
        host.ask("S = require('game-saves') S.slots(function(l, why) Lens.saves.tell { kind = 'first', number = l[1].slot, why = why } end)");
        const Json one = told("first");
        check(one.find("number") && one.find("number")->number == 1 && !one.find("why"), "saves: the helper of the panel answers");
        host.evaluate("print('free', Lens.saves.lock(true), Lens.saves.lock(true), Lens.saves.tell)");
        check(rt.wait("free true true nil"), "saves: only the helper has tell()");
        host.ask("Lens.saves.tell { kind = 'taken', mine = Lens.saves.lock(true) } S.slots(function(l) Lens.saves.tell { kind = 'later', ok = l ~= nil } end)");
        const Json taken = told("taken");
        check(taken.find("mine") && !taken.find("mine")->truth, "saves: two scripts do not work with them at once");
        host.reset_console();  // ends without giving them free
        const Json later = told("later");
        check(later.find("ok") && later.find("ok")->truth, "saves: the next one waits, and a script that ends gives them free");
        std::atomic<bool> ran{false};
        host.run([&] { ran = true; });
        for (int i = 0; i < 200 && !ran; ++i) Sleep(10);
        host.reset_helper();
        host.ask("Lens.saves.tell { kind = 'anew', clean = S == nil }");
        const Json anew = told("anew");
        check(ran && anew.find("clean") && anew.find("clean")->truth, "saves: the helper starts anew");
        host.stop("flow.lua");
        reaches(host, "flow.lua", S::Stopped);
        fs::remove(mine);
        fs::remove_all(backups);
    }
    if (all || group == "enable") {
        {
            const std::string e = ".lua", file = "e" + e, title = "enable: ";
            const auto ok = [&](bool good, const char* what) { check(good, (title + what).c_str()); };
            const auto source = [&](const std::string& v) {
                return "local p = Lens.instances(Lens.class('Game.Player'))[1] print('top " + v + "')\nfunction onEnable() p.health = 70 print('on " + v + "') local t = createTimer() t.Interval = 1 t.OnTimer = function() p.health = 70 end end\n"
                       "function onDisable() print('off " + v + "', inMainThread()) p.health = 100 end";
            };
            const std::string made = host.create();
            host.start(made);
            ok(!made.empty() && reaches(host, made.c_str(), S::Running) && rt.wait("Objects in the scene: 2"), "the template runs");
            host.stop(made);
            reaches(host, made.c_str(), S::Stopped);
            save(file.c_str(), source("one" + e));
            host.start(file);
            ok(reaches(host, file.c_str(), S::Running) && rt.logged("top one" + e) && rt.logged("on one" + e) && rt.player == 70, "onEnable runs");
            save(file.c_str(), "x = = 1");
            Sleep(500);
            ok(!rt.logged("off one" + e), "a broken version does not turn the old one off");
            save(file.c_str(), source("two" + e));
            ok(rt.wait("on two" + e) && rt.logged("off one" + e + " true"), "onDisable runs before the new version, on the main thread");
            host.stop(file);
            ok(reaches(host, file.c_str(), S::Stopped) && rt.logged("off two" + e), "onDisable runs when stopped");
            Sleep(50);
            ok(rt.player == 100, "no timer undoes that");
            const std::string bad = "f" + e, loop = "l" + e, broken = "b" + e;
            save(bad.c_str(), "function onEnable() error('no luck') end function onDisable() print('never.lua') end");
            host.start(bad);
            ok(reaches(host, bad.c_str(), S::Failed) && !rt.logged("never" + e), "an error in onEnable stops it, without onDisable");
            save(loop.c_str(), "function onDisable() while true do end end");
            host.start(loop); reaches(host, loop.c_str(), S::Running);
            host.stop(loop);
            ok(reaches(host, loop.c_str(), S::Stopped) && on_main([] { return 7; }) == 7 && rt.logged("[" + loop + "] onDisable"), "an endless onDisable is stopped");
            save(broken.c_str(), "function onDisable() error('oh no') end");
            host.start(broken); reaches(host, broken.c_str(), S::Running);
            host.stop(broken);
            ok(reaches(host, broken.c_str(), S::Stopped) && rt.logged("oh no"), "an error in onDisable is reported");
        }
        save("z.lua", "function onDisable() print('off at the end') end");
        host.start("z.lua"); reaches(host, "z.lua", S::Running);
        check(host.shutdown() && rt.logged("off at the end"), "enable: onDisable runs when the panel is unloaded");
    }
    if (all || group == "data") {
        using namespace script;
        namespace fs = std::filesystem;
        const std::string name = game_names().front();
        const fs::path root = g_folder / "with data", game = root / "game", kept = root / "saves" / from_utf8(name), memory = root / "config.json", mods = kept / "mods";
        const auto put = [](const fs::path& p, const std::string& text) { fs::create_directories(p.parent_path()); std::ofstream(p, std::ios::binary) << text; };
        const auto get = [](const fs::path& p) { std::string t; read_file(p, t); return t; };
        const auto until = [](auto f) { for (int i = 0; i < 400; ++i, Sleep(10)) if (f()) return true; return false; };
        const auto clear = [&] { std::lock_guard lock(rt.mutex); rt.lines.clear(); };
        const auto number = [&](const fs::path& p, const char* field) { const Json j = settings::read(p); const Json* n = j.find(field); return n && n->kind == Json::Kind::Number ? n->number : -1; };
        fs::create_directories(root / "scripts" / "lib" / "saves");
        fs::copy_file(fs::path(LIBRARY) / "lib" / "game-saves.lua", root / "scripts" / "lib" / "game-saves.lua");
        // A made-up game. It tells of what it loads in a file: "<how many> <slot> <new>".
        const std::string made_up = "local folder = [[" + slashed(game) + "]] local g = { folder = folder .. '/saves', files = { '*.sav' } }\n"
            "local function read(n) local h = io.open(folder .. '/' .. n) local t = h and h:read('a') or '' if h then h:close() end return t end\n"
            "function g.current() return tonumber(read('current')) end\n"
            "function g.slots() return { { slot = g.current(), current = true } } end\n"
            "function g.load(slot, wait) end\n"
            "function g.follow(loaded) local last = read('event') local t = createTimer() t.Interval = 5 t.OnTimer = function() local e = read('event') if e == last or e == '' then return end last = e\n"
            "  local slot, new = e:match('^%d+ (%d+) ?(%w*)$') loaded(tonumber(slot), new == 'new', function() return tonumber(read('current')) == tonumber(slot) end) end end\n"
            "return g";
        put(root / "scripts" / "lib" / "saves" / from_utf8(name + ".lua"), made_up);
        put(game / "saves" / "1.sav", "a"), put(game / "current", "1");
        int events = 0;
        const auto load_slot = [&](const char* slot, const char* fresh = "") { put(game / "current", ""); put(game / "event", std::to_string(++events) + " " + slot + (*fresh ? std::string(" ") + fresh : "")); Sleep(80); put(game / "current", slot); };
        int saved = 0;
        const auto save_slot = [&](const char* slot) { put(game / "saves" / (std::string(slot) + ".sav"), "saved " + std::to_string(++saved)); };
        const std::string body = "D = Lens.data({ n = 0, list = {}, deep = { a = { 1, 2.5, 'x' } } }, function(d) print('LOADED', d == D, d.n, #d.list, d.deep.a[3]) end)\n"
            "local seen = {} local t = createTimer() t.Interval = 5 t.OnTimer = function() local h = io.open([[" + slashed(game) + "/set]]) if not h then return end local v = h:read('a') h:close() if v == seen.v or v == '' then return end seen.v = v D.n = tonumber(v) D.list[#D.list + 1] = { v = v } print('SET', D.n) end\n"
            "print('ON', D.n)";
        const auto set = [&](const char* v) { put(game / "set", v); return rt.wait(std::string("SET ") + v); };
        put(root / "mods" / "Counter" / "mod.json", "{\"id\": \"counter\"}");
        put(root / "mods" / "Counter" / "main.lua", body);
        const std::string file = "../mods/Counter/main.lua";
        const fs::path one = mods / "1" / "counter.json", two = mods / "2" / "counter.json";
        const auto refuse = [](const fs::path&) { return false; };
        {
            ScriptHost h(rt, root / "scripts", refuse, memory);
            until([&] { return !info(h, file.c_str()).file.empty(); });
            h.start(file);
            check(rt.wait("LOADED true 0 0 x") && rt.logged("ON 0"), "data: the first values, and told when it starts within a save");
            set("5");
            Sleep(500);
            check(!fs::exists(one), "data: not written before the game saves");
            save_slot("1");
            check(until([&] { return number(one, "n") == 5; }) && settings::read(one).find("deep"), "data: written when it does");
            set("6");
            load_slot("1");
            check(rt.wait("LOADED true 5 1 x"), "data: the game loads: what was there when it saved, in the same table");
            clear();
            load_slot("2");
            check(rt.wait("LOADED true 0 0 x"), "data: another slot has its own");
            set("20");
            save_slot("2");
            check(until([&] { return number(two, "n") == 20; }) && number(one, "n") == 5, "data: and its own file");
            Sleep(500);  // Windows tells of one save several times; the last of it must not come after the next change
            clear();
            load_slot("1");
            check(rt.wait("LOADED true 5"), "data: back to the first");
            set("7");
            clear();
            put(root / "mods" / "Counter" / "main.lua", body + " print('again')");
            check(rt.wait("again") && rt.logged("ON 7") && rt.wait("LOADED true 7 2"), "data: a script that is loaded again goes on with what the game has not saved");
            Sleep(500);
            if (number(one, "n") != 5) std::printf("     it has %g\n", number(one, "n") * 1.0);
            check(number(one, "n") == 5, "data: which is not written for that");

            // ---- backups ----
            clear();
            save_slot("1");
            h.evaluate("S = require('game-saves') S.backup(function(b, why) ID = b and b.id print('MADE', b ~= nil, why) end, 'x')");
            check(rt.wait("MADE true"), "data: a backup");
            std::string id;
            for (const auto& b : saves::Store(kept).list()) id = b.id;
            check(number(kept / from_utf8(id) / "mods" / "1" / "counter.json", "n") == 7 && number(kept / from_utf8(id) / "mods" / "2" / "counter.json", "n") == 20, "data: has that of all slots, as new as the save");
            set("8");
            save_slot("1");
            until([&] { return number(one, "n") == 8; });
            set("9");
            clear();
            h.evaluate("S.restore(ID, function(b, why) print('BACK', b ~= nil, why) end)");
            check(rt.wait("BACK true") && number(one, "n") == 7, "data: put back with it");
            Sleep(700);
            check(number(one, "n") == 7, "data: what is in memory is not written over that");
            save_slot("1");
            Sleep(700);
            check(number(one, "n") == 7, "data: also if the game saves before it has loaded");
            load_slot("1");
            check(rt.wait("LOADED true 7"), "data: then it is loaded");
            set("10");
            save_slot("1");
            check(until([&] { return number(one, "n") == 10; }), "data: and written again");
            check(saves::Store(kept).list().size() == 2 && !fs::exists(kept / "mods.old") && !fs::exists(kept / "mods.new"), "data: nothing is left over");

            // ---- a new game where there was one ----
            clear();
            load_slot("2", "new");
            check(rt.wait("LOADED true 0 0"), "data: a new game begins anew");
            save_slot("2");
            check(until([&] { return number(two, "n") == 0; }), "data: also in the file");
            load_slot("1");
            rt.wait("LOADED true 10");

            // ---- what cannot be kept ----
            clear();
            save("unused.lua", "");
            put(root / "scripts" / "bad.lua", "D = Lens.data { f = {} } D.f.g = print print('second', pcall(Lens.data, {})) print('list', pcall(function() end))");
            until([&] { return !info(h, "bad.lua").file.empty(); });
            h.start("bad.lua");
            check(rt.wait("second false") && rt.logged("only be used once"), "data: once in a script");
            save_slot("1");
            check(rt.wait("data.f.g is a function") && !fs::exists(mods / "1" / "scripts" / "bad.lua.json"), "data: what a file cannot hold is told");
            put(root / "scripts" / "bad.lua", "D = Lens.data { f = 1 } D.f = { 1, nil, 3 } D.f[2] = nil D.ok = 1");
            clear();
            Sleep(400);
            save_slot("1");
            check(rt.wait("Lens.data") && rt.logged("data.f"), "data: a list with gaps, too");
            put(root / "scripts" / "bad.lua", "D = Lens.data { f = 1 } D.f = { 'fine' }");
            until([&] { return info(h, "bad.lua").reloads == 2 && info(h, "bad.lua").state == S::Running; });
            save_slot("1");
            check(until([&] { return get(mods / "1" / "scripts" / "bad.lua.json").find("fine") != std::string::npos; }), "data: scripts have some, too");
            h.stop("bad.lua");
            set("11");
            check(h.shutdown(), "data: clean shutdown");
        }
        check(number(one, "n") == 10, "data: what the game has not saved is gone, like its own progress");
        {
            ScriptHost h(rt, root / "scripts", refuse, memory);
            put(game / "current", "");  // the menu
            clear();
            until([&] { return !info(h, file.c_str()).file.empty(); });
            h.start(file);
            check(rt.wait("ON 0"), "data: in the menu there are only the first values");
            Sleep(200);
            check(!rt.logged("LOADED"), "data: and nothing is told");
            load_slot("1");
            check(rt.wait("LOADED true 10"), "data: until a save is loaded");
            put(one, "{\n oops");
            clear();
            load_slot("1");
            check(rt.wait("has a mistake") && rt.wait("LOADED true 0"), "data: a broken file is told");
            save_slot("1");
            fs::path broken = one; broken += ".broken";
            check(until([&] { return number(one, "n") == 0; }) && get(broken).find("oops") != std::string::npos, "data: and kept");
            h.shutdown();
        }
        // ---- a game whose slots are not known ----
        put(root / "scripts" / "lib" / "saves" / from_utf8(name + ".lua"), "return { folder = [[" + slashed(game) + "/saves]], files = { '*.sav' } }");
        const fs::path all_slots = mods / "shared" / "counter.json";
        {
            ScriptHost h(rt, root / "scripts", refuse, memory);
            clear();
            until([&] { return !info(h, file.c_str()).file.empty(); });
            h.start(file);
            check(rt.wait("LOADED true 0"), "data: one for the whole game if slots are not known");
            set("3");
            check(until([&] { return number(all_slots, "n") == 3; }), "data: written soon after a change");
            h.evaluate("S = require('game-saves') S.backup(function(b, why) ID = b and b.id print('MADE', b ~= nil, why) end, 'y')");
            rt.wait("MADE true");
            set("4");
            until([&] { return number(all_slots, "n") == 4; });
            clear();
            h.evaluate("S.restore(ID, function(b, why) print('BACK', b ~= nil, why) end)");
            check(rt.wait("BACK true") && rt.wait("LOADED true 3") && number(all_slots, "n") == 3, "data: read anew when a backup is put back");
            set("12");
            check(h.shutdown() && number(all_slots, "n") == 12, "data: written at the end");
        }
    }
    if (all || group == "install") {
        using namespace script;
        namespace fs = std::filesystem;
        const fs::path root = g_folder / "install", memory = root / "game.json", stage = root / "mods.new" / "1" / "1";
        fs::create_directories(root / "scripts");
        const auto put = [&](const fs::path& p, const std::string& text) { fs::create_directories(p.parent_path()); std::ofstream(p, std::ios::binary) << text; };
        const auto get = [](const fs::path& p) { std::string t; read_file(p, t); return t; };
        const auto until = [](auto f) { for (int i = 0; i < 400; ++i, Sleep(10)) if (f()) return true; return false; };
        // ---- zips, made here byte by byte ----
        struct File { std::string name, data; std::uint32_t method = 0, size = 0, flags = 0, attributes = 0; bool wrong = false; };
        const auto crc = [](const std::string& d) { std::uint32_t c = ~0u; for (const char b : d) { c ^= static_cast<unsigned char>(b); for (int k = 0; k < 8; ++k) c = c & 1 ? 0xEDB88320u ^ c >> 1 : c >> 1; } return ~c; };
        std::string plain;
        for (int i = 0; i < 40; ++i) plain += "print('packed') ";
        const std::string packed("\x2b\x28\xca\xcc\x2b\xd1\x50\x2f\x48\x4c\xce\x4e\x4d\x51\xd7\x54\x28\x18\xe5\x8f\xf2\xe9\xc8\x07\x00", 25);
        const auto zip = [&](const std::vector<File>& files, const std::string& remark = "") {
            std::string out, list;
            const auto add = [](std::string& to, std::uint32_t n, int bytes) { for (; bytes--; n >>= 8) to += static_cast<char>(n); };
            for (const File& f : files) {
                const std::uint32_t at = static_cast<std::uint32_t>(out.size()), size = f.size ? f.size : static_cast<std::uint32_t>(f.data.size()), sum = f.wrong ? 1 : crc(f.method ? plain : f.data);
                add(out, 0x04034b50, 4), add(out, 20, 2), add(out, f.flags, 2), add(out, f.method, 2), add(out, 0, 4), add(out, sum, 4), add(out, static_cast<std::uint32_t>(f.data.size()), 4), add(out, size, 4), add(out, static_cast<std::uint32_t>(f.name.size()), 2), add(out, 0, 2);
                out += f.name + f.data;
                add(list, 0x02014b50, 4), add(list, 20, 2), add(list, 20, 2), add(list, f.flags, 2), add(list, f.method, 2), add(list, 0, 4), add(list, sum, 4), add(list, static_cast<std::uint32_t>(f.data.size()), 4), add(list, size, 4);
                add(list, static_cast<std::uint32_t>(f.name.size()), 2), add(list, 0, 2), add(list, 0, 2), add(list, 0, 2), add(list, 0, 2), add(list, f.attributes, 4), add(list, at, 4);
                list += f.name;
            }
            const auto at = static_cast<std::uint32_t>(out.size()), n = static_cast<std::uint32_t>(files.size());
            out += list;
            add(out, 0x06054b50, 4), add(out, 0, 4), add(out, n, 2), add(out, n, 2), add(out, static_cast<std::uint32_t>(list.size()), 4), add(out, at, 4), add(out, static_cast<std::uint32_t>(remark.size()), 2);
            return out + remark;
        };
        const auto unpack = [&](const std::string& bytes, const char* name = "Zip name") {
            std::error_code ignored;
            fs::remove_all(stage, ignored);
            put(root / "a.zip", bytes);
            const std::string error = unzip(root / "a.zip", stage / "files");
            put(stage / "result.json", "{\"name\": " + Json::quote(name) + ", \"error\": " + Json::quote(error) + "}");
            return error;
        };
        check(unpack(zip({{"a/", ""}, {"a\\b.lua", packed, 8, static_cast<std::uint32_t>(plain.size())}, {"\xE6\x88\xBF.txt", "x"}, {"empty", ""}, {"__MACOSX/a/._b", "?"}}, "a remark")).empty(), "install: unpacks");
        check(get(stage / "files/a/b.lua") == plain && get(stage / fs::path(L"files/\u623F.txt")) == "x" && fs::exists(stage / "files/empty") && !fs::exists(stage / "files/__MACOSX"), "install: with the right content and names");
        bool refused = true;
        for (const char* bad : {"../out.lua", "a/../../out.lua", "a\\..\\..\\out.lua", "/out.lua", "C:/out.lua", "C:out.lua", "a//b", "nul", "a/COM1.txt", "x.lua:y", "dot.", "a/ "}) {
            const bool no = !unpack(zip({{"main.lua", ""}, {bad, "evil"}})).empty() && !fs::exists(stage / "files");
            if (!no) std::printf("     not refused: %s\n", bad);
            refused &= no;
        }
        check(refused && !fs::exists(stage / "out.lua") && !fs::exists(root / "out.lua"), "install: no names that lead out of the folder, before anything is written");
        check(!unpack(zip({{"l", "target", 0, 0, 0, 0xA1FF0000}})).empty(), "install: no links");
        check(!unpack(zip({{"a.lua", "1"}, {"A.lua", "2"}})).empty(), "install: nothing twice");
        check(!unpack(zip({{"a.lua", "1", 0, 0, 1}})).empty() && !unpack(zip({{"a.lua", "1", 12}})).empty(), "install: no passwords and other methods");
        check(!unpack(zip({{"a.lua", "1", 0, 0, 0, 0, true}})).empty(), "install: a wrong checksum");
        check(!unpack(zip({{"a.lua", packed, 8, 0x7FFFFFFF}})).empty() && !unpack(zip({{"a.lua", packed, 8, 100}})).empty() && !unpack(zip({{"a.lua", packed, 8, 700}})).empty(), "install: a wrong size");
        check(!unpack("").empty() && !unpack("PK is not enough for a zip, whatever it says").empty(), "install: no zip");
        const std::string whole = zip({{"main.lua", "x = 1"}, {"b.lua", packed, 8, static_cast<std::uint32_t>(plain.size())}});
        for (std::size_t i = 0; i < whole.size(); ++i) unpack(whole.substr(0, i));
        for (std::size_t i = 0; i < whole.size(); ++i) { std::string b = whole; b[i] = static_cast<char>(b[i] ^ 0xFF); unpack(b); }
        check(!fs::exists(root / "out.lua"), "install: damaged zips do no harm");

        // ---- packing, and back ----
        {
            const fs::path from = root / fs::path(L"\u623F \u5B50"), to = root / "made.zip";
            std::string noise, big;
            std::uint32_t seed = 1;
            const auto random = [&] { return seed = seed * 1664525 + 1013904223, seed >> 16; };
            for (int i = 0; i < 100000; ++i) noise += static_cast<char>(random());
            for (int i = 0; i < 40000; ++i) big += i % 50 ? "vertex " + std::to_string(random() % 1000) : std::string(random() % 600, static_cast<char>(random()));
            big += noise.substr(0, 40000) + noise.substr(0, 40000);  // farther away than deflate can look
            const std::vector<std::pair<fs::path, std::string>> parts = {{"main.lua", plain}, {"mod.json", "{}"}, {"assets/noise", noise}, {"assets/deep/big", big}, {fs::path(L"assets/\u56FE.txt"), "x"}, {"empty", ""}, {"ab", "ab"}, {"same", std::string(1000, 'a')}, {"far", noise.substr(0, 32768) + noise.substr(0, 300)}};
            for (const auto& [name, data] : parts) put(from / name, data);
            put(from / ".git/config", "secret"), put(from / "hidden.txt", "?"), put(from / ".note", "?");
            SetFileAttributesW((from / "hidden.txt").c_str(), FILE_ATTRIBUTE_HIDDEN);
            const std::string error = make_zip(from, to);
            check(error.empty() && fs::file_size(to) < big.size() * 2 / 3 + noise.size() * 3, "install: a mod is packed, and smaller");
            std::error_code ignored;
            fs::remove_all(stage, ignored);
            bool same = unzip(to, stage / "files").empty();
            for (const auto& [name, data] : parts) same &= fs::exists(stage / "files" / from.filename() / name) && get(stage / "files" / from.filename() / name) == data;
            check(same, "install: and unpacked it is the same");
            std::size_t count = 0;
            for (const auto& e : fs::recursive_directory_iterator(stage / "files")) count += e.is_regular_file();
            check(count == parts.size(), "install: without what is hidden");
            check(make_zip(from, from / "own.zip").empty() && make_zip(from, from / "own.zip").empty() && unpack(get(from / "own.zip")).empty() && !fs::exists(stage / "files" / from.filename() / "own.zip"), "install: a zip within the mod does not have itself in it");
            check(!make_zip(from, root / "no such folder" / "a.zip").empty(), "install: a place that cannot be written");
            const std::string made = get(to);
            check(!make_zip(root / "nothing", to).empty() && get(to) == made && !fs::exists(root / "made.zip.new"), "install: an error leaves the former zip");
            fs::copy_file(to, fs::path("build/log/made.zip"), fs::copy_options::overwrite_existing, ignored);
        }

        // ---- into the mods ----
        std::vector<fs::path> gone;
        bool bin = true;
        ScriptHost h(rt, root / "scripts", [&](const fs::path& p) { if (!bin) return false; gone.push_back(p); std::error_code e; return fs::remove_all(p, e) > 0; }, memory);
        const auto look = [&] { std::promise<Offer> p; h.examine(stage, [&](Offer o) { p.set_value(std::move(o)); }); return p.get_future().get(); };
        const auto install = [&] { std::promise<std::string> p; h.install(stage, [&](std::string e) { p.set_value(std::move(e)); }); return p.get_future().get(); };
        const auto house = [](const char* version, const char* says) { return std::vector<File>{{"House-main/mod.json", std::string("{\"id\": \"house\", \"name\": \"My house\", \"version\": \"") + version + "\", \"depends\": {\"tools\": \">=2\"}}"}, {"House-main/main.lua", std::string("function onEnable() print('") + says + "', Lens.config({n = 1}).n) end function onDisable() print('OFF') end"}, {"House-main/assets/a.txt", version}, {"README.md", "hi"}}; };
        unpack(zip({{"x/main.lua", ""}, {"y/main.lua", ""}}));
        check(!look().error.empty(), "install: two mods in one zip are not guessed");
        unpack(zip({{"readme.txt", ""}}));
        check(!look().error.empty() && !install().empty() && !fs::exists(root / "mods" / "files"), "install: a zip without a mod");
        unpack(zip({{"mod.json", "{\"name\": 5}"}, {"main.lua", ""}}));
        check(!look().error.empty(), "install: a mod with a mistake");
        unpack("broken");
        check(!look().error.empty(), "install: the error of the zip is handed on");
        h.drop(stage);
        check(until([&] { return !fs::exists(root / "mods.new"); }), "install: nothing is left after a drop");

        unpack(zip(house("1.0", "ONE")));
        Offer o = look();
        check(o.error.empty() && o.mod->name == "My house" && o.mod->folder == "House-main" && o.replaces.empty() && o.fits && o.misses.size() == 1 && o.misses[0].find("tools >=2") == 0, "install: what is in it, and what it misses");
        check(!fs::exists(root / "mods" / "House-main"), "install: not there before the user agrees");
        const std::string file = "../mods/House-main/main.lua";
        check(install().empty() && until([&] { return !info(h, file.c_str()).file.empty(); }) && !info(h, file.c_str()).wanted && !fs::exists(root / "mods.new"), "install: there, and not on");
        check(get(root / "mods/House-main/assets/a.txt") == "1.0", "install: with its files");
        unpack(zip({{"mod.json", "{\"id\": \"tools\", \"version\": \"2.1\"}"}, {"main.lua", "print('TOOLS')"}}), "Tools 2.1.");
        check(look().mod->folder == "Tools 2.1" && install().empty(), "install: files right in the zip get its name");
        until([&] { return !info(h, "../mods/Tools 2.1/main.lua").file.empty(); });
        h.start(file);
        check(rt.wait("ONE 1"), "install: runs");
        fs::rename(root / "mods/House-main", root / "mods/Renamed");
        const std::string renamed = "../mods/Renamed/main.lua";
        check(until([&] { return info(h, renamed.c_str()).state == S::Running; }), "install: the user gives the folder another name");

        unpack(zip(house("1.1", "TWO")));
        o = look();
        check(o.replaces == renamed && o.version == "1.0" && o.mod->version == "1.1" && o.mod->folder == "Renamed" && o.misses.empty(), "install: a newer version is recognised by its id");
        { std::lock_guard lock(rt.mutex); rt.lines.clear(); }
        put(root / "mods/Renamed/assets/mine.txt", "changed");
        check(install().empty() && rt.wait("TWO 1") && rt.logged("OFF"), "install: takes the place of the running one, which stops first");
        Sleep(700);
        { std::lock_guard lock(rt.mutex); check(std::count_if(rt.lines.begin(), rt.lines.end(), [](const std::string& l) { return l.find("TWO 1") != std::string::npos; }) == 1, "install: and starts only once"); }
        check(gone.size() == 1 && !fs::exists(root / "mods/House-main") && !fs::exists(root / "mods/Renamed/assets/mine.txt") && get(root / "mods/Renamed/assets/a.txt") == "1.1", "install: the old files go to the recycle bin");
        const auto on = settings::read(memory).texts_of("mods");
        check(std::find(on.begin(), on.end(), "house") != on.end(), "install: it stays on");

        // ---- a file of the old one is in use ----
        {
            std::ifstream open(root / "mods/Renamed/assets/a.txt");
            unpack(zip(house("1.2", "THREE")));
            check(!install().empty() && get(root / "mods/Renamed/mod.json").find("1.1") != std::string::npos, "install: a file in use: the old one stays whole");
            check(until([&] { return info(h, renamed.c_str()).state == S::Running; }), "install: and runs again");
        }
        bin = false;
        check(install().empty() && rt.wait("THREE") && rt.wait("could not be moved to the recycle bin") && fs::exists(stage / "old/Renamed/main.lua"), "install: a second try; without a recycle bin the old one is kept");
        h.drop(stage);
        look();
        check(fs::exists(stage / "old/Renamed/main.lua"), "install: also when cleaning up");
        fs::remove_all(root / "mods.new");
        bin = true;

        // ---- the same name, but another mod ----
        unpack(zip({{"Renamed/mod.json", "{\"id\": \"other\", \"games\": [\"Some other game\"]}"}, {"Renamed/main.lua", ""}}));
        o = look();
        check(o.replaces.empty() && o.mod->folder == "Renamed 2" && !o.fits, "install: another mod with the same folder gets a new one");
        unpack(zip({{"Old/main.lua", "print('without id')"}}));
        install();
        until([&] { return !info(h, "../mods/Old/main.lua").file.empty(); });
        unpack(zip({{"old/mod.json", "{\"id\": \"old-one\"}"}, {"old/main.lua", ""}}));
        o = look();
        check(o.replaces == "../mods/Old/main.lua" && o.mod->folder == "Old", "install: one from before it had an id");
        check(h.shutdown(), "install: clean shutdown");
    }
    if (all || group == "depends") {
        using namespace script;
        namespace fs = std::filesystem;
        const auto order = [](const char* a, const char* b) { const int o = compare_versions(a, b); return o < 0 ? '<' : o > 0 ? '>' : '='; };
        check(order("1.2", "1.10") == '<' && order("1.2", "1.2.0") == '=' && order("2", "1.9.9") == '>' && order("1.2-beta", "1.2") == '<' && order("1.2-a", "1.2-b") == '<' && order("1.2+x", "1.2") == '=' && order("", "") == '=', "depends: versions in order");
        const auto allows = [](const char* rule, const char* v) { return Need{"x", rule}.allows(v); };
        check(allows("*", "") && !allows(">=1", "") && allows(">=1.2 <2", "1.10") && !allows(">=1.2 <2", "2.0") && allows("1.2", "1.2.0") && !allows("=1.2", "1.3") && allows("<=1", "1") && !allows(">1", "1"), "depends: conditions");

        const fs::path root = g_folder / "needs", memory = root / "game.json";
        fs::create_directories(root / "scripts" / "lib");
        const auto put = [&](const fs::path& file, const std::string& text) { fs::create_directories((root / file).parent_path()); std::ofstream(root / file, std::ios::binary) << text; };
        const auto until = [](auto f) { for (int i = 0; i < 2000; ++i, Sleep(10)) if (f()) return true; return false; };
        const auto clear = [&] { std::lock_guard lock(rt.mutex); rt.lines.clear(); };
        const auto at = [&](const std::string& text) { std::lock_guard lock(rt.mutex); for (std::size_t i = 0; i < rt.lines.size(); ++i) if (rt.lines[i].find(text) != std::string::npos) return static_cast<int>(i); return -1; };
        const auto on = [&](const std::string& id) { const auto l = settings::read(memory).texts_of("mods"); return std::find(l.begin(), l.end(), id) != l.end(); };
        const std::string a = "../mods/A house/main.lua", b = "../mods/Base/main.lua", c = "../mods/Core/main.lua";
        // A needs base, which needs core. In the order of their names each would start too early.
        put("mods/A house/mod.json", "{\"id\": \"a-house\", \"depends\": {\"base\": \">=1.1\"}}");
        put("mods/A house/main.lua", "function onEnable() print('A on', require('tools'), require('deep'), require('mine')) end function onDisable() print('A off') end");
        put("mods/A house/lib/mine.lua", "return 'my own'");
        put("mods/Base/mod.json", "{\"id\": \"base\", \"name\": \"The base\", \"version\": \"1.0\", \"depends\": {\"core\": \"*\"}}");
        put("mods/Base/main.lua", "function onEnable() print('B on') end function onDisable() print('B off') end");
        put("mods/Base/lib/tools.lua", "return 'tools of B'");
        put("mods/Base/lib/mine.lua", "return 'not this one'");
        put("mods/Core/mod.json", "{\"id\": \"core\", \"games\": [\"Script Test\"]}");
        put("mods/Core/main.lua", "function onEnable() print('C on') end function onDisable() print('C off') end");
        put("mods/Core/lib/deep.lua", "return 'deep in C'");
        {
            ScriptHost h(rt, root / "scripts", [](const fs::path& p) { std::error_code e; return fs::remove_all(p, e) > 0; }, memory);
            const auto now = [&](const std::string& f) { return info(h, f.c_str()); };
            check(until([&] { return now(a).blocked.find("base >=1.1; there is 1.0") != std::string::npos; }), "depends: another version is told before it is on");
            check(now(b).blocked.empty() && now(b).mod->id == "base" && now(b).mod->folder == "Base", "depends: the id");
            h.start(a);
            check(rt.wait("It needs another version") && !rt.logged("A on"), "depends: it does not run then");
            check(until([&] { return now(c).state == S::Running && now(b).state == S::Running; }), "depends: what it needs is turned on, all the way down");
            clear();
            put("mods/Base/mod.json", "{\"id\": \"base\", \"name\": \"The base\", \"version\": \"1.2\", \"depends\": {\"core\": \"*\"}}");
            check(rt.wait("A on tools of B deep in C my own") && at("B on") >= 0 && at("B on") < at("A on"), "depends: runs once the version is right, with the modules of the others");
            check(on("a-house") && on("base") && on("core"), "depends: remembered by their ids");

            clear();
            put("mods/Core/main.lua", "function onEnable() print('C again') end function onDisable() print('C off') end");
            check(rt.wait("A on") && at("A off") < at("B off") && at("B off") < at("C off") && at("C off") < at("C again") && at("C again") < at("B on") && at("B on") < at("A on"), "depends: those above stop first and start again last");
            clear();
            put("mods/Core/main.lua", "x = = 1");
            check(rt.wait("Core/main.lua") && until([&] { return !now(c).error.empty(); }) && !rt.logged("off") && now(a).state == S::Running, "depends: a mistake in one stops nothing");
            put("mods/Core/main.lua", "function onEnable() print('C on') end function onDisable() print('C off') end");
            rt.wait("A on");

            clear();
            h.stop(b);
            check(rt.wait("It needs a mod that is off: The base") && rt.logged("B off") && at("A off") < at("B off") && now(a).wanted && now(a).state == S::Stopped && now(c).state == S::Running, "depends: turned off beneath it");
            h.start(b);
            check(rt.wait("A on") && now(a).blocked.empty(), "depends: back again");

            clear();
            put("mods/Second/mod.json", "{\"id\": \"base\", \"version\": \"2\"}");
            put("mods/Second/main.lua", "print('second')");
            check(rt.wait("the same id, so neither runs. Remove one: Base, Second") && until([&] { return now(b).state == S::Stopped && now(a).state == S::Stopped; }), "depends: two with one id");
            fs::remove_all(root / "mods" / "Second");
            check(rt.wait("A on") && !rt.logged("second"), "depends: until one is gone");

            clear();
            put("mods/Core/mod.json", "{\"id\": \"core\", \"depends\": {\"a-house\": \"*\"}}");
            check(rt.wait("none can be the first") && until([&] { return now(a).state == S::Stopped && now(b).state == S::Stopped && now(c).state == S::Stopped; }), "depends: in a circle");
            put("mods/Core/mod.json", "{\"id\": \"core\"}");
            check(until([&] { return now(a).state == S::Running; }), "depends: no longer");

            clear();
            put("mods/Base/mod.json", "{\"id\": \"Base!\"}");
            check(rt.wait("id may only have small letters") && now(b).mod->id == "base" && until([&] { return now(b).state == S::Running && now(a).state == S::Running; }) && !rt.logged("off"), "depends: a mistake in mod.json leaves the old one running");
            put("mods/Base/mod.json", "{\"id\": \"base\", \"depends\": [\"core\"]}");
            check(rt.wait("depends looks like"), "depends: written in a wrong way");
            put("mods/Base/mod.json", "{\"id\": \"base\", \"version\": \"1.5\", \"depends\": {\"core\": \"*\"}}");
            check(until([&] { return now(b).mod->version == "1.5" && now(a).state == S::Running; }), "depends: right again");
            Sleep(300);
            clear();
            check(h.shutdown() && at("A off") >= 0 && at("A off") < at("B off") && at("B off") < at("C off"), "depends: stopped in turn at the end");
        }
        clear();
        // At the start of a game, and with what was kept while the mods had no ids.
        settings::update(memory, [](Json& j) { j.erase("trial"); j.at("mods") = Json::of(std::vector<std::string>{"A house", "base", "core"}); j.at("options").at("A house").at("x") = Json::of("old"); });
        put("mods/A house/main.lua", "function onEnable() print('A on', Lens.config({ x = 'new' }).x) end");
        put("mods/Core/main.lua", "function onEnable() local t = os.clock() while os.clock() - t < 0.5 do end print('C on') end");
        {
            ScriptHost h(rt, root / "scripts", [](const fs::path& p) { std::error_code e; return fs::remove_all(p, e) > 0; }, memory);
            h.start_remembered();
            check(until([&] { return h.settled(); }) && rt.logged("A on old"), "depends: settled only when the last one runs, and old settings are found");
            check(on("a-house") && !on("A house") && settings::read(memory).find("options")->find("a-house") && !settings::read(memory).find("options")->find("A house"), "depends: moved to the id");
            clear();
            h.remove(c);
            check(rt.wait("It needs a mod that is not there: core") && rt.wait("It needs a mod that does not run"), "depends: one that is gone");
            h.shutdown();
        }
        ScriptHost h(rt, root / "scripts", {}, memory);
        std::string file;
        h.create_mod("My New Mod 2", file);
        check(until([&] { return info(h, "../mods/My New Mod 2/main.lua").mod != nullptr; }) && info(h, "../mods/My New Mod 2/main.lua").mod->id == "my-new-mod-2" && info(h, "../mods/My New Mod 2/main.lua").mod->error.empty(), "depends: a new mod has an id");
        const auto own = [&](const char* json) {
            fs::create_directories(root / "own");
            std::ofstream(root / "own/mod.json", std::ios::binary) << json;
            return read_mod(root / "own", {"main.lua"});
        };
        check(own("{\"depends\": {\"ludolens\": \">=0.1\"}}").error.empty() && own("{\"depends\": {\"ludolens\": \">=0.1\"}}").needs.empty(), "depends: this version of LudoLens");
        check(own("{\"depends\": {\"ludolens\": \">=999\"}}").error.find("another version of LudoLens: >=999") != std::string::npos, "depends: a newer LudoLens");
        check(own("{\"id\": \"ludolens\"}").error.find("stands for LudoLens itself") != std::string::npos, "depends: its id is taken");
        h.create_mod("\u5c0f\u5c4b", file);
        check(until([&] { return info(h, "../mods/\u5c0f\u5c4b/main.lua").mod != nullptr; }) && info(h, "../mods/\u5c0f\u5c4b/main.lua").mod->error.empty(), "depends: also without letters for one");
        h.shutdown();
    }
    if (all || group == "mods") {
        using namespace script;
        namespace fs = std::filesystem;
        const auto broken_at = [](const char* s) { Json j; return Json::parse(s, j); };
        Json j;
        check(!Json::parse("{ // why\n \"a\": [1, -2.5e1, true, null, ], \"b\": \"x\\n\\u00e9\\ud83d\\ude00\\\"\", }", j) && j.find("a")->items.size() == 4 && j.find("a")->items[1].number == -25 && j.find("b")->text == "x\n\xC3\xA9\xF0\x9F\x98\x80\"", "json: values, comments and spare commas");
        check(broken_at("{\n\"a\": 1\n\"b\": 2}") == 3 && broken_at("") == 1 && broken_at("{} x") == 1 && broken_at("[\"a") == 1 && broken_at("{\"a\" 1}") == 1 && broken_at(std::string(100000, '[').c_str()) == 1, "json: mistakes, with their line");
        Json back;
        check(!Json::parse(Json::quote("a\"b\\c\n\xE5\xB1\x8B"), back) && back.text == "a\"b\\c\n\xE5\xB1\x8B", "json: what is written can be read");

        {
            const fs::path file = g_folder / "s" / "settings.json";
            const auto text = [&] { std::string t; read_file(file, t); return t; };
            check(settings::read(file).fields.empty() && settings::update(file, [](Json&) {}) && !fs::exists(file), "settings: no file, nothing to write");
            settings::update(file, [](Json& j) { j.at("name") = Json::of("a \"b\"\t\u5c4b"); j.at("n") = Json(); j.at("n").kind = Json::Kind::Number; j.at("n").number = 1.5; j.at("in").at("yes") = Json::of(true); j.put("list", Json::of(std::vector<std::string>{"x", "y"})); j.put("none", Json::of("")); });
            check(text() == "{\n  \"name\": \"a \\\"b\\\"\\t\u5c4b\",\n  \"n\": 1.5,\n  \"in\": {\n    \"yes\": true\n  },\n  \"list\": [\n    \"x\",\n    \"y\"\n  ]\n}\n", "settings: how they are written");
            const Json again = settings::read(file);
            check(again.text_of("name") == "a \"b\"\t\u5c4b" && again.texts_of("list").size() == 2 && again.text_of("list").empty() && again.texts_of("name").empty(), "settings: read back");
            std::ofstream(file, std::ios::binary) << "{\n  \"mine\": 1\n  oops\n}";
            int line = 0;
            settings::read(file, &line);
            check(line == 3 && settings::update(file, [](Json& k) { k.at("a") = Json::of("b"); }) && settings::read(file).text_of("a") == "b", "settings: one with a mistake");
            fs::path broken = file; broken += ".broken";
            std::string kept;
            check(read_file(broken, kept) && kept.find("oops") != std::string::npos, "settings: which is kept aside");
            std::vector<std::thread> many;
            std::atomic<int> refused{0};
            for (int t = 0; t < 4; ++t) many.emplace_back([&, t] { for (int i = 0; i < 25; ++i) refused += !settings::update(file, [&](Json& k) { k.at(std::to_string(t * 100 + i)) = Json::of(true); }); });
            for (auto& t : many) t.join();
            check(!refused && settings::read(file).fields.size() == 101, "settings: several at once lose nothing");
        }

        // The host above has no memory. This one has a folder of its own, so that its mods folder is not shared with other groups.
        const fs::path root = g_folder / "root", mods = root / "mods", memory = root / "config" / "game.json";
        fs::create_directories(root / "scripts" / "lib");
        const auto put = [&](const fs::path& file, const std::string& text) { fs::create_directories((root / file).parent_path()); std::ofstream(root / file, std::ios::binary) << text; };
        const auto discard = [](const fs::path& p) { std::error_code e; return fs::remove_all(p, e) > 0; };
        const auto on = [&](const char* what, const std::string& id) { const auto all = settings::read(memory).texts_of(what); return std::find(all.begin(), all.end(), id) != all.end(); };
        const auto trial = [&] { return settings::on_trial(settings::read(memory), "scripts"); };
        const auto nothing = [&] { const Json all = settings::read(memory); return !all.find("mods") && !all.find("scripts") && all.text_of("theirs") == "kept"; };
        const auto mod_of = [](ScriptHost& h, const std::string& id) { for (const auto& s : h.list()) if (s.mod && (s.mod->id == id || s.mod->folder == id)) return s; return ScriptInfo{}; };
        const auto until = [](auto f) { for (int i = 0; i < 2000; ++i, Sleep(10)) if (f()) return true; return false; };
        const std::string house = "../mods/\u5c0f\u5c4b/main.lua";
        put("scripts/lib/shared.lua", "return 'shared'");
        put("scripts/lib/part.lua", "return 'the wrong part'");
        put(L"mods/\u5c0f\u5c4b/mod.json", "{\"name\": \"My House\", \"version\": \"1.2\", \"author\": \"me\", \"games\": [\"Script Test\"], \"later\": {}}");
        put(L"mods/\u5c0f\u5c4b/main.lua", "function onEnable() print('house', require('part'), require('shared'), Lens.assets:match('/mods/.*')) end function onDisable() print('house off') end");
        put(L"mods/\u5c0f\u5c4b/lib/part.lua", "return 'part 1'");
        put(L"mods/\u5c0f\u5c4b/assets/ignored.lua", "x = = 1");
        put("mods/plain/main.lua", "print('plain', Lens.assets:match('/mods/plain/assets$') ~= nil)");
        put("mods/other/mod.json", "{\"games\": \"Another Game\"}");
        put("mods/other/main.lua", "print('should not run')");
        put("mods/bad/mod.json", "{\n  \"name\": \"Bad\n}");
        put("mods/bad/main.lua", "print('should not run')");
        put("mods/empty/readme.txt", "");
        {
            ScriptHost h(rt, root / "scripts", discard, memory);
            check(until([&] { return mod_of(h, "plain").mod && mod_of(h, "empty").mod; }), "mods: found next to the scripts");
            const auto mod = mod_of(h, "\u5c0f\u5c4b").mod;
            check(mod && mod->name == "My House" && mod->version == "1.2" && mod->author == "me" && mod->error.empty() && mod->files == std::vector<std::string>{"lib/part.lua", "main.lua"}, "mods: mod.json is read");
            check(h.list().size() == 5, "mods: only their main scripts are listed");
            check(mod_of(h, "plain").mod->name == "plain" && mod_of(h, "plain").file == "../mods/plain/main.lua", "mods: mod.json may be missing");
            check(mod_of(h, "bad").mod->error.find("2") != std::string::npos && !mod_of(h, "empty").mod->error.empty(), "mods: mistakes are told");
            h.start(house);
            check(rt.wait("mods/\u5c0f\u5c4b/main.lua] house part 1 shared /mods/\u5c0f\u5c4b/assets"), "mods: own modules come first, then the shared ones; own assets");
            h.start("../mods/plain/main.lua");
            check(rt.wait("plain true"), "mods: own assets, without mod.json");
            h.start("../mods/other/main.lua"); h.start("../mods/bad/main.lua");
            check(reaches(h, "../mods/bad/main.lua", S::Failed), "mods: one with a mistake does not run");
            put(L"mods/\u5c0f\u5c4b/lib/part.lua", "return 'part two'");
            check(rt.wait("house part two") && rt.logged("house off"), "mods: a change to a module loads it again");
            check(!rt.logged("should not run") && !info(h, "../mods/other/main.lua").wanted, "mods: one for another game does not run");
            put("mods/bad/mod.json", "{\"main\": \"go.lua\"}");
            put("mods/bad/go.lua", "print('go')");
            fs::remove(mods / "bad" / "main.lua");
            check(rt.wait("bad/go.lua] go") && until([&] { return h.list().size() == 5; }), "mods: another main script takes over");
            std::string file;
            check(h.create_mod("a/b", file) != "" && h.create_mod("plain", file) != "" && h.create_mod("New one", file).empty() && file == "../mods/New one/main.lua", "mods: a new one is made");
            check(until([&] { return mod_of(h, "New one").mod != nullptr; }) && mod_of(h, "New one").mod->error.empty() && !mod_of(h, "New one").mod->games.empty() && fs::is_directory(mods / "New one" / "assets"), "mods: with all it needs");
            h.start(file);
            check(rt.wait("The files of this mod are in "), "mods: which runs");
            h.remove(file);
            check(until([&] { return !mod_of(h, "New one").mod; }) && !fs::exists(mods / "New one"), "mods: deleted as a whole");
            h.stop("../mods/plain/main.lua");
            reaches(h, "../mods/plain/main.lua", S::Stopped);
            check(h.shutdown(), "mods: clean shutdown");
        }
        check(on("mods", "\u5c0f\u5c4b") && !on("mods", "plain") && !on("mods", "New one") && !trial(), "mods: which are on is written down");
        settings::update(memory, [](Json& j) { j.at("theirs") = Json::of("kept"); });
        const auto clear = [&] { std::lock_guard lock(rt.mutex); rt.lines.clear(); };
        clear();
        {
            ScriptHost h(rt, root / "scripts", discard, memory);
            h.start_remembered();
            check(rt.wait("house part two") && rt.logged("My House") && !rt.logged("plain"), "mods: those that were on start by themselves");
            check(trial() && settings::read(memory).text_of("theirs") == "kept", "mods: on trial at first, and other settings are left alone");
            fs::copy_file(memory, root / "crash.json", fs::copy_options::overwrite_existing);
            h.shutdown();
        }
        check(!trial(), "mods: the trial ends with the panel");
        fs::copy_file(root / "crash.json", memory, fs::copy_options::overwrite_existing);  // as if the game had crashed
        clear();
        {
            ScriptHost h(rt, root / "scripts", discard, memory);
            h.start_remembered();
            check(rt.wait("so they are off now: ") && rt.logged("My House"), "mods: off after a crash, and told so");
            Sleep(500);
            check(!rt.logged("house part") && !mod_of(h, "\u5c0f\u5c4b").wanted, "mods: none of them runs then");
            h.shutdown();
        }
        check(nothing(), "mods: nor the next time");
        clear();
        {  // at the very start of a game: a mod that looks for something too early gets a second chance
            const fs::path late = root / "mods" / "late";
            fs::create_directories(late);
            std::ofstream(late / "main.lua") << "local seen = Lens.assets .. '/../seen'\nlocal f = io.open(seen)\nif not f then io.open(seen, 'w'):close() error('too early') end\nf:close() print('late is here')\n";
            settings::update(memory, [](Json& j) { j.at("mods") = Json::of(std::vector<std::string>{"late"}); });
            ScriptHost h(rt, root / "scripts", discard, memory);
            Sleep(400);
            check(!h.settled(), "mods: not settled before they were started");
            h.start_remembered();
            bool settled = false;
            for (int i = 0; i < 300 && !settled; ++i, Sleep(10)) settled = h.settled();
            check(settled && rt.logged("too early") && mod_of(h, "late").state == ScriptInfo::State::Failed, "mods: settled when the last one has failed");
            Sleep(500);
            check(!rt.logged("late is here"), "mods: a failed one is not started over and over");
            h.retry_failed();
            check(rt.wait("late is here"), "mods: started again on request");
            h.shutdown();
            fs::remove_all(late);
            settings::update(memory, [](Json& j) { j.erase("mods"); });
        }
        clear();
        {  // scripts are remembered like mods, by their path
            put("scripts/General/one.lua", "function onEnable() print('one is on') end");
            put("scripts/two.lua", "print('two is on')");
            const std::string one = "General/one.lua", two = "two.lua";
            {
                ScriptHost h(rt, root / "scripts", discard, memory);
                h.start("two.lua");
                check(rt.wait("two is on") && nothing(), "scripts: not remembered by a self-test, which never asks for the last ones");
                h.start_remembered();
                h.stop("two.lua");
                h.start("one.lua");
                check(rt.wait("one is on") && until([&] { return on("scripts", one); }), "scripts: remembered");
                h.start("two.lua");
                check(until([&] { return on("scripts", two); }), "scripts: several");
                h.stop("two.lua");
                check(until([&] { return !on("scripts", two); }), "scripts: forgotten when unticked");
                h.shutdown();
            }
            check(on("scripts", one) && !on("scripts", two) && !trial(), "scripts: kept when the panel goes");
            clear();
            {
                ScriptHost h(rt, root / "scripts", discard, memory);
                h.start_remembered();
                check(until([&] { return h.settled(); }) && rt.logged("one is on") && rt.logged("Scripts that are on: General/one.lua") && !rt.logged("two is on"), "scripts: running when settled");
                check(info(h, "General/one.lua").wanted && trial(), "scripts: ticked, and on trial");
                fs::copy_file(memory, root / "crash.json", fs::copy_options::overwrite_existing);
                clear();
                fs::remove(root / "scripts/General/one.lua");
                check(until([&] { return h.list().size() && info(h, "General/one.lua").file.empty(); }), "scripts: its file is gone");
                put("scripts/General/one.lua", "function onEnable() print('one is back') end");
                check(rt.wait("one is back"), "scripts: goes on when its file is replaced");
                h.shutdown();
            }
            fs::copy_file(root / "crash.json", memory, fs::copy_options::overwrite_existing);
            clear();
            {
                ScriptHost h(rt, root / "scripts", discard, memory);
                h.start_remembered();
                check(rt.wait("so they are off now: General/one.lua"), "scripts: off after a crash, and told so");
                Sleep(400);
                check(!rt.logged("one is back"), "scripts: does not run then");
                h.start("General/one.lua");
                rt.wait("one is back");
                h.remove("General/one.lua");
                check(until(nothing), "scripts: forgotten when deleted");
                h.shutdown();
            }
            fs::remove(root / "scripts/two.lua");
        }

        bool good = true;
        int count = 0;
        for (const auto& folder : fs::directory_iterator(MODS)) {
            std::vector<std::string> files;
            for (const auto& e : fs::recursive_directory_iterator(folder.path())) {
                const std::string name = slashed(e.path().lexically_relative(folder.path()));
                if (!ScriptHost::is_script(name)) continue;
                std::string source;
                good &= read_file(e.path(), source) && !description(source).empty() && check_lua(name, source).empty();
                files.push_back(name);
            }
            const Mod mod = read_mod(folder.path(), files);
            if (!mod.error.empty()) std::printf("     %s\n", mod.error.c_str());
            good &= mod.error.empty() && !mod.about.empty();
            ++count;
        }
        check(good && count, "shipped mods: complete, and can be parsed");
    }
    if (all || group == "ai") {
        namespace fs = std::filesystem;
        const std::string odd = std::string("a\x80\xC3(\xED\xA0\x80\xE5\xB1\x8B") + "\xF0\x9F";
        check(ai::clean(odd) == "a\xEF\xBF\xBD\xEF\xBF\xBD(\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD\xE5\xB1\x8B\xEF\xBF\xBD\xEF\xBF\xBD", "broken UTF-8 is mended");
        Json tabs;
        check(!Json::parse(Json::quote("a\tb\r\n"), tabs) && tabs.text == "a\tb\r\n", "json keeps tabs and returns");
        const fs::path root = g_folder / "ai", memory = root / "ai.txt";
        const auto put = [&](const fs::path& file, const std::string& text) { fs::create_directories((root / file).parent_path()); std::ofstream(root / file, std::ios::binary) << text; };
        put("scripts/lib/shared.lua", "-- A module\nreturn 'shared'\n");
        put("scripts/General/one.lua", "print('one runs')");
        put("docs/scripting.md", "# Title\nfirst\nsecond\nthird\n");
        put("docs/scripting.zh-CN.md", "# \xE5\xB1\x8B\nsecond\n");
        put("secret.txt", "secret");
        LogTap tap(rt);
        script::ScriptHost other(rt, root / "scripts", [](const fs::path&) { return false; });
        const auto walk = [](const SceneRequest&) { SceneTree t; t.done = true; return t; };
        const auto make = [&] { return std::make_unique<AiLink>(rt, other, tap, AiTools::Tree{walk, [](const ObjectPtr&) { return std::vector<ObjectPtr>{}; }}, memory, std::make_shared<FakeAssets>(rt, std::vector<ObjectPtr>{rt.object(&rt.player).object, rt.object(&rt.other).object})); };
        const std::wstring name = std::wstring(L"\\\\.\\pipe\\") + ai::kPipe + std::to_wstring(GetCurrentProcessId());
        const auto open = [&] {
            for (int i = 0; i < 100; ++i, Sleep(10))
                if (const HANDLE h = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr); h != INVALID_HANDLE_VALUE || GetLastError() == ERROR_FILE_NOT_FOUND) return h;
            return INVALID_HANDLE_VALUE;
        };
        const auto talk = [](HANDLE pipe, const std::string& line) {
            DWORD n = 0;
            WriteFile(pipe, line.data(), static_cast<DWORD>(line.size()), &n, nullptr);
            std::string reply;
            for (char c = 0; c != '\n' && ReadFile(pipe, &c, 1, &n, nullptr) && n;) reply += c;
            return reply;
        };
        auto link = make();
        check(!link->on() && open() == INVALID_HANDLE_VALUE, "off at first, and nothing to connect to");
        link->turn(true);
        const HANDLE pipe = open();
        check(link->on() && link->error().empty() && pipe != INVALID_HANDLE_VALUE, "turned on, it can be reached");
        std::string said, pixels;
        bool failed = false;
        const auto ask = [&](const std::string& tool, const std::string& arguments) {
            Json j;
            const std::string reply = talk(pipe, "{\"tool\": \"" + tool + "\", \"arguments\": " + arguments + "}\n");
            said.clear(); pixels.clear(); failed = true;
            if (reply.empty() || Json::parse(reply, j) || !j.find("text") || !j.find("error")) { std::printf("     answer: %s\n", reply.c_str()); return false; }
            said = j.find("text")->text; failed = j.find("error")->truth;
            if (const Json* p = j.find("pixels")) pixels = ai::from_base64(p->text);
            return !failed;
        };
        const auto has = [&](const char* text) { if (said.find(text) != said.npos) return true; std::printf("     said: %s\n", said.c_str()); return false; };
        check(ask("status", "{}") && has("The game answers: yes") && has("none for this game"), "status");
        check(ask("search", "{\"text\": \"play\"}") && has("Game.Player") && ask("search", "{\"text\": \"zzz\"}") && has("Nothing found"), "search for classes");
        check(ask("describe_class", "{\"name\": \"Game.Player\"}") && has("health") && has("Split(System.Int32 amount, out ") && !ask("describe_class", "{\"name\": \"No.Such\"}") && has("There is no class"), "describe a class");
        check(ask("find_objects", "{\"class\": \"Game.Player\"}") && has("2 objects\n#1  player") && ask("find_objects", "{\"class\": \"Game.Player\"}") && has("#1  player"), "objects keep their number");
        bool same = true;
        for (const std::string& s : {std::string(), std::string("a"), std::string("ab\0", 3), std::string("\xFF\x00\x80\x7F", 4)}) same &= ai::from_base64(ai::base64(s)) == s;
        check(same && ai::base64("ab") == "YWI=", "base64 there and back");
        check(ask("find_assets", "{}") && has("4 assets\n") && has("not loaded  Hero shout   (AudioClip)\n    require('unity-assets').find('UnityEngine.AudioClip', 'Hero shout')"), "find all assets");
        check(ask("find_assets", "{\"text\": \"HERO red\"}") && has("1 assets\n#2  Red hero") && ask("find_assets", "{\"text\": \"hero\", \"loaded\": true}") && has("1 assets\n#2"), "find assets by words in any order, and only loaded ones");
        check(ask("find_assets", "{\"text\": \"atlas0\", \"kind\": \"textures\", \"limit\": 1}") && has("2 assets, the best 1") && has("one of 2 with this name") && has("view_asset"), "assets of the same name are told");
        check(!ask("find_assets", "{\"kind\": \"cars\"}") && has("textures, sounds") && !ask("find_assets", "{\"folder\": \"/Game\"}") && has("Unity") && ask("find_assets", "{\"text\": \"zzz\"}") && has("None of 4"), "kinds, folders and names that there are not");
        check(ask("view_asset", "{\"asset\": \"#1\"}") && has("Width: 2") && has("128 times as large") && has("in grey") && pixels.size() == 256 * 128 * 3 && pixels.substr(0, 3) == std::string("\0\0\xC8", 3) && pixels.substr(pixels.size() - 3) == "\x80\x80\x80", "look at an asset");
        check(!ask("view_asset", "{\"asset\": \"#2\"}") && has("no picture here") && pixels.empty() && !ask("view_asset", "{\"asset\": \"#99\"}") && !ask("view_asset", "{}"), "assets without a picture");
        rt.player = 77;
        check(ask("inspect", "{\"object\": \"#1\"}") && has("health : System.Int32 = 77") && !ask("inspect", "{\"object\": \"#99\"}"), "look into an object");
        check(ask("hierarchy", "{}") && has("Nothing found"), "the hierarchy");
        check(ask("run_lua", "{\"code\": \"1 + 1, 'x\\ty'\"}") && has("2 x\ty") && ask("run_lua", "{\"code\": \"kept = 5\"}") && has("wrote nothing") && ask("run_lua", "{\"code\": \"kept\"}") && has("5"), "run Lua");
        check(!ask("run_lua", "{\"code\": \"nothing.x = 1\"}") && has("ERROR") && !ask("run_lua", "{\"code\": \"x = = 1\"}") && has("ERROR"), "mistakes in Lua are told");
        check(!ask("run_lua", "{\"code\": \"while true do end\", \"seconds\": 1}") && has("did not end") && ask("run_lua", "{\"code\": \"kept\"}") && has("nil"), "endless Lua is stopped");
        check(ask("read_log", "{\"from\": \"scripts\", \"text\": \"[console] 5\"}") && has("[console] 5") && has("after = "), "read the log");
        check(!ask("write_file", "{\"path\": \"mods/New/main.lua\", \"content\": \"\"}") && has("no mod New"), "no files without a mod");
        check(ask("create_mod", "{\"name\": \"New\"}") && ask("write_file", "{\"path\": \"mods/New/main.lua\", \"content\": \"function onEnable() print('version', 1) end\\n\"}") && has("not on"), "make a mod");
        check(ask("set_running", "{\"path\": \"mods/New\"}") && has("is running") && has("version 1"), "start it");
        check(ask("edit_file", "{\"path\": \"mods/New/main.lua\", \"old_text\": \"1)\", \"new_text\": \"2)\"}") && has("is running") && has("version 2"), "change it while it runs");
        check(!ask("edit_file", "{\"path\": \"mods/New/main.lua\", \"old_text\": \"n\", \"new_text\": \"\"}") && has("more than once") && !ask("edit_file", "{\"path\": \"mods/New/main.lua\", \"old_text\": \"zzz\", \"new_text\": \"\"}") && has("not in"), "changes have to be clear");
        const bool kept = !ask("write_file", "{\"path\": \"mods/New/main.lua\", \"content\": \"x = = 1\"}") || has("previous version");
        check(kept && has("main.lua:1"), "a new version with a mistake: told, and the old one goes on");
        check(!ask("write_file", "{\"path\": \"mods/New/main.lua\", \"content\": \"error('broken at once')\"}") && has("failed") && has("broken at once"), "a version that fails");
        check(ask("write_file", "{\"path\": \"mods/New/main.lua\", \"content\": \"print('good again')\"}") && has("good again"), "and one that works after it");
        check(ask("set_running", "{\"path\": \"mods/New\", \"on\": false}") && has("stopped"), "stop it");
        check(ask("set_running", "{\"path\": \"scripts/General/one.lua\"}") && has("one runs") && ask("set_running", "{\"path\": \"scripts/General/one.lua\", \"on\": false}"), "start and stop a script");
        check(ask("write_file", "{\"path\": \"scripts/My Game/new.lua\", \"content\": \"print('script', 1)\"}") && has("not on") && ask("set_running", "{\"path\": \"scripts/My Game/new.lua\"}") && has("script 1"), "write a script in a new folder and start it");
        check(ask("edit_file", "{\"path\": \"scripts/My Game/new.lua\", \"old_text\": \"1)\", \"new_text\": \"2)\"}") && has("is running") && has("script 2"), "change the script while it runs");
        check(ask("write_file", "{\"path\": \"scripts/lib/extra.lua\", \"content\": \"return 1\"}") && has("a module") && ask("set_running", "{\"path\": \"scripts/My Game/new.lua\", \"on\": false}"), "write a module");
        bool shut = true;
        for (const char* path : {"mods/../secret.txt", "mods\\\\..\\\\secret.txt", "secret.txt", "C:/Windows/win.ini", "/mods/x", "mods/New/../../secret.txt", "", "docs/..", "mods/New/main.lua:x"}) shut &= !ask("read_file", std::string("{\"path\": \"") + path + "\"}");
        for (const char* path : {"mods/New/a.exe", "mods/New/a", "mods/a.lua", "scripts", "scripts/a.exe", "scripts/../a.lua", "assets/a.txt", "docs/scripting.md", "mods/New/../../a.lua", "mods/New/CON.lua:x", "mods/New/a.lua."}) shut &= !ask("write_file", std::string("{\"path\": \"") + path + "\", \"content\": \"x\"}");
        check(shut, "no way out of the folders");
        check(ask("read_file", "{\"path\": \"docs/scripting.md\", \"first\": 2, \"lines\": 2}") && has("first\nsecond\n(lines 2 to 3 of 4)"), "read a part of a file");
        check(ask("list_files", "{\"folder\": \"scripts\"}") && has("scripts/lib/shared.lua") && ask("search_files", "{\"text\": \"a module\"}") && has("scripts/lib/shared.lua:1: -- A module"), "list and search files");
        check(ask("search_files", "{\"text\": \"second\"}") && has("docs/scripting.md:3") && !has("zh-CN") && ask("search_files", "{\"text\": \"\xE5\xB1\x8B\"}") && has("docs/scripting.zh-CN.md:1"), "the translated page is only searched for what is not English");
        check(!ask("no_such", "{}") && !ask("read_file", "[]") && !ask("inspect", "{\"object\": true}"), "calls that make no sense");
        check(talk(pipe, "nonsense\n").find("makes no sense") != std::string::npos && ask("status", "{}"), "a message that is no JSON");
        const HANDLE second = open();
        check(second != INVALID_HANDLE_VALUE && talk(second, "{\"tool\": \"status\"}\n").find("fake") != std::string::npos, "a second client at the same time");
        CloseHandle(second);
        // Turned off in the middle of a call.
        DWORD n = 0;
        const std::string slow = "{\"tool\": \"read_log\", \"arguments\": {\"after\": 1000000, \"wait\": 30}}\n";
        WriteFile(pipe, slow.data(), static_cast<DWORD>(slow.size()), &n, nullptr);
        Sleep(50);
        const ULONGLONG began = GetTickCount64();
        link->turn(false);
        check(!link->on() && GetTickCount64() - began < 1500 && open() == INVALID_HANDLE_VALUE, "turned off at once, also during a call");
        CloseHandle(pipe);
        for (int i = 0; i < 50; ++i) link->turn(false), link->turn(true);  // ended before it has begun
        check(link->on(), "turned on and off quickly");
        link.reset();
        link = make();
        check(link->on(), "it remembers that it was on");
        link->turn(false);
        link = make();
        check(!link->on(), "and that it was off");
        if (group == "ai" && GetEnvironmentVariableW(L"LUDOLENS_AI_WAIT", nullptr, 0)) {  // for tests/mcp_test.py
            link->turn(true);
            on_main([] {  // something to take a picture of: green, with a red square in the corner
                const HWND w = main_thread::game_window();
                SetWindowPos(w, HWND_BOTTOM, 100, 100, 600, 400, SWP_NOACTIVATE | SWP_SHOWWINDOW);
                const HDC dc = GetDC(w);
                const RECT all{0, 0, 600, 400}, corner{0, 0, 100, 100};
                const HBRUSH green = CreateSolidBrush(RGB(0, 200, 0)), red = CreateSolidBrush(RGB(200, 0, 0));
                FillRect(dc, &all, green);
                FillRect(dc, &corner, red);
                DeleteObject(green); DeleteObject(red);
                ReleaseDC(w, dc);
                return 0;
            });
            std::printf("READY\n");
            std::getchar();
        }
        link.reset();
        check(other.shutdown(), "clean shutdown of the other host");
    }
    if (all || group == "chat") {
        using Kind = AiChat::Entry::Kind;
        using Outcome = AiChat::Entry::Outcome;
        wchar_t self[MAX_PATH];
        GetModuleFileNameW(nullptr, self, MAX_PATH);
        const auto prompts = g_folder / "a folder" / "ai";
        std::filesystem::create_directories(prompts);
        std::filesystem::copy_file(std::filesystem::path(PROMPTS) / "chat.md", prompts / "chat.md");
        AiChat chat((g_folder / "a folder" / "ludolens-mcp.exe").wstring());
        chat.use(AiKind::Claude, self, "");  // this program plays Claude Code, see fake_claude()
        std::uint64_t revision = 0;
        std::vector<AiChat::Entry> said;
        const auto until = [&](auto ready) {
            for (int i = 0; i < 1000; ++i, Sleep(5)) {
                chat.take(revision, said);
                if (ready()) return true;
            }
            for (const auto& e : said) std::printf("     %d %s | %s\n", static_cast<int>(e.kind), e.text.c_str(), e.detail.c_str());
            return false;
        };
        const auto idle = [&] { return !chat.busy(); };
        chat.send("arguments");
        check(until(idle) && said.size() == 2 && said[1].text == "good " + std::to_string(GetCurrentProcessId()), "the command line of Claude Code arrives whole");
        chat.send("say \"屋\"\n\\ back", "about #5", "Hero");
        check(chat.busy() && until([&] { return said.size() == 4 && said[3].text == "say "; }), "an answer shows while it is written");
        check(until(idle) && said.size() == 4 && said[3].kind == Kind::Ai && said[3].text == "say \"屋\"\n\\ back\n\n[about #5]" && said[2].detail == "Hero" && chat.state().model == "test-model", "the answer, with what was selected");
        chat.reset();
        check(until([&] { return said.empty(); }) && !chat.busy(), "a new chat");
        chat.send("tools");
        check(until(idle) && said.size() == 4 && said[1].kind == Kind::Tool && said[1].text == "search" && said[1].detail == "Hero" && said[1].outcome == Outcome::Good && said[2].text == "run_lua" && said[2].outcome == Outcome::Bad && said[3].text == "done", "tools and what came of them");
        chat.send("wait");
        check(until([&] { return said.back().text == "waiting"; }), "a long answer");
        chat.send("not now");
        chat.stop();
        check(until(idle) && said.back().kind == Kind::Note && said.size() == 7, "it can be stopped, and nothing is sent meanwhile");
        chat.send("hi");
        check(until(idle) && said.size() == 9 && said.back().text == "hi", "and goes on afterwards in the same program");
        chat.send("deaf");
        check(until([&] { return said.back().text == "waiting"; }), "one that does not listen");
        chat.stop();
        Sleep(50);
        check(chat.stopping(), "is asked first");
        chat.stop();
        check(!chat.busy() && until([&] { return said.back().kind == Kind::Note; }), "and ended when asked again");
        chat.send("past");
        check(until(idle) && said.back().text.find("User: hi\nYou: hi\nUser: deaf\n") != std::string::npos && said.back().text.find("You used run_lua, which failed: x\n") != std::string::npos, "then a new one starts, and is told what was said");
        chat.send("past");
        check(until(idle) && said.back().text == "nothing", "but only once");
        chat.send("die");
        check(until(idle) && said.back().kind == Kind::Error && said.back().text.find("out of cheese") != std::string::npos, "it tells why Claude Code has ended");
        chat.reset();
        chat.send("login");
        check(until(idle) && said.size() == 2 && said[1].kind == Kind::Error && said[1].text.find("Sign in") != std::string::npos && chat.state().signed_out, "signing in is explained, once");
        chat.send("wait");
        until([&] { return said.back().text == "waiting"; });
        const ULONGLONG from = GetTickCount64();
        chat.reset();
        check(GetTickCount64() - from < 1000, "ending it in the middle of an answer takes no time");
        AiChat none((g_folder / "a folder" / "y.exe").wstring());
        none.use(AiKind::Codex, L"C:\\no\\codex.exe", "");
        none.send("hi");
        revision = 0;
        none.take(revision, said);
        check(!none.busy() && said.size() == 2 && said[1].kind == Kind::Error, "a program that cannot be started");
        std::ofstream(prompts / "chat.md", std::ios::trunc) << " \n";
        none.use(AiKind::Claude, self, "");
        none.reset();
        none.send("hi");
        none.take(revision, said);
        check(!none.busy() && said.size() == 2 && said[1].kind == Kind::Error && said[1].text.ends_with("ai/chat.md"), "without what the AI is to be told it does not start, and says so");
        std::filesystem::copy_file(std::filesystem::path(PROMPTS) / "chat.md", prompts / "chat.md", std::filesystem::copy_options::overwrite_existing);
        chat.reset();
        chat.prepare();
        check(until([&] { return chat.state().models.size() == 2 && chat.state().model == "own-model-1"; }) && !chat.busy() && said.empty() && chat.state().models[1].name == "Small One" && chat.state().own == "own-model-1" && chat.state().model == "own-model-1", "Claude Code tells its models and the one that is set");
        chat.send("model");
        check(until(idle) && said.size() == 2 && said[1].text == "own", "a program that was started for that is used, and keeps its own model");
        chat.choose("small");
        chat.send("model");
        check(until(idle) && said.back().text == "small" && said.size() == 4, "another model in the same conversation");
        chat.choose("");
        chat.send("model");
        check(until(idle) && said.back().text == "own", "and back to the one that is set, by its name");
        chat.choose("none");
        chat.send("model");
        check(until(idle) && said.back().text == "own" && std::count_if(said.begin(), said.end(), [](const auto& e) { return e.kind == Kind::Error && e.text == "no such model"; }) == 1, "a model that does not exist");
        chat.use(AiKind::Claude, self, "small");
        chat.send("model");
        check(until(idle) && said.back().text == "small", "a model chosen before");

        // How hard it thinks.
        chat.use(AiKind::Claude, self, "");
        chat.prepare();
        check(until([&] { return chat.state().effort == "medium"; }) && chat.state().own_effort == "medium" && chat.state().models[0].efforts.size() == 2 && chat.state().models[1].efforts.empty() && chat.state().plan == "Claude Pro" && !chat.state().by_key && !chat.state().signed_out, "how hard it thinks, and what pays");
        chat.choose("", "high");
        check(until([&] { return chat.state().effort == "high"; }) && chat.state().own_effort == "medium", "harder");
        chat.choose("", "");
        check(until([&] { return chat.state().effort == "medium"; }), "and back to what is set");
        chat.use(AiKind::Claude, self, "", "high");
        chat.prepare();
        check(until([&] { return chat.state().effort == "high"; }), "as chosen before");

        // Conversations from before.
        const std::filesystem::path chats = g_folder / "chats" / "A Game";
        check(history::list(chats).empty(), "no history yet");
        check(history::file_of("write_file", "mods/a/lib/b.lua") == "../mods/a/lib/b.lua" && history::file_of("edit_file", "scripts/General/x.lua") == "General/x.lua" &&
              history::file_of("create_mod", "Dust") == "../mods/Dust/main.lua", "files of tools that the editor opens");
        check(history::file_of("write_file", "assets/a.lua").empty() && history::file_of("read_file", "docs/scripting.md").empty() && history::file_of("write_file", "mods/../../a.lua").empty() &&
              history::file_of("run_lua", "scripts/a.lua").empty() && history::file_of("set_running", "mods/a").empty(), "and others that it does not");
        const std::filesystem::path first = history::fresh_file(chats);
        const std::vector<AiEntry> old{{Kind::User, "屋\nmore", "Hero"}, {Kind::Tool, "run_lua", "x = \"1\"", "id", Outcome::Bad}, {Kind::Ai, "done"}, {Kind::Error, "oh"}};
        check(history::save(first, "codex", old), "a conversation is saved");
        const std::filesystem::path second = history::fresh_file(chats);
        check(second != first && history::save(second, "claude", {{Kind::User, "later"}}), "another at the same time");
        std::ofstream(chats / "broken.json") << "{\"messages\": [";
        std::filesystem::last_write_time(first, std::filesystem::last_write_time(second) - std::chrono::hours(1));
        const auto listed = history::list(chats);
        check(listed.size() == 2 && listed[0].title == "later" && listed[1].title == "屋" && listed[1].program == "codex" && listed[1].file == first, "the history, newest first, without broken ones");
        std::vector<AiEntry> loaded;
        check(history::load(first, loaded) && loaded.size() == 4 && loaded[0].text == old[0].text && loaded[0].detail == "Hero" && loaded[1].kind == Kind::Tool && loaded[1].outcome == Outcome::Bad && loaded[1].detail == old[1].detail && loaded[3].kind == Kind::Error, "comes back as it was");
        check(!history::load(chats / "broken.json", loaded) && loaded.size() == 4, "a broken one does not");
        chat.open(loaded);
        chat.send("past", "", "");
        check(until(idle) && said.size() == 6 && said[5].text.find("User: 屋\nmore [selected: Hero]\n") != std::string::npos && said[5].text.find("oh") == std::string::npos, "and goes on, with an AI that is told of it");

        // A key in the environment, next to a subscription.
        const std::filesystem::path account = g_folder / "account";
        std::filesystem::create_directories(account);
        SetEnvironmentVariableW(L"CLAUDE_CONFIG_DIR", account.c_str());
        SetEnvironmentVariableW(L"ANTHROPIC_BASE_URL", nullptr);
        SetEnvironmentVariableW(L"ANTHROPIC_API_KEY", L"k");
        const auto key_given = [&] {
            chat.reset();
            chat.send("key");
            return until(idle) && said.back().text == "key k";
        };
        std::ofstream(account / ".credentials.json") << "{\"mcpOAuth\": {}}";
        check(!programs::has_both(AiKind::Claude) && key_given(), "without a subscription, the key is used");
        std::ofstream(account / ".credentials.json") << "{\"claudeAiOauth\": {}}";
        check(programs::has_both(AiKind::Claude) && !key_given() && said.back().text == "key ", "the subscription comes first");
        chat.use_key(true);
        check(key_given(), "unless the user wants the key");
        chat.use_key(false);
        SetEnvironmentVariableW(L"ANTHROPIC_BASE_URL", L"https://example.invalid");
        check(!programs::has_both(AiKind::Claude) && key_given(), "a key for another service is used");
        for (const wchar_t* v : {L"CLAUDE_CONFIG_DIR", L"ANTHROPIC_BASE_URL", L"ANTHROPIC_API_KEY"}) SetEnvironmentVariableW(v, nullptr);

        // The program signs the user in, in a window of its own.
        SetEnvironmentVariableW(L"ANTHROPIC_API_KEY", L"k");
        const HANDLE signing = programs::sign_in(AiKind::Claude, self);  // see main()
        DWORD code = 99;
        check(signing && WaitForSingleObject(signing, 10000) == WAIT_OBJECT_0 && GetExitCodeProcess(signing, &code) && code == 0, "a window to sign in, without the key");
        if (signing) TerminateProcess(signing, 1), CloseHandle(signing);
        SetEnvironmentVariableW(L"ANTHROPIC_API_KEY", nullptr);

        // Where the programs can be. Nothing of this computer is to be found meanwhile, but for the PATH in the registry.
        {
            const std::filesystem::path pc = g_folder / "pc";
            const wchar_t* const names[] = {L"USERPROFILE", L"APPDATA", L"LOCALAPPDATA", L"PATH"};
            std::wstring before[4];
            for (int i = 0; i < 4; ++i) before[i] = programs::variable(names[i]);
            for (int i = 0; i < 4; ++i) SetEnvironmentVariableW(names[i], (pc / names[i]).c_str());
            const auto finds = [&](AiKind kind, std::filesystem::path file, bool newest = false) {
                file.make_preferred();
                std::filesystem::create_directories(file.parent_path());
                std::ofstream(file) << "x";
                if (newest) std::filesystem::last_write_time(file, std::filesystem::file_time_type::clock::now() + std::chrono::hours(1));
                const bool found = programs::find(kind) == file.wstring();
                std::filesystem::remove(file);
                return found;
            };
            check(finds(AiKind::Claude, pc / "USERPROFILE/.local/bin/claude.exe"), "Claude Code from its installer");
            check(finds(AiKind::Codex, pc / "LOCALAPPDATA/OpenAI/Codex/bin/abc/codex.exe", true), "Codex of its app");
            check(finds(AiKind::Codex, pc / "APPDATA/npm/node_modules/@openai/codex/node_modules/@openai/codex-win32-x64/vendor/any/bin/codex.exe", true), "Codex from npm");
            check(finds(AiKind::Codex, pc / "USERPROFILE/.vscode/extensions/openai.chatgpt-1-win32-x64/bin/windows-x86_64/codex.exe", true), "Codex of VS Code");
            const std::wstring claude = programs::find(AiKind::Claude);
            if (claude.empty()) {  // it is not in the PATH of the registry here
                check(finds(AiKind::Claude, pc / "APPDATA/npm/node_modules/@anthropic-ai/claude-code/bin/claude.exe"), "Claude Code from npm");
                check(finds(AiKind::Claude, pc / "PATH/node_modules/@anthropic-ai/claude-code/bin/claude.exe"), "from an npm elsewhere");
                check(finds(AiKind::Claude, pc / "USERPROFILE/.cursor/extensions/anthropic.claude-code-1-win32-x64/resources/native-binary/claude.exe"), "Claude Code of Cursor");
            } else std::printf("     (Claude Code is in the PATH of the registry, so three places were not checked)\n");
            for (int i = 0; i < 4; ++i) SetEnvironmentVariableW(names[i], before[i].c_str());
        }

        // Codex, see fake_codex().
        chat.reset();
        chat.use(AiKind::Codex, self, "");
        chat.send("say \"屋\"\n\\ back", "about #5", "Hero");
        check(until([&] { return said.size() == 2 && said[1].text == "say "; }) && chat.busy(), "Codex: an answer shows while it is written");
        check(until(idle) && said.size() == 2 && said[1].text == "say \"屋\"\n\\ back\n\n[about #5]", "Codex: the answer, with what was selected");
        chat.send("arguments");
        check(until(idle) && said.size() == 4 && said[3].text == "good " + std::to_string(GetCurrentProcessId()), "Codex: only LudoLens and nothing else is let in");
        chat.send("tools");
        check(until(idle) && said.size() == 8 && said[5].kind == Kind::Tool && said[5].text == "search" && said[5].detail == "Hero" && said[5].outcome == Outcome::Good && said[6].text == "run_lua" && said[6].outcome == Outcome::Bad && said[7].text == "refused", "Codex: tools, other threads, and a question nobody answers");
        check(chat.state().models.size() == 1 && chat.state().models[0].id == "big" && chat.state().own == "own", "Codex: its models");
        chat.send("model");
        check(until(idle) && said.back().text == "own", "Codex: the model that is set");
        chat.choose("big");
        chat.send("model");
        check(until(idle) && said.back().text == "big" && chat.state().model == "big", "Codex: another model");
        chat.send("effort");
        check(until(idle) && said.back().text == "low" && chat.state().effort == "low" && chat.state().own_effort == "medium", "Codex: a model that cannot think as set does as it likes");
        chat.choose("big", "high");
        chat.send("effort");
        check(until(idle) && said.back().text == "high" && chat.state().plan == "ChatGPT Plus" && !chat.state().by_key, "Codex: how hard it thinks");
        chat.choose("");
        chat.send("model");
        check(until(idle) && said.back().text == "own" && chat.state().model == "own" && chat.state().effort == "medium", "Codex: and back");
        chat.send("wait");
        check(until([&] { return said.back().text == "waiting"; }), "Codex: a long answer");
        chat.stop();
        check(until(idle) && said.back().kind == Kind::Note, "Codex: it can be stopped");
        chat.send("old model");
        check(until(idle) && said.back().kind == Kind::Error && said.back().text.starts_with("The 'x' model is not supported.\n"), "Codex: what its service complains about can be read");
        chat.send("hi");
        check(until(idle) && said.back().text == "hi", "Codex: and it goes on");
        chat.reset();
        chat.send("wait");
        chat.stop();  // before it is ready
        check(until(idle) && said.back().kind == Kind::Note, "Codex: stopped before it has begun");
        chat.reset();
        SetEnvironmentVariableW(L"LUDOLENS_FAKE_CODEX", L"signed out");
        chat.send("hi");
        check(until(idle) && said.size() == 2 && said[1].kind == Kind::Error && said[1].text.find("Sign in") != std::string::npos && chat.state().signed_out, "Codex: signing in is explained");
        chat.send("hi");
        check(until(idle) && said.size() == 4 && said[3].kind == Kind::Error, "Codex: also the second time");
        SetEnvironmentVariableW(L"LUDOLENS_FAKE_CODEX", nullptr);
        chat.reset();
        chat.send("die");
        check(until(idle) && said.back().kind == Kind::Error && said.back().text.find("Codex has ended: out of cheese") != std::string::npos, "Codex: it tells why it has ended");
        chat.send("wait");  // still at work when it goes away
    }
    if (all || group == "unload") {
        save("u.lua", "Lens.hook(Lens.class('Game.Player'), 'Hit', { enter = function() end, leave = function() end }) local t = createTimer() t.Interval = 1 t.OnTimer = function() end");
        host.start("u.lua");
        reaches(host, "u.lua", S::Running);
        // Calls keep coming while the script goes away.
        std::atomic<bool> stop{false};
        std::thread t([&] { while (!stop) rt.hit(&rt.other, 0); });
        for (int i = 0; i < 10; ++i) {
            host.stop("u.lua"); reaches(host, "u.lua", S::Stopped);
            host.start("u.lua"); reaches(host, "u.lua", S::Running);
        }
        check(host.shutdown(), "shut down while calls keep coming");
        stop = true;
        t.join();
    }
    check(host.shutdown(), "clean shutdown");
}

// Says in which module each thread of this process began, to tell ours from those Windows makes.
static void* start_of(DWORD thread) {
    using Query = LONG(NTAPI*)(HANDLE, int, void*, ULONG, ULONG*);
    static const auto query = reinterpret_cast<Query>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationThread"));
    void* start = nullptr;
    if (const HANDLE t = OpenThread(THREAD_QUERY_INFORMATION, FALSE, thread)) {
        query(t, 9 /* ThreadQuerySetWin32StartAddress */, &start, sizeof start, nullptr);
        CloseHandle(t);
    }
    return start;
}
static HMODULE module_of(void* start) {
    HMODULE module = nullptr;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<const char*>(start), &module);
    return module;
}
template <class F> static void each_thread(F f) {
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 e{sizeof e};
    for (BOOL more = Thread32First(snapshot, &e); more; more = Thread32Next(snapshot, &e))
        if (e.th32OwnerProcessID == GetCurrentProcessId()) f(e.th32ThreadID);
    CloseHandle(snapshot);
}
// Milliseconds after the program was started.
static long long begun_at(DWORD thread) {
    FILETIME start{}, process{}, x;
    GetProcessTimes(GetCurrentProcess(), &process, &x, &x, &x);
    if (const HANDLE t = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, thread)) GetThreadTimes(t, &start, &x, &x, &x), CloseHandle(t);
    const auto number = [](const FILETIME& f) { return static_cast<long long>(f.dwHighDateTime) << 32 | f.dwLowDateTime; };
    return (number(start) - number(process)) / 10000;
}
static void print_threads() {
    each_thread([](DWORD id) {
        void* const start = start_of(id);
        const HMODULE module = module_of(start);
        char name[MAX_PATH] = "?";
        if (module) GetModuleFileNameA(module, name, MAX_PATH);
        std::printf("     thread %lu began at %s+%llx after %lld ms\n", id, name, static_cast<unsigned long long>(static_cast<char*>(start) - reinterpret_cast<char*>(module)), begun_at(id));
    });
}
// Threads that began after this one. Earlier ones are of Windows, which loads programs with several at once.
// It also keeps some after it has played a sound: with "ours", only those count that run our code.
static int later_threads(bool ours) {
    const long long mine = begun_at(GetCurrentThreadId());
    int n = 0;
    each_thread([&](DWORD id) { n += id != GetCurrentThreadId() && begun_at(id) >= mine && (!ours || module_of(start_of(id)) == GetModuleHandleW(nullptr)); });
    return n;
}

static LRESULT CALLBACK count_keys(HWND w, UINT m, WPARAM a, LPARAM b) {
    if (m == WM_KEYDOWN || m == WM_LBUTTONDOWN || m == WM_RBUTTONDOWN || m == WM_MOUSEWHEEL || m == WM_CHAR) ++g_downs;
    if (m == WM_KEYUP || m == WM_LBUTTONUP || m == WM_RBUTTONUP) ++g_ups;
    return DefWindowProcW(w, m, a, b);
}

// Without what was said before the program was started.
static std::string asked(const std::string& text) {
    const std::string mark = "[Now the user says:]\n";
    const auto at = text.rfind(mark);
    return at == text.npos ? text : text.substr(at + mark.size());
}

// Speaks like Claude Code with --input-format and --output-format stream-json. The message tells what to do.
// The whole of ai/chat.md, with its lines.
static bool told_all(const std::string& rules) { return rules.starts_with("You are in a small chat window") && rules.find("\n\n# How to work\n\n- ") != rules.npos && rules.ends_with("tell its name."); }

static int fake_claude(int argc, char** argv) {
    _setmode(_fileno(stdout), _O_BINARY);
    const auto say = [](const std::string& line) { std::printf("%s\n", line.c_str()), std::fflush(stdout); };
    const auto whole = [&](const std::string& text) { say(R"({"type":"assistant","message":{"content":[{"type":"text","text":)" + Json::quote(text) + "}]}}"); };
    const auto result = [&] { say(R"({"type":"result","subtype":"success","is_error":false,"result":""})"); };
    std::string line, model = "own", effort = "medium";
    for (int c; (c = std::getchar()) != EOF;) {
        if (c != '\n') {
            line += static_cast<char>(c);
            continue;
        }
        Json m;
        Json::parse(std::exchange(line, {}), m);
        if (m.find("type")->text != "user") {
            const Json* request = m.find("request");
            const std::string kind = request->find("subtype")->text;
            const auto answer = [&](const std::string& rest) { say(R"({"type":"control_response","response":{"request_id":)" + Json::quote(m.find("request_id")->text) + "," + rest + "}}"); };
            if (kind == "initialize") {
                answer(R"("subtype":"success","response":{"models":[{"value":"default","displayName":"Default"},{"value":"big","displayName":"Big One","supportedEffortLevels":["medium","high"]},{"value":"small","displayName":"Small One"}],"account":{"subscriptionType":"Claude Pro","apiProvider":"firstParty"}})");
                continue;
            }
            if (kind == "get_settings") {
                answer(R"("subtype":"success","response":{"effective":{"model":"own"},"applied":{"model":)" + Json::quote(model == "own" ? "own-model-1" : model) + R"(,"effort":")" + effort + "\"}}");
                continue;
            }
            if (kind == "apply_flag_settings") {
                const std::string wanted = request->find("settings")->text_of("effortLevel");
                effort = wanted.empty() ? "medium" : wanted;
                answer(R"("subtype":"success")");
                continue;
            }
            if (kind == "set_model") {
                const std::string wanted = request->find("model")->text;
                if (wanted == "none") answer(R"("subtype":"error","error":"no such model","model":"own")");
                else answer(R"("subtype":"success","response":{"model":)" + Json::quote(model = wanted) + "}");
                continue;
            }
            say(R"({"type":"control_response","response":{"subtype":"success"}})");
            say(R"({"type":"user","message":{"role":"user","content":[{"type":"text","text":"[Request interrupted by user]"}]}})");
            say(R"({"type":"result","subtype":"error_during_execution","is_error":true})");
            continue;
        }
        const std::string all = m.find("message")->find("content")->items[0].find("text")->text, text = asked(all);
        say(R"({"type":"system","subtype":"init","model":"test-model","mcp_servers":[{"name":"ludolens","status":"connected"}]})");
        if (text == "arguments") {
            Json config;
            bool empty = false;
            for (int i = 1; i + 1 < argc; ++i) {
                if (std::string(argv[i]) == "--mcp-config") Json::parse(argv[i + 1], config);
                empty |= std::string(argv[i]) == "--tools" && !*argv[i + 1];
            }
            const Json* servers = config.find("mcpServers");
            const Json* ours = servers ? servers->find("ludolens") : nullptr;
            const bool good = empty && ours && ours->find("command")->text.ends_with("\\a folder\\ludolens-mcp.exe") && told_all(argv[argc - 1]);
            whole((good ? "good " : "bad ") + (ours ? ours->find("args")->items[1].text : ""));
        } else if (text == "tools") {
            say(R"({"type":"assistant","message":{"content":[{"type":"thinking","thinking":""},{"type":"tool_use","id":"a","name":"mcp__ludolens__search","input":{"text":"Hero"}}]}})");
            say(R"({"type":"assistant","message":{"content":[{"type":"tool_use","id":"b","name":"mcp__ludolens__run_lua","input":{"code":"x"}}]}})");
            say(R"({"type":"user","message":{"content":[{"type":"tool_result","tool_use_id":"b","is_error":true,"content":"no"}]}})");
            say(R"({"type":"user","message":{"content":[{"type":"tool_result","tool_use_id":"a","content":[{"type":"text","text":"yes"}]}]}})");
            whole("done");
        } else if (text == "model") {
            whole(model);
        } else if (text == "past") {
            whole(all == text ? "nothing" : all);
        } else if (text == "key") {
            char key[20] = {};
            GetEnvironmentVariableA("ANTHROPIC_API_KEY", key, sizeof key);
            whole(std::string("key ") + key);
        } else if (text == "wait") {
            whole("waiting");
            continue;
        } else if (text == "deaf") {
            whole("waiting");
            Sleep(INFINITE);
        } else if (text == "die") {
            std::fputs("out of cheese\n", stderr);
            return 3;
        } else if (text == "login") {
            whole("Please run /login");
            say(R"({"type":"result","subtype":"success","is_error":true,"result":"Please run /login"})");
            continue;
        } else {
            say(R"({"type":"stream_event","event":{"type":"content_block_start","content_block":{"type":"text","text":""}}})");
            say(R"({"type":"stream_event","event":{"type":"content_block_delta","delta":{"type":"text_delta","text":"say "}}})");
            Sleep(100);
            whole(text);
        }
        result();
    }
    return 0;
}

// Speaks like codex app-server.
static int fake_codex(int argc, char** argv) {
    _setmode(_fileno(stdout), _O_BINARY);
    const auto say = [](const std::string& line) { std::printf("%s\n", line.c_str()), std::fflush(stdout); };
    const auto note = [&](const std::string& method, const std::string& rest, const char* thread = "t") { say("{\"method\":\"" + method + "\",\"params\":{\"threadId\":\"" + thread + "\"," + rest + "}}"); };
    const auto whole = [&](const std::string& text) { note("item/completed", R"("item":{"type":"agentMessage","id":"m)" + std::to_string(std::rand()) + R"(","text":)" + Json::quote(text) + "}"); };
    const auto done = [&](const std::string& status, const std::string& error = "null") { note("turn/completed", R"("turn":{"id":"u","status":")" + status + "\",\"error\":" + error + "}"); };
    char mood[20] = {};
    GetEnvironmentVariableA("LUDOLENS_FAKE_CODEX", mood, sizeof mood);
    bool no_shell = false, no_web = false;
    for (int i = 2; i < argc; ++i) no_shell |= std::string(argv[i]) == "features.shell_tool=false", no_web |= std::string(argv[i]) == "web_search=\"disabled\"";
    std::string line, arguments;
    for (int c; (c = std::getchar()) != EOF;) {
        if (c != '\n') {
            line += static_cast<char>(c);
            continue;
        }
        Json m;
        Json::parse(std::exchange(line, {}), m);
        const Json *id = m.find("id"), *method = m.find("method"), *params = m.find("params");
        if (!method) {  // the answer to our question
            whole(m.find("error") ? "refused" : "allowed");
            done("completed");
            continue;
        }
        if (!id) continue;
        const auto answer = [&](const std::string& result) { say("{\"id\":" + std::to_string(static_cast<int>(id->number)) + ",\"result\":" + result + "}"); };
        if (method->text == "initialize") answer("{}");
        else if (method->text == "account/read") answer(*mood ? R"({"account":null,"requiresOpenaiAuth":true})" : R"({"account":{"type":"chatgpt","planType":"plus"},"requiresOpenaiAuth":true})");
        else if (method->text == "model/list") answer(R"({"data":[{"model":"big","displayName":"Big","description":"For all","supportedReasoningEfforts":[{"reasoningEffort":"low"},{"reasoningEffort":"high"}],"defaultReasoningEffort":"low"}]})");
        else if (method->text == "config/read") answer(R"({"config":{"mcp_servers":{"other":{"command":"x"},"ludolens":{"command":"old"}}}})");
        else if (method->text == "thread/start") {
            const Json* servers = params->find("config")->find("mcp_servers");
            const Json* ours = servers->find("ludolens");
            const bool good = no_shell && no_web && servers->fields.size() == 2 && !servers->find("other")->find("enabled")->truth && ours->find("command")->text.ends_with("\\a folder\\ludolens-mcp.exe") &&
                              params->find("sandbox")->text == "read-only" && params->find("approvalPolicy")->text == "never" && params->find("ephemeral")->truth && told_all(params->find("developerInstructions")->text);
            arguments = (good ? "good " : "bad ") + ours->find("args")->items[1].text;
            answer(R"({"thread":{"id":"t"},"model":"own","reasoningEffort":"medium"})");
        } else if (method->text == "turn/interrupt") {
            answer("{}");
            done(params->find("turnId")->text == "u" ? "interrupted" : "failed");
        } else if (method->text == "turn/start") {
            const std::string text = asked(params->find("input")->items[0].find("text")->text);
            answer(R"({"turn":{"id":"u"}})");
            note("turn/started", R"("turn":{"id":"u"})");
            if (text == "wait") {
                whole("waiting");
                continue;
            }
            if (text == "die") {
                std::fputs("out of cheese\n", stderr);
                return 3;
            }
            if (text == "old model") {
                done("failed", R"({"message":"{\"type\":\"error\",\"error\":{\"message\":\"The 'x' model is not supported.\"}}","codexErrorInfo":"other"})");
                continue;
            }
            if (text == "tools") {
                note("item/started", R"("item":{"type":"mcpToolCall","id":"a","tool":"search","arguments":{"text":"Hero"},"status":"inProgress"})");
                note("item/started", R"("item":{"type":"mcpToolCall","id":"b","tool":"run_lua","arguments":{"code":"x"},"status":"inProgress"})");
                note("item/completed", R"("item":{"type":"mcpToolCall","id":"b","status":"failed"})");
                note("item/completed", R"("item":{"type":"mcpToolCall","id":"a","status":"completed"})");
                note("item/agentMessage/delta", R"("itemId":"z","delta":"not for the user")", "another");
                say(R"({"id":"q","method":"mcpServer/elicitation/request","params":{}})");
                continue;
            }
            if (text == "arguments") whole(arguments);
            else if (text == "model") whole(params->find("model")->text);
            else if (text == "effort") whole(params->text_of("effort"));
            else {
                const std::string item = "y" + std::to_string(std::rand());
                note("item/agentMessage/delta", "\"itemId\":\"" + item + R"(","delta":"say ")");
                Sleep(100);
                note("item/completed", "\"item\":{\"type\":\"agentMessage\",\"id\":\"" + item + R"(","text":)" + Json::quote(text) + "}");
            }
            done("completed");
        }
    }
    return 0;
}

int main(int argc, char** argv) {
    if (argc == 3 && std::string(argv[1]) == "auth") return std::string(argv[2]) == "login" && !GetEnvironmentVariableA("ANTHROPIC_API_KEY", nullptr, 0) ? 0 : 1;
    if (argc > 1 && std::string(argv[1]) == "-p") return fake_claude(argc, argv);
    if (argc > 1 && std::string(argv[1]) == "app-server") return fake_codex(argc, argv);
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const std::string group = argc > 1 ? argv[1] : "";
    g_folder = std::filesystem::temp_directory_path() / ("ludolens-script-test-" + std::to_string(GetCurrentProcessId())) / "scripts";  // what lies beside it is ours alone, too
    std::filesystem::create_directories(g_folder);
    WNDCLASSW wc{};
    wc.lpfnWndProc = count_keys;
    wc.lpszClassName = L"UnityWndClass";  // what main_thread looks for
    RegisterClassW(&wc);
    CreateWindowW(wc.lpszClassName, L"script test", WS_OVERLAPPED, 0, 0, 10, 10, nullptr, nullptr, nullptr, nullptr);
    std::string error;
    if (!main_thread::install(error)) { std::printf("%s\n", error.c_str()); return 1; }
    const bool ours = group.empty() || group == "sounds" || group == "gamepad" || group == "input";
    const DWORD self = GetCurrentThreadId();
    Sleep(500);  // Windows may still be adding threads to those that loaded the program
    std::thread test([&] {
        run(group);
        int waited = 0;
        for (; later_threads(ours) && waited < 3000; waited += 10) Sleep(10);  // ending threads take a moment
        const bool clean = !later_threads(ours);
        check(clean, "no threads left behind");
        if (!clean) print_threads();
        if (waited > 100) std::printf("     the last thread took %d ms to end\n", waited);
        main_thread::uninstall([] {});
        PostThreadMessageW(self, WM_QUIT, 0, 0);
    });
    for (MSG msg; GetMessageW(&msg, nullptr, 0, 0) > 0;) DispatchMessageW(&msg);
    test.join();
    std::error_code ignored;
    std::filesystem::remove_all(g_folder.parent_path(), ignored);
    std::printf(g_failures ? "%d FAILED\n" : "ALL PASSED\n", g_failures);
    return g_failures != 0;
}
