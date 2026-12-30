// Checks the files for scripts, the favorites, the conditions for monitored calls, the pinned values, and the code editor: first what it does to text, then the window itself, operated with made-up keys
// in an ImGui that draws nowhere.
#include <windows.h>
#include <objbase.h>

#include <cmath>
#include <cstdio>
#include <map>
#include <filesystem>
#include <fstream>
#include <functional>
#include <utility>

#include "agent/assets.h"
#include "common/obj_files.h"
#include "common/json.h"
#include "injector/fbx.h"
#include "agent/code_complete.h"
#include "agent/code_text.h"
#include "agent/console_input.h"
#include "agent/console_output.h"
#include "agent/main_thread.h"
#include "agent/editor_view.h"
#include "agent/favorites.h"
#include "agent/folder_tree.h"
#include "agent/game_assets.h"
#include "agent/layout.h"
#include "agent/log_file.h"
#include "agent/watch_memory.h"
#include "common/settings.h"
#include "agent/pins.h"
#include "agent/style.h"
#include "runtime/condition.h"
#include "script/files.h"
#include "imgui_internal.h"

using namespace lens;
using code::Edit, code::Kind;

static int g_failures;
// Stands in for the game: what is posted waits until the test lets it run.
static std::vector<std::function<void()>> g_posted;
void lens::main_thread::post(std::function<void()> job) { g_posted.push_back(std::move(job)); }
static void run_posted() { for (auto jobs = std::exchange(g_posted, {}); const auto& job : jobs) job(); }
static void check(bool ok, const char* what, const std::string& detail = {}) { std::printf("%s %s%s\n", ok ? "ok  " : "FAIL", what, ok || detail.empty() ? "" : (": " + detail).c_str()); g_failures += !ok; }
static void same(const std::string& got, const std::string& want, const char* what) {
    check(got == want, what);
    if (got != want) std::printf("---- got\n%s\n---- wanted\n%s\n----\n", got.c_str(), want.c_str());
}

// Each character's kind as a letter: keyword, constant, function, number, text, comment, or a dot.
static std::string kinds(const std::string& text) {
    std::string out(text.size(), '.');
    for (const auto& s : code::highlight(text)) out.replace(s.begin, s.end - s.begin, s.end - s.begin, "kCfnt#"[static_cast<int>(s.kind)]);
    return out;
}
// Marks the selection with | for tests.
static Edit parse(std::string text) {
    const std::size_t a = text.find('|');
    text.erase(a, 1);
    std::size_t b = text.find('|');
    if (b == text.npos) b = a;
    else text.erase(b, 1);
    return {text, a, b};
}
static std::string print(const Edit& e) {
    std::string out = e.text;
    if (e.end != e.begin) out.insert(e.end, "|");
    return out.insert(e.begin, "|");
}

static void text_tests() {
    same(kinds("local x = f(1.5) -- hi"), "kkkkk.....f.nnn..#####", "lua: colors");
    same(kinds("a..1 p.end s:f() [[x\ny]] --[=[ ]] ]=] 2"), "...n.........f...ttttttt.############.n", "lua: long brackets, members and concatenation");
    same(kinds("'a\\'b' \"open\nnil 0x1F 1e-5"), "tttttt.ttttt.CCC.nnnn.nnnn", "lua: strings end with the line, numbers");
    check(kinds("--[[ open") == "#########" && kinds("'\\") == "tt" && kinds("").empty(), "unfinished text");

    const auto indent = [](const std::string& line) { return code::indentation(line + "\n", line.size() + 1).size(); };
    check(indent("  if x then -- why") == 4 && indent("f(function(a, b)") == 2 && indent("t = {") == 2 &&
          indent("while x do") == 2 && indent("repeat") == 2, "lua: blocks indent");
    check(indent("  f = function() end") == 2 && indent("print('then')") == 0 && indent("  print(a)") == 2 && indent("x = f(a)") == 0, "lua: other lines do not");
    same(print(code::close_block(parse("if x then\n  a()\n  end|"))), "if x then\n  a()\nend|", "end moves out");
    same(print(code::close_block(parse("a()\nend|"))), "a()\nend|", "end stays at the margin");
    same(print(code::close_block(parse("  if x then\n  end|"))), "  if x then\n  end|", "end that is already placed stays");
    same(print(code::close_block(parse("f({\n  }|"))), "f({\n}|", "a brace moves out");

    same(print(code::indent_lines(parse("a\n|b\n\nc|\nd"))), "a\n|  b\n\n  c|\nd", "indent a selection");
    same(print(code::outdent_lines(parse("|    a\n b\nc|"))), "|  a\nb\nc|", "outdent a selection");
    same(print(code::outdent_lines(parse("x\n    a|b"))), "x\n  a|b", "outdent one line");
    same(print(code::toggle_comment(parse("  a|\nb"))), "  -- a|\nb", "comment one line");
    same(print(code::toggle_comment(parse("|  a\n\n    b\n|c"))), "|  -- a\n\n  --   b\n|c", "comment a selection, without the next line");
    same(code::toggle_comment(code::toggle_comment(parse("|  a\n    b|"))).text, "  a\n    b", "and back");
    same(print(code::toggle_comment(parse("--a|"))), "a|", "a comment without a blank");
    same(print(code::toggle_comment(parse("|"))), "|", "an empty file");

    check(code::find("abcABC", "bc", 0, false) == 1 && code::find("abcABC", "bc", 2, false) == 4 && code::find("abcABC", "bc", 5, false) == 1 &&
          code::find("abcABC", "bc", 4, true) == 1 && code::find("abcABC", "bc", 1, true) == 4 && code::find("ab", "abc", 0, false) == std::string::npos, "find goes round");
    check(code::word_end("a print(x)", 2) == 7 && code::word_end("(", 0) == 0 && code::word_end("ab", 1) == 2, "ends of words");
    check(code::error_line("a.lua:12: oops", "a.lua") == 12 && code::error_line("nothing", "a.lua") == 0, "lines of errors");
}

// ---- the window ----
static std::filesystem::path g_folder;
static std::vector<script::ScriptInfo> g_scripts;
static std::optional<EditorView::Request> g_request;

static void frame(EditorView& view) {
    ImGui::GetIO().DeltaTime = 1 / 60.0f;
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(700, 330), ImGuiCond_Once);
    ImGui::SetNextWindowSize(ImVec2(880, 550), ImGuiCond_Once);
    ImGui::Begin("Editor###editor", nullptr, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    if (const auto r = view.draw(g_scripts)) g_request = r;
    ImGui::End();
    ImGui::Render();
    for (ImTextureData* t : ImGui::GetPlatformIO().Textures) {  // pretend to be a renderer
        if (t->Status == ImTextureStatus_WantCreate) t->SetTexID(1);
        t->SetStatus(t->Status == ImTextureStatus_WantDestroy ? ImTextureStatus_Destroyed : ImTextureStatus_OK);
    }
}
static void press(EditorView& view, ImGuiKey key, bool ctrl = false, bool shift = false) {
    ImGuiIO& io = ImGui::GetIO();
    io.AddKeyEvent(ImGuiMod_Ctrl, ctrl);
    io.AddKeyEvent(ImGuiMod_Shift, shift);
    io.AddKeyEvent(key, true);
    for (int i = 0; i < 3; ++i) frame(view);
    io.AddKeyEvent(key, false);
    io.AddKeyEvent(ImGuiMod_Ctrl, false);
    io.AddKeyEvent(ImGuiMod_Shift, false);
    for (int i = 0; i < 3; ++i) frame(view);
}
static void type(EditorView& view, const char* text) {
    for (; *text; ++text) {
        if (*text == '\n') press(view, ImGuiKey_Enter);
        else {
            ImGui::GetIO().AddInputCharacter(static_cast<unsigned>(*text));
            frame(view);
        }
    }
    frame(view);
}
static std::string on_disk(const char* file) {
    std::ifstream in(g_folder / file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}
static void write(const char* file, const std::string& text) { std::ofstream(g_folder / file, std::ios::binary) << text; }

static void window_tests() {
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(1600, 900);
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    static std::string clipboard;
    ImGui::GetPlatformIO().Platform_SetClipboardTextFn = [](ImGuiContext*, const char* text) { clipboard = text; };
    ImGui::GetPlatformIO().Platform_GetClipboardTextFn = [](ImGuiContext*) { return clipboard.c_str(); };

    EditorView view(g_folder);
    write("a.lua", "");
    view.open("a.lua");
    for (int i = 0; i < 5; ++i) frame(view);
    type(view, "if x then\nprint(1)\nend\ny()");
    press(view, ImGuiKey_S, true);
    same(on_disk("a.lua"), "if x then\n  print(1)\nend\ny()", "typing indents, end moves out, Ctrl+S saves");
    check(view.unsaved().empty(), "nothing unsaved afterwards");
    press(view, ImGuiKey_Escape);
    type(view, "z");
    press(view, ImGuiKey_Escape);
    press(view, ImGuiKey_S, true);
    same(on_disk("a.lua"), "if x then\n  print(1)\nend\ny()z", "Escape takes nothing back");
    press(view, ImGuiKey_Slash, true);
    press(view, ImGuiKey_S, true);
    same(on_disk("a.lua"), "if x then\n  print(1)\nend\n-- y()z", "Ctrl+/ comments");
    press(view, ImGuiKey_Z, true);
    press(view, ImGuiKey_S, true);
    same(on_disk("a.lua"), "if x then\n  print(1)\nend\ny()z", "Ctrl+Z undoes that");
    press(view, ImGuiKey_A, true);
    press(view, ImGuiKey_Tab);
    press(view, ImGuiKey_Tab);
    press(view, ImGuiKey_Tab, false, true);
    press(view, ImGuiKey_S, true);
    same(on_disk("a.lua"), "  if x then\n    print(1)\n  end\n  y()z", "Tab and Shift+Tab move the selection");
    press(view, ImGuiKey_A, true);
    clipboard = "do\n    a()\n  end";
    press(view, ImGuiKey_V, true);
    press(view, ImGuiKey_S, true);
    same(on_disk("a.lua"), "do\n    a()\n  end", "pasted text keeps its shape");
    press(view, ImGuiKey_Tab);
    press(view, ImGuiKey_S, true);
    same(on_disk("a.lua"), "do\n    a()\n  end ", "Tab fills up to the next stop");

    // Running
    script::ScriptInfo info;
    info.file = "a.lua";
    g_scripts = {info};
    type(view, "x");
    press(view, ImGuiKey_F5);
    check(g_request && g_request->file == "a.lua" && g_request->run && view.unsaved().empty(), "F5 saves and starts");
    g_request.reset();
    g_scripts[0].wanted = true;
    g_scripts[0].state = script::ScriptInfo::State::Running;
    type(view, "y");
    press(view, ImGuiKey_F5);
    check(!g_request && on_disk("a.lua").ends_with("xy"), "a running script is only saved");
    g_scripts[0].state = script::ScriptInfo::State::Failed;
    g_scripts[0].error = "a.lua:2: oops";
    press(view, ImGuiKey_F5);
    check(g_request && g_request->run, "a failed one starts again");

    // Finding
    write("b.lua", "one two\r\nTwo\r\n");
    view.open("b.lua");
    for (int i = 0; i < 5; ++i) frame(view);
    press(view, ImGuiKey_F, true);
    type(view, "two\n");
    check(view.unsaved().empty(), "Enter in the search field does not touch the text");
    press(view, ImGuiKey_Escape);
    type(view, "2");
    press(view, ImGuiKey_S, true);
    same(on_disk("b.lua"), "one two\r\n2\r\n", "Escape selects the match; line ends stay as they were");
    press(view, ImGuiKey_F3);
    type(view, "1");
    press(view, ImGuiKey_S, true);
    same(on_disk("b.lua"), "one 1\r\n2\r\n", "F3 goes to the next match");

    // Deleting the file
    write("c.lua", "c");
    view.open("c.lua");
    for (int i = 0; i < 5; ++i) frame(view);
    type(view, "x");
    check(view.is_unsaved("c.lua") && !view.is_unsaved("b.lua"), "knows which file has changes");
    view.forget("c.lua");
    for (int i = 0; i < 5; ++i) frame(view);
    check(!view.is_unsaved("c.lua") && view.is_open() && on_disk("c.lua") == "c", "a forgotten file is closed and not saved");
    view.open("b.lua");
    for (int i = 0; i < 5; ++i) frame(view);

    // Changes from outside
    const auto later = [](const char* file) { std::filesystem::last_write_time(g_folder / file, std::filesystem::file_time_type::clock::now() + std::chrono::seconds(5)); };
    write("b.lua", "outside");
    later("b.lua");
    for (int i = 0; i < 60; ++i) frame(view);
    press(view, ImGuiKey_End, true);
    type(view, "!");
    check(view.unsaved().size() == 1, "changed");
    press(view, ImGuiKey_S, true);
    same(on_disk("b.lua"), "outside!", "a change from outside is taken over");
    type(view, "?");
    write("b.lua", "conflict");
    later("b.lua");
    for (int i = 0; i < 60; ++i) frame(view);
    check(view.unsaved().size() == 1 && on_disk("b.lua") == "conflict", "but not over unsaved changes");
    check(view.save_all() && on_disk("b.lua") == "outside!?" && view.unsaved().empty(), "save_all");
    check(!std::filesystem::exists(g_folder / "b.lua.saving"), "no temporary file left");

    // A long file
    std::string big;
    for (int i = 0; i < 20000; ++i) big += "local value" + std::to_string(i) + " = { x = 1, name = 'text' } -- note\n";
    write("big.lua", big);
    view.open("big.lua");
    for (int i = 0; i < 5; ++i) frame(view);
    press(view, ImGuiKey_End, true);
    LARGE_INTEGER a, b, f;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&a);
    for (int i = 0; i < 50; ++i) frame(view);
    QueryPerformanceCounter(&b);
    std::printf("     20000 lines: %.2f ms per frame\n", static_cast<double>(b.QuadPart - a.QuadPart) * 1000 / static_cast<double>(f.QuadPart) / 50);
    type(view, "q");
    check(view.save_all() && on_disk("big.lua") == big + "q", "a long file");
    ImGui::DestroyContext();
}

static void folder_tests() {
    const auto text = [](const FolderTree& t) {
        std::string out;
        for (const auto& r : t.rows()) out += std::string(static_cast<std::size_t>(r.depth), '-') + r.name + (r.open ? "*" : r.children ? "+" : "") + std::to_string(r.count) + " ";
        return out;
    };
    const auto folder = [](const char* path) { return std::string(FolderTree::folder_of(path)); };
    check(folder("/Game/A/Rock.Rock") == "/Game/A" && folder("/Game/M.M:Level/x.y") == "/Game" && folder("Rock").empty(), "folders: of an asset");
    FolderTree t;
    for (const char* path : {"/Game/A/x.x", "/Game/A/B/y.y", "/game/a/z.z", "/Game/A-1/x.x", "/Engine/e.e"}) t.add(FolderTree::folder_of(path));
    t.list();
    check(text(t) == "Engine1 Game*4 -A+3 -A-11 ", "folders: a tree, without regard to case", text(t));
    const std::string a = FolderTree::key_of("/Game/A"), b = FolderTree::key_of("/Game/A/B");
    t.reveal(b);
    check(text(t) == "Engine1 Game*4 -A*3 --B1 -A-11 ", "folders: opens what one is in", text(t));
    t.toggle(FolderTree::key_of("/Game"));
    check(text(t) == "Engine1 Game+4 ", "folders: a closed one hides all beneath", text(t));
    check(FolderTree::within(b, a) && FolderTree::within(a, a) && FolderTree::within(a, "") && !FolderTree::within(FolderTree::key_of("/Game/A-1"), a), "folders: what is within another");
    check(contains_words("Refunct/Wheel Jump.lua\nJumps", " jump  WHEEL ") && !contains_words("wheel", "wheel jump") && contains_words("x", "") && contains_words("x", "  "), "search: all words, in any order");
    t.clear();
    check(t.rows().empty(), "folders: none");
    GameAsset a1, a2;
    a1.path = "/Game/A/x.x";
    a2.name = "it's \\ here", a2.cls = "UnityEngine.Texture2D";
    check(lua_code(a1) == "Lens.class('Engine.KismetSystemLibrary').LoadAsset_Blocking('/Game/A/x.x')", "game assets: code for Unreal", lua_code(a1));
    check(lua_code(a2) == "require('unity-assets').find('UnityEngine.Texture2D', 'it\\'s \\\\ here')", "game assets: code for Unity", lua_code(a2));
}

static void layout_tests() {
    const auto text = [](const Layout& l) { return l.write().write(); };
    const auto parse = [](const std::string& t) { Json j; Json::parse(t, j); return Layout::read(&j); };
    check(Layout::read(nullptr) == Layout{} && text({}) == "{}", "layout: as usual, nothing is written");
    Layout l;
    l.main = {0.1f, 0.05f, 0.5f, 0.75f};
    l.places[static_cast<std::size_t>(Pane::Console)] = {0.25f, 0.5f, 0.25f, 0.125f};
    l.out[static_cast<std::size_t>(Pane::Console)] = l.tacked = l.ai = true;
    l.page = Layout::Page::Files, l.files = Layout::Files::Assets, l.bottom_pane = Pane::Variables, l.ai_width = 31.5f, l.opacity = 60;
    check(parse(text(l)) == l, "layout: comes back as it was", text(l));
    l.page = Layout::Page::GameAssets;
    check(parse(text(l)) == l, "layout: the page with the assets of the game", text(l));
    check(parse(R"({"main": [1, 2], "places": {"log": ["a", 0, 1, 1]}, "pinned": 5, "opacity": -4, "bottom_pane": "files", "ai_width": 1e30, "page": 3})").main.known() == false, "layout: nonsense");
    const Layout odd = parse(R"({"opacity": -4, "ai_width": 1e30, "bottom_pane": "files", "pinned": {"ai": true, "log": true}, "ai": true})");
    check(odd.opacity == 10 && odd.ai_width == 200 && odd.bottom_pane == Pane::Log && !odd.ai && !odd.bottom && odd.is_out(Pane::Ai), "layout: values out of range, and parts in two places");
}

static void favorite_tests() {
    int handles[4];
    const ClassInfo object{&handles[0], "UnityEngine", "GameObject", "UnityEngine.CoreModule.dll"}, old{&handles[1], "UnityEngine", "GameObject", "UnityEngine.dll"};
    const ClassInfo player{&handles[2], "", "Player", "Assembly-CSharp.dll"}, other{&handles[3], "", "Player", "Plugin.dll"};
    const auto file = g_folder / "favorites.json", first = g_folder / "a.json", second = g_folder / "b.luaon";
    const std::vector<ClassInfo> all{player, other, object};
    {
        Favorites f(file, first);
        check(f.contains(object) && !f.contains(player) && f.among(all).size() == 1 && !std::filesystem::exists(file), "favorites: common ones at first");
        check(f.toggle(player) && f.contains(player) && !f.contains(other), "favorites: add");
        const auto got = f.among(all);
        check(got.size() == 2 && got[0].handle == object.handle && got[1].handle == player.handle, "favorites: in the order they were added");
    }
    Favorites a(file, first), b(file, second);
    check(a.contains(player) && !b.contains(player) && b.contains(old), "favorites: kept; engine classes count for every game and version");
    check(b.toggle(other) && a.toggle(player) && Favorites(file, second).contains(other) && !Favorites(file, first).contains(player), "favorites: two games do not undo each other");
    for (const char* name : {"GameObject", "Transform", "Camera"}) b.toggle({&handles[0], "UnityEngine", name, "UnityEngine.dll"});
    check(b.toggle(other) && Favorites(file, first).among(all).empty(), "favorites: common ones do not come back");
    std::ofstream(g_folder / "taken") << "";
    Favorites nowhere(g_folder / "taken" / "f.json", g_folder / "taken" / "g.json");
    check(!nowhere.toggle(player) && !nowhere.contains(player), "favorites: a failed save changes nothing");
}

// A game with one class, which may or may not be loaded, that has two overloads of Hit and a method that cannot be monitored.
struct Watched : IRuntime {
    int codes[8]{};
    int base = 0;  // changes when the class is loaded again
    bool loaded = true;
    std::vector<WatchInfo> on;
    std::string log;
    std::vector<MethodInfo> all() {
        std::vector<MethodInfo> out(3);
        for (int i = 0; i < 3; ++i) out[i].handle = &codes[base + i], out[i].has_code = true, out[i].name = i < 2 ? "Hit" : "Odd";
        out[0].params = {{"a", "System.Int32"}};
        out[1].params = {{"a", "System.Int32"}, {"b", "System.Single"}};
        return out;
    }
    ClassInfo cls() { return {&codes[7], "Game", "Player", "Game.dll"}; }
    const char* backend() const override { return "fake"; }
    std::vector<ClassInfo> classes() override { return loaded ? std::vector{cls()} : std::vector<ClassInfo>{}; }
    std::vector<MethodInfo> methods(const ClassInfo&) override { return all(); }
    ClassInfo find_class(const std::string& name) override { return loaded && name == "Game.Player" ? cls() : ClassInfo{}; }
    std::string watch(const ClassInfo& c, const MethodInfo& m) override {
        if (m.name == "Odd") return "refused";
        WatchInfo w;
        w.method = m.handle, w.label = c.name + "." + m.name;
        on.push_back(w);
        return {};
    }
    void unwatch(Handle m) override { std::erase_if(on, [m](const WatchInfo& w) { return w.method == m; }); }
    std::string set_condition(Handle m, const std::string& text) override {
        for (auto& w : on) if (w.method == m) w.condition = text;
        return {};
    }
    std::vector<WatchInfo> watches() override { return on; }
    void write_log(LogKind, LogSource, std::string text) override { log += text + "\n"; }

    MethodHits find_methods(const MemberSearch&) override { return {}; }
    FieldHits find_fields(const MemberSearch&) override { return {}; }
    std::vector<Row> statics(const ClassInfo&) override { return {}; }
    ObjectView inspect(const ObjectPtr&, std::size_t) override { return {}; }
    Life life_of(const ObjectPtr&) override { return Life::Plain; }
    std::vector<Instance> instances(const ClassInfo&, std::string&) override { return {}; }
    std::string write(const ObjectPtr&, const FieldInfo&, const Argument&) override { return {}; }
    Row read_field(const ObjectPtr&, const FieldInfo&, std::string&) override { return {}; }
    Property read_property(const ObjectPtr&, const Property& p) override { return p; }
    std::string write_property(const ObjectPtr&, const Property&, const Argument&) override { return {}; }
    InvokeResult invoke(const ObjectPtr&, const MethodInfo&, const std::vector<Argument>&) override { return {}; }
    std::vector<Handle> object_params(const MethodInfo&) override { return {}; }
    bool accepts(Handle, const ObjectPtr&) override { return false; }
    std::string capture_game_log() override { return {}; }
    void set_filter(const InstanceFilter&) override {}
    InstanceFilter::Parent parent_of() const override { return [](void*) -> void* { return nullptr; }; }
    void take_log(std::vector<LogEntry>&) override {}
    ClassInfo class_info(Handle) override { return {}; }
    std::vector<FieldInfo> fields(const ClassInfo&) override { return {}; }
    CallResult get(const ObjectPtr&, const FieldInfo&) override { return {}; }
    std::string set(const ObjectPtr&, const FieldInfo&, const Value&) override { return {}; }
    int fit(const MethodInfo&, const std::vector<Value>&, std::string&) override { return 0; }
    CallResult call(const ObjectPtr&, const MethodInfo&, const std::vector<Value>&) override { return {}; }
    CallResult allocate(const ClassInfo&) override { return {}; }
    CallResult type_object(const ClassInfo&) override { return {}; }
    CallResult objects(const ClassInfo&, std::vector<Value>&) override { return {}; }
    Handle class_of(const ObjectPtr&) override { return nullptr; }
    CallResult make_array(const ClassInfo&, std::size_t) override { return {}; }
    std::string fill_array(const ObjectPtr&, const void*, std::size_t) override { return {}; }
    bool call_engine(const char*, const ObjectPtr&, bool, void*) override { return false; }
    bool is_array(Handle) override { return false; }
    std::size_t array_length(const ObjectPtr&) override { return 0; }
    CallResult get_element(const ObjectPtr&, std::size_t) override { return {}; }
    std::string set_element(const ObjectPtr&, std::size_t, const Value&) override { return {}; }
    std::string text_of(const ObjectPtr&) override { return {}; }
    std::string observe(const ClassInfo&, const MethodInfo&, std::shared_ptr<CallObserver>) override { return {}; }
    void unobserve(const CallObserver*) override {}
    bool stop_watching() override { return true; }
    void collect() override {}
};

// A game with a few classes that know each other.
struct Village : Watched {
    struct Made { std::string space, name; int parent; std::vector<FieldInfo> fields; std::vector<MethodInfo> methods; };
    static FieldInfo field(const char* name, const char* type, bool fixed = false) { FieldInfo f; f.name = name, f.type = type, f.is_static = fixed; return f; }
    static MethodInfo method(const char* name, const char* gives, std::vector<ParamInfo> params = {}, bool fixed = false) {
        MethodInfo m;
        m.has_code = true, m.name = name, m.return_type = gives, m.params = std::move(params), m.is_static = fixed;
        return m;
    }
    std::vector<Made> all_{
        {"UnityEngine", "Object", -1, {}, {method("get_name", "System.String"), method("set_name", "System.Void", {{"value", "System.String"}})}},
        {"UnityEngine", "Component", 0, {}, {method("get_transform", "UnityEngine.Transform"), method("GetComponent", "UnityEngine.Component", {{"type", "System.Type"}})}},
        {"UnityEngine", "Transform", 1, {}, {method("get_position", "UnityEngine.Vector3"), method("set_position", "System.Void", {{"value", "UnityEngine.Vector3"}}), method("Find", "UnityEngine.Transform", {{"n", "System.String"}})}},
        {"UnityEngine", "GameObject", 0, {}, {method("get_transform", "UnityEngine.Transform"), method("GetComponent", "UnityEngine.Component", {{"type", "System.Type"}})}},
        {"System", "ValueType", -1, {}, {method("Equals", "System.Boolean", {{"o", "System.Object"}})}},
        {"UnityEngine", "Vector3", 4, {field("x", "System.Single"), field("y", "System.Single"), field("zero", "UnityEngine.Vector3", true)}, {method("Normalize", "System.Void")}},
        {"Game", "Player", 1, {field("health", "System.Int32"), field("friends", "Game.Player[]"), field("bag", "System.Collections.Generic.List<Game.Item>"), field("Instance", "Game.Player", true), field("<Age>k__BackingField", "System.Int32")},
         {method("Hit", "System.Void", {{"damage", "System.Int32"}, {"from", "Game.Player"}}), method("Move", "System.Void", {{"by", "UnityEngine.Vector3"}}), method("Move", "System.Void", {{"by", "UnityEngine.Vector3"}, {"speed", "System.Single"}}),
          method("Jump", "System.Boolean"), method("Spawn", "Game.Player", {{"count", "System.Int32"}}, true), method("TryGet", "System.Boolean", {{"id", "System.Int32"}, {"item", "Game.Item&", ParamInfo::Out}}), method(".ctor", "System.Void", {{"name", "System.String"}}),
          method("Travel", "System.Void", {{"firstDestination", "UnityEngine.Vector3"}, {"secondDestination", "UnityEngine.Vector3"}, {"thirdDestination", "UnityEngine.Vector3"}, {"travelTimeInSeconds", "System.Single"}, {"companion", "Game.Player"}})}},
        {"Game", "Item", -1, {field("price", "System.Int32")}, {}},
        {"Game.Ui", "PlayerBar", 1, {}, {}},
    };
    ClassInfo at(int i) { return i < 0 ? ClassInfo{} : ClassInfo{&all_[static_cast<std::size_t>(i)], all_[static_cast<std::size_t>(i)].space, all_[static_cast<std::size_t>(i)].name, "Game.dll"}; }
    std::vector<ClassInfo> classes() override { std::vector<ClassInfo> out; for (int i = 0; i < static_cast<int>(all_.size()); ++i) out.push_back(at(i)); return out; }
    ClassInfo find_class(const std::string& name) override { for (const auto& c : classes()) if (c.full_name() == name) return c; return {}; }
    ClassInfo class_info(Handle h) override { return at(static_cast<int>(static_cast<Made*>(h) - all_.data())); }
    std::vector<FieldInfo> fields(const ClassInfo& c) override { return static_cast<Made*>(c.handle)->fields; }
    std::vector<MethodInfo> methods(const ClassInfo& c) override { return static_cast<Made*>(c.handle)->methods; }
    InstanceFilter::Parent parent_of() const override {
        static const Made* first;
        first = all_.data();
        return [](void* h) -> void* { const int p = static_cast<Made*>(h)->parent; return p < 0 ? nullptr : const_cast<Made*>(first + p); };
    }
};

static void engine_tests() {
    struct Level : Village {
        Features features() const override { Features f; f.actors = true; return f; }
    } unreal;
    Village unity;
    const std::vector<std::filesystem::path> folders{g_folder / "mod", g_folder / "shared"};
    for (const auto& f : folders) std::filesystem::create_directories(f);
    write("mod/unity-mine.lua", "return {}");
    for (const char* name : {"both", "unity-a", "unreal-a", "fmod-sounds"}) write((std::string("shared/") + name + ".lua").c_str(), "return {}");
    const auto items = [&](IRuntime& rt, std::string text) { return code::Completer(rt).items(code::look(text, text.size()), folders); };
    const auto names = [&](IRuntime& rt, const char* text) {
        std::string out;
        for (const auto& i : items(rt, text)) out += (out.empty() ? "" : " ") + i.label;
        return out;
    };
    same(names(unity, "require('"), "both fmod-sounds unity-a unity-mine", "engines: modules for Unity");
    same(names(unreal, "require('"), "both unity-mine unreal-a", "engines: modules for Unreal, and all that a mod has itself");
    const auto about = [&](IRuntime& rt, const char* text, const char* name) {
        std::string out;
        int count = 0;
        for (const auto& i : items(rt, text)) if (i.label == name) out = i.doc, ++count;
        return std::to_string(count) + (out.find("System.Type") != out.npos ? " type" : "") + (out.find("GameObject") != out.npos ? " go" : "") + (out.find("Actor") != out.npos ? " actor" : "");
    };
    same(about(unity, "Lens.", "typeof") + ", " + about(unreal, "Lens.", "typeof"), "1 type, 1", "engines: typeof is explained for each, once");
    same(about(unity, "Lens.pick().", "object") + ", " + about(unreal, "Lens.pick().", "object"), "1 go, 1 actor", "engines: so is what the mouse points at");
    same(names(unity, "Lens.") == names(unreal, "Lens.") ? "same" : "different", "same", "engines: the functions are the same");
    const std::string call = "Lens.typeof(";
    const auto shown = code::Completer(unreal).signatures(code::look(call, call.size()), folders);
    check(shown.size() == 1 && shown[0].doc.find("System.Type") == std::string::npos, "engines: also while the parameters are written");
}

static void hint_tests() {
    Village game;
    code::Completer completer(game);
    const std::vector<std::filesystem::path> folders{g_folder / "lib"};
    std::filesystem::create_directories(g_folder / "lib");
    write("lib/smoke.lua", "-- Smoke for everyone.\nlocal smoke = {}\nlocal function inner() end\n-- Lets it out.\nfunction smoke.start(options, size) end\nsmoke.most = 3\nfunction smoke.close() end\nreturn smoke\n");
    // The first suggestions at |, apart.
    const auto offer = [&](std::string text, std::size_t most = 6) {
        const std::size_t at = text.find('|');
        text.erase(at, 1);
        const code::Query q = code::look(text, at);
        const auto items = completer.items(q, folders);
        std::string out;
        for (const int i : code::choose(items, q.typed, most)) out += (out.empty() ? "" : " ") + items[static_cast<std::size_t>(i)].label;
        return out;
    };
    const auto call = [&](std::string text) {
        const std::size_t at = text.find('|');
        text.erase(at, 1);
        const code::Query q = code::look(text, at);
        std::string out;
        for (const auto& s : completer.signatures(q, folders)) {
            out += (out.empty() ? "" : " / ") + s.before + "(";
            for (std::size_t p = 0; p < s.params.size(); ++p) out += (p ? ", " : "") + (static_cast<int>(p) == q.argument ? "[" + s.params[p] + "]" : s.params[p]);
            out += ")" + s.after;
        }
        return out;
    };
    const std::string player = "local Player = Lens.class('Game.Player')\n";
    same(offer("Lens.hoo|"), "hook", "hints: functions of Lens");
    same(offer("Lens.class('Play|"), "Game.Player Game.Ui.PlayerBar", "hints: classes, by their own name first");
    same(offer("Lens.class('Game.U|"), "Game.Ui.PlayerBar", "hints: classes by namespace");
    same(offer("x = 'Play|") + offer("-- Lens.|") + offer("Lens.class('A')|") + offer("local pl|") + offer("print('a' .. 'Lens.|"), "", "hints: none in other texts, comments and new names");
    same(offer(player + "Player.|"), "Instance Spawn", "hints: static members of a class");
    same(offer(player + "local p = Lens.instances(Player)[1]\np.|", 20), "bag friends GetComponent health Hit Jump Move name transform Travel TryGet", "hints: members of an object, inherited ones too");
    same(offer(player + "local p = Player.Instance\np:|", 20), "GetComponent Hit Jump Move Travel TryGet", "hints: only methods behind a colon");
    same(offer(player + "Player.Spawn(3).transform.position.|"), "x y", "hints: through calls and properties to a struct");
    same(offer(player + "for i, p in ipairs(Lens.instances(Player)) do\n  p.he|"), "health", "hints: loops");
    same(offer(player + "for i, p in pairs(Player.Instance.friends) do p.he|"), "health", "hints: arrays of the game");
    same(offer(player + "local item = Player.Instance.bag[0]\nitem.|"), "price", "hints: elements of a list");
    same(offer(player + "local p\nfunction onEnable()\n  p = Player('x')\nend\nfunction onDisable()\n  p.he|"), "health", "hints: assigned in another function");
    same(offer(player + "local p = Player.Instance\ndo\n  local p = 5\nend\np.he|"), "health", "hints: a closed block does not count");
    same(offer("local t = Lens.pick().object:GetComponent(Lens.typeof(Lens.class('Game.Player')))\nt.he|"), "health", "hints: GetComponent gives what was asked for");
    check(offer(player + "Lens.hook(Player, 'Mo|") == "Move(Vector3) Move(Vector3,Single)" && offer(player + "Lens.hook(Player, 'Hi|") == "Hit", "hints: overloads are written out", offer(player + "Lens.hook(Player, 'Mo|"));
    const std::string hooked = player + "Lens.hook(Player, 'Hit', function(call)\n  ";
    same(offer(hooked + "call.|"), "self args result method", "hints: what a hook gets");
    same(offer(hooked + "call.self.he|") + " " + offer(hooked + "call.args[2].he|") + offer(hooked + "call.args[1].he|"), "health health", "hints: object and arguments of a hooked call");
    same(offer(player + "Lens.hook(Player, 'Hit', { leave = function(c) c.self.he|"), "health", "hints: the same in a table");
    same(offer("Lens.onKey('F', function(hit)\n  if hit then hit.object.tr|"), "transform", "hints: what the mouse points at");
    same(offer("local s = 'a'\ns:up|") + " " + offer("math.fl|") + " " + offer("local t = createTimer()\nt.Int|"), "upper floor Interval", "hints: Lua itself");
    same(offer("require('|") + " " + offer("local s = require('smoke')\ns.|"), "smoke start most close", "hints: modules and what is in them");
    same(offer("local t = { }\nt.speed = 3\nt.name = 1\nt.|"), "name speed", "hints: a table of the script, by what it uses elsewhere");
    check(offer("local walking = 1\nwal|") == "walking" && offer("wal|\nfunction walk() end") == "walk" && offer("func|") == "function", "hints: words");
    check(offer("1.|").empty() && offer("|").empty() && offer(".|").empty() && offer(")).|").empty() && offer("a.b.c(|").empty() && offer("local x = x\nx.|").empty(), "hints: nonsense is harmless");

    same(call(player + "Player.Instance:Hit(5, |"), "Hit(Int32 damage, [Player from])", "hints: parameters of a method");
    same(call(player + "Player.Instance:Move(v, |"), "Move(Vector3 by, [Single speed]) / Move(Vector3 by)", "hints: overloads that fit come first");
    same(call(player + "Player.Instance:TryGet(|"), "TryGet([Int32 id]) : Boolean, Item item", "hints: out parameters are given back");
    same(call(player + "Player(|"), "Player([String name])", "hints: constructors");
    same(call("Lens.play('a', { volume = 1, |"), "Lens.play(file, [options])", "hints: within options");
    check(call("Lens.hook(a, 'b', function(c)\n  |").empty() && call("f(1)|").empty(), "hints: not in the body of a handler");
    same(call("local function add(a, b) end\nadd(1, |") + " " + call("require('smoke').start(|"), "(a, [b]) start([options], size)", "hints: functions of scripts and modules");

    const auto made = [&](std::string text, const char* label, char next = 0) {
        const std::size_t at = text.find('|');
        text.erase(at, 1);
        const code::Query q = code::look(text, at);
        for (const auto& i : completer.items(q, folders))
            if (i.label == label) {
                const auto [out, back] = code::insertion(i, q, next);
                return out + "<" + std::to_string(back);
            }
        return std::string("none");
    };
    check(made(player + "Player.Instance:|", "Jump") == "Jump()<0" && made(player + "Player.Instance:|", "Hit") == "Hit()<1" && made(player + "Player.Instance:|", "Hit", '(') == "Hit<0" &&
          made("Lens.class('|", "Game.Player") == "Game.Player'<0" && made("Lens.class('|", "Game.Player", '\'') == "Game.Player<0", "hints: parentheses and quotes");
    check(code::short_type("System.Collections.Generic.Dictionary<System.String,UnityEngine.Object[]>&") == "Dictionary<String,Object[]>&", "hints: short names of types");

    std::string big;
    for (int i = 0; i < 20000; ++i) big += "local value" + std::to_string(i) + " = { x = 1, name = 'text' } -- note\n";
    LARGE_INTEGER a, b, f;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&a);
    for (int i = 0; i < 10; ++i) code::look(big + "value5.", big.size() + 7);
    QueryPerformanceCounter(&b);
    std::printf("     looking at 20000 lines: %.2f ms\n", static_cast<double>(b.QuadPart - a.QuadPart) * 100 / static_cast<double>(f.QuadPart));

    // The window
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(1600, 900);
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    EditorView view(g_folder);
    view.assist(game);
    write("h.lua", "");
    view.open("h.lua");
    for (int i = 0; i < 5; ++i) frame(view);
    const auto wait = [&] { for (int i = 0; i < 4; ++i) run_posted(), frame(view); };
    const auto text = [&] { press(view, ImGuiKey_S, true); return on_disk("h.lua"); };
    type(view, "local P = Lens.cl");
    wait();
    press(view, ImGuiKey_Enter);
    same(text(), "local P = Lens.class()", "hints: Enter takes a member, with parentheses");
    type(view, "'Playe");
    wait();
    press(view, ImGuiKey_DownArrow);
    press(view, ImGuiKey_UpArrow);
    press(view, ImGuiKey_Tab);
    same(text(), "local P = Lens.class('Game.Player')", "hints: Tab takes a class and closes the text");
    press(view, ImGuiKey_End);
    type(view, "\nP.Instance.Ju");
    wait();
    press(view, ImGuiKey_Tab);
    same(text(), "local P = Lens.class('Game.Player')\nP.Instance:Jump()", "hints: a dot before a method becomes a colon");
    press(view, ImGuiKey_Z, true);
    same(text(), "local P = Lens.class('Game.Player')\nP.Instance.Ju", "hints: Ctrl+Z takes it back");
    press(view, ImGuiKey_End);
    type(view, "m");
    wait();
    press(view, ImGuiKey_Escape);
    press(view, ImGuiKey_Enter);
    same(text(), "local P = Lens.class('Game.Player')\nP.Instance.Jum\n", "hints: Escape closes the list, then Enter is a new line");
    type(view, "prin");
    wait();
    press(view, ImGuiKey_Enter);
    type(view, "prin");
    wait();
    press(view, ImGuiKey_Tab);
    same(text(), "local P = Lens.class('Game.Player')\nP.Instance.Jum\nprin\nprint()", "hints: for words only Tab");
    press(view, ImGuiKey_End);
    type(view, "\nP.");
    press(view, ImGuiKey_Enter);
    type(view, "x");
    wait();
    check(text().ends_with("P.\nx"), "hints: nothing in the way while the game has not answered");
    ImGuiWindow* before = ImGui::FindWindowByName("##hints-editor");
    type(view, "\nP.Instance:");
    wait();
    ImGuiWindow* list = ImGui::FindWindowByName("##hints-editor");
    check(before && list && list->Active, "hints: the list is there");
    if (list) {
        io.AddMousePosEvent(list->Pos.x + 30, list->Pos.y + 4 + ImGui::GetFontSize() * 1.25f * 1.5f);  // the second row
        frame(view);
        io.AddMouseButtonEvent(0, true);
        frame(view);
        frame(view);
        io.AddMouseButtonEvent(0, false);
        for (int i = 0; i < 4; ++i) frame(view);
        type(view, "7");
        same(text().substr(text().rfind('\n') + 1), "P.Instance:Hit(7)", "hints: a click takes a row, and typing goes on");
    }
    press(view, ImGuiKey_End);
    type(view, "\n");
    press(view, ImGuiKey_Space, true);
    wait();
    list = ImGui::FindWindowByName("##hints-editor");
    check(list && list->Active, "hints: Ctrl+Space opens the list");
    press(view, ImGuiKey_Escape);
    check(list && !list->Active && view.is_open(), "hints: and Escape closes it");
    type(view, "P.Instance:Travel(1, ");
    wait();
    for (const float across : {1600.0f, 500.0f}) {
        io.DisplaySize.x = across;
        for (int i = 0; i < 3; ++i) wait();
        const ImGuiWindow* tip = ImGui::FindWindowByName("##call-editor");
        check(tip && tip->Active && tip->Pos.x >= 0 && tip->Pos.x + tip->Size.x <= across && tip->ContentSize.x <= tip->Size.x, "hints: long parameters stay on the screen");
    }
    run_posted();
    ImGui::DestroyContext();
}

static void console_tests() {
    struct Talking : Watched {
        std::vector<LogEntry> said;
        void say(LogKind kind, LogSource source, std::string text) { LogEntry e; e.kind = kind, e.source = source, e.text = std::move(text); said.push_back(std::move(e)); }
        void take_log(std::vector<LogEntry>& out) override { out = std::exchange(said, {}); }
    } game;
    {
        LogTap tap(game);
        std::vector<LogEntry> got;
        const auto flood = [&](int lines) {
            for (int i = 0; i < lines; ++i) game.say(LogKind::Info, LogSource::Game, std::to_string(i));
            tap.take(got);
            return got.size();
        };
        check(flood(7000) == 5000 && got.back().text == "6999", "log: 5000 lines wait for the panel");
        tap.keep(20000);
        check(flood(7000) == 7000 && flood(30000) == 20000, "log: more can wait if the user wants that");
        tap.keep(1000);
        check(flood(7000) == 1000 && tap.after(0).size() == 5000, "log: or fewer, which does not concern the AI");
    }
    LogTap tap(game);
    ConsoleOutput out;
    const auto shown = [&] { std::string all; for (const auto& l : out.lines()) all += (l.typed ? "T" : l.kind == LogKind::Error ? "E" : " ") + l.text + "|"; return all; };
    game.say(LogKind::Info, LogSource::Script, "> 1 + 1");
    game.say(LogKind::Info, LogSource::Script, "[console] 2");
    game.say(LogKind::Info, LogSource::Script, "[General/a.lua] not from here");
    game.say(LogKind::Info, LogSource::Game, "[console] the game says so");
    game.say(LogKind::Error, LogSource::Script, "[console] console:1: no");
    out.read(tap);
    out.read(tap);
    same(shown(), "T> 1 + 1| 2|Econsole:1: no|", "console: shows what was typed and its results, once");
    std::vector<LogEntry> log;
    tap.take(log);
    check(log.size() == 5, "console: the log still gets everything");
    game.say(LogKind::Info, LogSource::Script, "> local a = 1\nprint(a)");
    game.say(LogKind::Info, LogSource::Script, "[console] a\nb");
    out.read(tap);
    check(shown().ends_with("T> local a = 1 ...| a\nb|"), "console: whole programs by their first line, results in full");
    out.clear();
    out.read(tap);
    check(out.empty(), "console: stays cleared");
    std::string wide;
    for (int i = 0; i < 3000; ++i) wide += "\xE4\xB8\xAD";
    game.say(LogKind::Info, LogSource::Script, "[console] x" + wide);
    for (int i = 0; i < 300; ++i) game.say(LogKind::Info, LogSource::Script, "[console] " + std::to_string(i));
    out.read(tap);
    check(out.lines().size() == 200 && out.lines().back().text == "299", "console: keeps the last 200 lines");
    game.say(LogKind::Info, LogSource::Script, "[console] x" + wide);
    out.read(tap);
    const std::string cut = out.lines().back().text;
    check(cut.size() < 4010 && cut.ends_with("\xAD ..."), "console: long results are cut between characters");

    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(800, 600);
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    float wanted = 0, most = 0, scroll = 0, end = 0;
    char field[8]{};
    bool focus = false;
    const auto draw = [&] {
        for (int i = 0; i < 4; ++i) {
            ImGui::NewFrame();
            ImGui::SetNextWindowSize(ImVec2(400, 500));
            ImGui::Begin("w");
            wanted = out.height(ImGui::GetContentRegionAvail().x, 1000), most = out.height(ImGui::GetContentRegionAvail().x, 150);
            if (!out.empty()) out.draw(most);
            if (i == 0 && focus) ImGui::SetKeyboardFocusHere();
            ImGui::InputText("##in", field, sizeof field);
            for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows) if (std::string(w->Name).find("##output") != std::string::npos) scroll = w->Scroll.y, end = w->ScrollMax.y;
            ImGui::End();
            ImGui::Render();
        }
    };
    draw();
    check(wanted >= 1000 && most == 150 && end > 0 && scroll >= end - 1, "console: many results scroll, and the last one is in view");
    out.clear();
    game.say(LogKind::Info, LogSource::Script, "[console] 5");
    out.read(tap);
    draw();
    check(wanted < 40 && end == 0, "console: one result takes one line", std::to_string(wanted) + " " + std::to_string(end));

    // The menu, while the keyboard is in the field: its last entry clears.
    focus = true;
    draw();
    focus = false;
    const bool typing = ImGui::GetIO().WantTextInput;
    ImVec2 at;
    for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows) if (std::string(w->Name).find("##output") != std::string::npos) at = ImVec2(w->Pos.x + 8, w->Pos.y + 10);
    const auto click = [&](ImVec2 where, int button) {
        io.AddMousePosEvent(where.x, where.y);
        draw();
        io.AddMouseButtonEvent(button, true);
        draw();
        io.AddMouseButtonEvent(button, false);
        draw();
    };
    click(at, 1);
    const auto& popups = ImGui::GetCurrentContext()->OpenPopupStack;
    const ImGuiWindow* menu = popups.empty() ? nullptr : popups[0].Window;
    check(typing && menu, "console: a right click opens the menu while typing");
    if (menu) click(ImVec2(menu->Pos.x + 20, menu->Pos.y + menu->Size.y - 14), 0);
    check(out.empty(), "console: the menu clears it");
    ImGui::DestroyContext();
}

static void log_file_tests() {
    namespace fs = std::filesystem;
    const fs::path folder = g_folder / "logs";
    const auto text = [](const fs::path& file) {
        std::string all;
        script::read_file(file, all);
        std::erase(all, '\r');
        return all;
    };
    const auto backups = [&](const std::wstring& stem) {
        std::vector<fs::path> out;
        for (const auto& it : fs::directory_iterator(folder))
            if (it.path().filename().wstring().starts_with(stem + L"-backup-")) out.push_back(it.path());
        return out;
    };
    const auto entry = [](LogKind kind, LogSource source, std::string said) {
        LogEntry e;
        e.kind = kind, e.source = source, e.text = std::move(said);
        FILETIME t;
        GetSystemTimeAsFileTime(&t);
        e.time = (static_cast<std::uint64_t>(t.dwHighDateTime) << 32) | t.dwLowDateTime;
        return e;
    };
    // Without the times
    const auto plain = [](const std::string& all) {
        std::string out;
        for (std::size_t at = 0; at < all.size();) {
            const std::size_t end = std::min(all.find('\n', at), all.size());
            std::string line = all.substr(at, end - at);
            if (line.starts_with("Log file ")) line = line.substr(0, line.find(','));
            else if (line.size() > 25 && line[0] == '[' && line[24] == ']') line = line.substr(25);
            out += line + "|";
            at = end + 1;
        }
        return out;
    };
    {
        LogFile log(folder, L"\u6e38\u620f");
        log.write(entry(LogKind::Info, LogSource::Game, "too early"));
        check(!fs::exists(folder), "log file: nothing before it is opened");
        check(log.open() && log.path() == folder / L"\u6e38\u620f.log", "log file: opens");
        log.write(entry(LogKind::Info, LogSource::Game, "hello"));
        log.write(entry(LogKind::Warning, LogSource::Script, "[a.lua] two\r\nlines"));
        log.write(entry(LogKind::Call, LogSource::Call, "Player.Jump()"));
        log.set_calls(true);
        LogEntry inner = entry(LogKind::Call, LogSource::Call, "Player.Land()");
        inner.depth = 1, inner.caller = "Player.Update";
        log.write(inner);
        LogEntry bad = entry(LogKind::Error, LogSource::Game, "None");
        bad.caller = "A.b", bad.stack = std::make_shared<const std::vector<std::string>>(std::vector<std::string>{"A.b", "C.d"});
        log.write(bad);
        const std::string so_far = "Log file open|LogGame: hello|LogScript: Warning: [a.lua] two|lines|LogCall: Verbose:   Player.Land()   <- Player.Update|LogGame: Error: None|\tA.b|\tC.d|";
        same(plain(text(log.path())), so_far, "log file: everything is there while it is still open");
        LogFile second(folder, L"\u6e38\u620f");
        check(second.open() && second.path().filename() == L"\u6e38\u620f_2.log", "log file: a second copy of the game has its own");
        const fs::path file = log.path();
        log.close();
        log.write(entry(LogKind::Info, LogSource::Game, "too late"));
        same(plain(text(file)), so_far + "Log file closed|", "log file: says that it was closed");
    }
    {
        LogFile log(folder, L"\u6e38\u620f");
        check(log.open(), "log file: opens again");
        const auto old = backups(L"\u6e38\u620f");
        check(old.size() == 1 && text(old[0]).find("hello") != std::string::npos && text(log.path()).find("hello") == std::string::npos, "log file: keeps the one of the last time");
    }
    {
        LogFile log(folder, L"small", 300);
        log.open();
        for (int i = 0; i < 200; ++i) log.write(entry(LogKind::Info, LogSource::Game, "line " + std::to_string(i)));
        check(backups(L"small").size() == LogFile::kBackups, "log file: only the newest backups stay", std::to_string(backups(L"small").size()));
        check(fs::file_size(log.path()) < 500, "log file: starts a new one when it is too large");
        std::string all = text(log.path());
        for (const auto& b : backups(L"small")) all += text(b);
        check(all.find("line 199\n") != std::string::npos && all.find("line 180\n") != std::string::npos && all.find("line 0\n") == std::string::npos, "log file: the newest lines stay");
    }
}

static void console_hint_tests() {
    struct Talking : Village {
        std::vector<LogEntry> said;
        void say(std::string text) { LogEntry e; e.kind = LogKind::Info, e.source = LogSource::Script, e.text = std::move(text); said.push_back(std::move(e)); }
        void take_log(std::vector<LogEntry>& out) override { out = std::exchange(said, {}); }
    } game;
    LogTap tap(game);
    ConsoleOutput out([](const std::string& code) { return code.find("wrong") == code.npos; });
    ConsoleInput input;
    input.assist(game);
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(1000, 660);
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    std::vector<std::string> ran;
    bool first = true;
    const auto frame = [&] {
        io.DeltaTime = 1.0f / 60;
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(500, 600));  // at the bottom, as in the panel
        ImGui::SetNextWindowSize(ImVec2(400, 80));
        ImGui::Begin("w");
        if (first) ImGui::SetKeyboardFocusHere();
        first = false;
        out.read(tap);
        if (const auto code = input.draw(-60, out.code(), g_folder / "lib")) {
            ran.push_back(*code);
            game.say("> " + *code);
        }
        ImGui::SameLine();
        ImGui::Button("next");
        ImGui::End();
        ImGui::Render();
    };
    const auto wait = [&] { for (int i = 0; i < 5; ++i) run_posted(), frame(); };
    const auto type = [&](const char* text) {
        for (const char* c = text; *c; ++c) io.AddInputCharacter(static_cast<unsigned char>(*c)), frame();
        wait();
    };
    const auto press = [&](ImGuiKey key) {
        io.AddKeyEvent(key, true);
        frame();
        io.AddKeyEvent(key, false);
        wait();
    };
    const auto list = [&] { const ImGuiWindow* w = ImGui::FindWindowByName("##hints-console"); return w && w->Active ? w : nullptr; };
    wait();
    type("H = Lens.cl");
    check(list() && list()->Pos.y + list()->Size.y <= 628, "console hints: the list is above the field when there is no room below", list() ? std::to_string(list()->Pos.y) + " " + std::to_string(list()->Size.y) : "no list");
    press(ImGuiKey_Tab);
    type("'Playe");
    press(ImGuiKey_Tab);
    same(input.text(), "H = Lens.class('Game.Player')", "console hints: functions and classes");
    press(ImGuiKey_Enter);
    check(ran.size() == 1 && ran[0] == "H = Lens.class('Game.Player')" && input.text().empty(), "console hints: Enter runs it");
    type("H.Inst");
    check(list(), "console hints: variables of earlier lines are known");
    press(ImGuiKey_Enter);
    check(ran.size() == 2 && ran[1] == "H.Inst" && !list(), "console hints: Enter runs what is there, even with a list");
    type("H.Instance.");
    press(ImGuiKey_DownArrow);
    press(ImGuiKey_DownArrow);
    press(ImGuiKey_UpArrow);
    check(input.text() == "H.Instance." && list(), "console hints: arrow keys move in the list");
    press(ImGuiKey_Tab);
    same(input.text(), "H.Instance.friends", "console hints: Tab takes what was chosen");
    press(ImGuiKey_UpArrow);
    same(input.text(), "H.Inst", "console hints: without a list they go through earlier lines");
    check(!list(), "console hints: which opens no list");
    press(ImGuiKey_UpArrow);
    same(input.text(), "H = Lens.class('Game.Player')", "console hints: and further back");
    press(ImGuiKey_DownArrow);
    press(ImGuiKey_DownArrow);
    check(input.text().empty(), "console hints: and forward to an empty line", input.text());
    type("H.Instance.Ju");
    press(ImGuiKey_Escape);
    check(!list() && input.text() == "H.Instance.Ju", "console hints: Escape closes the list and keeps the text", input.text());
    press(ImGuiKey_Tab);
    type("m");
    check(input.text() == "H.Instance.Jum" && list(), "console hints: Tab without a list stays in the field", input.text());
    if (const ImGuiWindow* w = list()) {
        io.AddMousePosEvent(w->Pos.x + 30, w->Pos.y + 4 + ImGui::GetFontSize() * 0.6f);
        wait();
        io.AddMouseButtonEvent(0, true);
        wait();
        io.AddMouseButtonEvent(0, false);
        wait();
    }
    same(input.text(), "H.Instance:Jump()", "console hints: a click takes a row");
    type(" -- x");
    same(input.text(), "H.Instance:Jump() -- x", "console hints: and typing goes on");
    press(ImGuiKey_Enter);
    type("H.Instance:Hit(");
    const ImGuiWindow* tip = ImGui::FindWindowByName("##call-console");
    check(tip && tip->Active, "console hints: parameters");
    press(ImGuiKey_Enter);

    game.say("> local L = Lens.class('Game.Player')");
    game.say("> H = wrong");
    wait();
    check(out.code().find("wrong") == std::string::npos && out.code().find("Jump") == std::string::npos, "console hints: only lines that can have set something count");
    type("L.");
    check(!list(), "console hints: what was local is gone");
    press(ImGuiKey_Enter);
    out.forget();
    type("H.");
    check(!list(), "console hints: a reset forgets the variables");
    run_posted();
    ImGui::DestroyContext();
}

static void watch_tests() {
    const auto file = g_folder / "game.json", second = g_folder / "game2.json";
    const auto saved = [&] { const Json j = settings::read(file); const Json* w = j.find("watches"); return w ? w->write() : std::string(); };
    const auto trial = [&] { return settings::on_trial(settings::read(file), "watches"); };
    Json hit;
    Json::parse("[{\"class\": \"Game.Player\", \"assembly\": \"Game.dll\", \"method\": \"Hit\", \"parameters\": [\"System.Int32\", \"System.Single\"], \"condition\": \"a > 1 && b < 2\"}]", hit);
    const std::string line = hit.write();
    {
        Watched rt;
        WatchMemory m(rt, file), other(rt, second);
        m.restore();
        check(rt.on.empty() && rt.log.empty() && !std::filesystem::exists(file), "watches: nothing at first");
        const auto all = rt.all();
        for (int i = 0; i < 2; ++i) rt.watch(rt.cls(), all[i]);
        m.add({{rt.cls(), all[0]}, {rt.cls(), all[1]}});
        other.add({{rt.cls(), all[0]}});
        m.set_condition(all[1].handle, "a > 1 && b < 2");
        m.stop({all[0].handle});
        check(rt.on.size() == 1 && saved() == line, "watches: saved by overload, with the condition", saved());
    }
    {
        Watched rt;
        rt.base = 3;
        WatchMemory m(rt, file);
        m.restore();
        check(rt.on.size() == 1 && rt.on[0].method == &rt.codes[4] && rt.on[0].condition == "a > 1 && b < 2" && m.waiting(rt.on).empty(), "watches: restored");
        check(trial(), "watches: on trial");
        WatchMemory crashed(rt, file);
        rt.on.clear();
        crashed.restore();
        check(rt.on.empty() && crashed.held_back() && crashed.waiting(rt.on).size() == 1 && !crashed.waits_for(rt.classes()), "watches: not restored after a crash");
        crashed.allow();
        crashed.restore();
        check(rt.on.size() == 1, "watches: unless the user wants it");
        crashed.end_trial();
        const bool still = trial();
        crashed.end_trial(true);
        check(still && !trial() && saved() == line, "watches: end of the trial");
    }
    {
        Watched rt;
        rt.loaded = false;
        WatchMemory m(rt, file);
        m.restore();
        check(rt.on.empty() && !m.waits_for(rt.classes()) && m.waiting(rt.on).size() == 1 && saved() == line, "watches: waits for a class");
        rt.loaded = true;
        check(m.waits_for(rt.classes()), "watches: notices the class");
        m.restore();
        check(rt.on.size() == 1 && !m.waits_for(rt.classes()), "watches: starts then");
        rt.on[0].method = &rt.codes[1 + 3];  // the class was loaded again, and the runtime went on by itself
        check(m.waiting(rt.on).empty(), "watches: knows it again");
        m.stop({rt.on[0].method});
        check(rt.on.empty() && saved().empty(), "watches: stopped after that", saved());
    }
    {
        std::ofstream(file, std::ios::binary) << R"({"watches": [{"class": "Game.Player", "method": "Odd"}, {"class": "Game.Player", "method": "Gone"}, {"class": "Game.Player", "method": "Hit", "parameters": ["System.String"]}, {"class": "Game.Player"}, 5]})";
        Watched rt;
        WatchMemory m(rt, file);
        m.restore();
        const auto left = m.waiting(rt.on);
        check(rt.on.empty() && left.size() == 3 && left[0].problem == "refused" && !left[1].problem.empty() && !left[2].problem.empty() && !m.waits_for(rt.classes()), "watches: says what cannot be restored");
        m.forget({left[0].id, left[1].id, left[2].id});
        check(m.waiting(rt.on).empty() && saved().empty(), "watches: forgotten");
    }
}

static void condition_tests() {
    using Type = Condition::Type;
    int thing = 0;
    std::map<std::string, std::pair<Type, Scalar>> names{
        {"damage", {Type::Number, Scalar::of(std::int64_t{12})}}, {"this.speed", {Type::Number, Scalar::of(2.5)}}, {"big", {Type::Number, Scalar::of(std::int64_t{9007199254740993})}},
        {"crit", {Type::Bool, Scalar::of(true)}}, {"name", {Type::Text, Scalar::of(std::string("Big Boss"))}}, {"empty", {Type::Text, Scalar{}}}, {"target", {Type::Object, Scalar{}}},
        {"this", {Type::Object, Scalar::of(static_cast<const void*>(&thing))}}, {"mood", {Type::Enum, Scalar::of(std::int64_t{7})}}, {"gone.hp", {Type::Number, Scalar{}}},
        {"伤害", {Type::Number, Scalar::of(std::int64_t{3})}}, {"nan", {Type::Number, Scalar::of(std::nan(""))}}, {"return", {Type::Number, Scalar::of(std::int64_t{5})}}, {"return.ok", {Type::Bool, Scalar::of(false)}}};
    const Condition::Resolve resolve = [&](const std::string& path, Condition::Variable& out, std::string& error) {
        const auto at = names.find(path);
        if (at == names.end()) return error = "unknown " + path, false;
        out.type = at->second.first;
        out.late = path.starts_with("return");
        out.read = [&value = at->second.second](const hook::Frame&) { return value; };
        out.member = [](const std::string& n) { return n == "Angry" ? std::optional<std::int64_t>(7) : n == "Calm" ? std::optional<std::int64_t>(0) : std::nullopt; };
        return true;
    };
    // At the start of the call: yes, no, or not known yet; then after it.
    const auto run = [&](const char* text) -> std::string {
        std::string error;
        const auto c = Condition::parse(text, resolve, error);
        if (!c) return error.empty() ? "no message" : "error";
        Condition::Values values;
        const hook::Frame frame{};
        const auto first = c->enter(frame, values);
        return std::string(!first ? "later " : "") + (first.value_or(false) || (!first && c->leave(frame, values)) ? "yes" : "no");
    };
    for (const auto& [text, expected] : std::initializer_list<std::pair<const char*, const char*>>{
             {"damage > 10", "yes"}, {"damage>12", "no"}, {"damage >= 12 && this.speed < 2.6f", "yes"}, {"10 < damage", "yes"}, {"damage = 12", "yes"}, {"damage == 0xC", "yes"}, {"damage > -1", "yes"},
             {"this.speed == 2.5", "yes"}, {"damage < 1.5e1", "yes"}, {"big == 9007199254740992", "no"}, {"crit", "yes"}, {"!crit", "no"}, {"crit == false", "no"},
             {"damage < 5 || crit && damage != 12", "no"}, {"(damage < 5 || crit) && damage == 12", "yes"}, {"!(damage < 5) && !!crit", "yes"},
             {"name ~ \"boss\"", "yes"}, {"name == \"boss\"", "no"}, {"name == 'Big Boss'", "yes"}, {"name ~ \"a\\\"b\"", "no"}, {"empty == null", "yes"}, {"empty ~ \"x\"", "no"}, {"name != null", "yes"},
             {"target == null", "yes"}, {"this != null && this != target", "yes"}, {"mood == \"Angry\"", "yes"}, {"mood != \"Calm\"", "yes"}, {"mood == 7", "yes"}, {"mood > 6", "yes"},
             {"gone.hp > 0", "no"}, {"gone.hp <= 0", "no"}, {"gone.hp != 3", "yes"}, {"nan > 0", "no"}, {"nan != 0", "yes"}, {"nan == nan", "no"}, {"伤害 == 3", "yes"},
             {"return > 4", "later yes"}, {"return < damage", "later yes"}, {"return > 4 && damage < 5", "no"}, {"return > 4 || crit", "yes"}, {"!(return > 9) && crit", "later yes"}, {"return.ok", "later no"},
             {"damage", "error"}, {"damage >", "error"}, {"damage > \"a\"", "error"}, {"health > 1", "error"}, {"(damage > 1", "error"}, {"damage > 1)", "error"}, {"damage > 1 damage", "error"}, {"name > \"a\"", "error"},
             {"mood == \"Sad\"", "error"}, {"damage == null", "error"}, {"null == null", "error"}, {"null", "error"}, {"name == \"open", "error"}, {"damage & 1", "error"}, {"", "error"}, {"damage > 1x", "error"}, {"crit < true", "error"}, {"damage ~ 1", "error"}}) {
        const std::string got = run(text);
        check(got == expected, (std::string("condition ") + text + (got == expected ? "" : ": " + got)).c_str());
    }
    check(run((std::string(100000, '(') + "crit").c_str()) == "error", "condition: nested too deeply");
}

static void pin_tests() {
    const auto numbers = [](const char* text) {
        float v[Pin::kSeries] = {};
        std::size_t n = 0;
        if (!numbers_in(text, v, n)) return std::string("none");
        std::string out;
        for (std::size_t i = 0; i < n; ++i) out += (i ? " " : "") + std::to_string(static_cast<int>(v[i] * 100));
        return out;
    };
    for (const auto& [text, expected] : std::initializer_list<std::pair<const char*, const char*>>{{"12", "1200"}, {"-2.5", "-250"}, {"1e-1", "10"}, {"true", "100"}, {"7 Angry", "700"}, {"(1, 2.5, -3)", "100 250 -300"},
             {"(1, (2, 3))", "none"}, {"(1, 2, 3, 4, 5)", "none"}, {"()", "none"}, {"null", "none"}, {"", "none"}, {"nan", "none"}, {"0x1F", "none"}, {"(1, …)", "none"}, {"12abc", "none"}})
        check(numbers(text) == expected, (std::string("numbers in ") + text).c_str());

    struct Ref final : ObjectRef {
        const void* identity() const override { return this; }
    };
    Pins pins;
    Pin::Source hp{std::make_shared<Ref>(), {}, std::nullopt}, title{nullptr, {}, std::nullopt};
    hp.field = {&hp, "hp", "System.Int32", 16};
    title.field = {&title, "title", "System.String", 0, true};
    pins.add("Player", hp);
    pins.add("Player", hp);
    pins.add("Game", title);
    check(pins.all().size() == 2 && pins.requests().size() == 2 && pins.find(hp), "pins: added once");
    const std::uint64_t id = pins.all()[0].id, start = 133000000000000000ull;
    const auto read = [&](std::uint64_t pin, double seconds, const char* text, bool alive = true, const char* error = "") {
        Pin::Reading r;
        r.id = pin, r.time = start + static_cast<std::uint64_t>(seconds * 1e7), r.alive = alive, r.row.text = text, r.error = error;
        pins.update({r});
    };
    for (int i = 0; i < 600; ++i) read(id, i / 60.0, i < 300 ? "100" : "90");
    const Pin& p = pins.all()[0];
    check(p.changes == 1 && p.history.size() == 1 && p.history[0].before == "100" && p.history[0].after == "90" && p.history[0].time == start + 50000000, "pins: change recorded with its time");
    check(p.points.size() == 4 && p.points[1].time < 5 && p.points[2].time == 5 && p.points[3].time > 9.9 && p.series == 1, "pins: only the ends of level lines are kept");
    read(id, 10, "", true, "broken");
    check(p.now.row.text == "90" && p.now.error == "broken", "pins: an error keeps the last value");
    read(id, 11, "90");
    check(p.changes == 1 && p.now.error.empty(), "pins: and is no change");
    for (int i = 0; i < 20000; ++i) read(id, 12 + i / 60.0, std::to_string(i).c_str());
    check(p.changes == 20001 && p.history.size() == Pins::kChanges && p.history.back().after == "19999" && p.points.size() < 7300, "pins: old records are dropped, but counted");
    read(id, 400, "", false);
    check(!p.now.alive && pins.requests().size() == 1 && !pins.find(hp) && p.now.row.text == "19999", "pins: the object is gone, its record stays");
    const std::uint64_t other = pins.all()[1].id;
    read(other, 0, "12");
    read(other, 1, "13");
    check(pins.all()[1].series == 0 && pins.all()[1].changes == 1, "pins: text that looks like a number is not drawn");
    // An object that can be found again is asked for until another takes its place.
    const Pin::Source mana{std::make_shared<Ref>(), hp.field, std::nullopt};
    pins.add("Mage", mana, {{mana.object, std::nullopt}});
    const Pin& q = pins.all()[2];
    check(pins.requests().back().chain.size() == 1 && !pins.requests().back().lost, "pins: the way to the object is passed on");
    const auto send = [&](double seconds, const char* text, bool alive, ObjectPtr found, bool searched = false, std::size_t rivals = 0) {
        Pin::Reading r;
        r.id = q.id, r.time = start + static_cast<std::uint64_t>(seconds * 1e7), r.alive = alive, r.row.text = text;
        r.located = true, r.origin = std::make_shared<Origin>(), r.found = std::move(found), r.searched = searched, r.rivals = rivals;
        pins.update({r});
    };
    send(0, "5", true, nullptr);
    send(1, "", false, nullptr, true, 3);
    send(2, "", false, nullptr);
    check(!q.now.alive && q.now.rivals == 3 && pins.requests().back().lost && pins.requests().back().chain.empty() && q.now.row.text == "5", "pins: waits for a successor");
    const auto next = std::make_shared<Ref>();
    send(3, "5", true, next);
    check(q.now.alive && q.source.object == next && q.changes == 0 && q.history.size() == 1 && q.history[0].moved, "pins: the successor is followed and noted");
    send(4, "6", true, nullptr);
    check(q.changes == 1 && q.history.size() == 2 && !q.history[1].moved && !pins.find(mana), "pins: and goes on as usual");
    pins.remove(q.id);

    pins.clear_records();
    check(p.history.empty() && p.points.empty() && !p.changes, "pins: records cleared");
    pins.remove(id);
    read(id, 401, "1");
    check(pins.all().size() == 1, "pins: removed");
}

static void asset_tests() {
    const auto root = g_folder / "assets";
    std::filesystem::create_directories(root / "Some Game" / "walls");
    const auto put = [&](const char8_t* file, const std::string& text) { std::ofstream(root / file, std::ios::binary) << text; };
    // 3 x 1 pixels, the first one red
    BITMAPFILEHEADER file{0x4D42, 14 + 40 + 8, 0, 0, 14 + 40};
    BITMAPINFOHEADER info{40, 3, 1, 1, 24, BI_RGB, 12, 0, 0, 0, 0};
    std::string bmp(reinterpret_cast<const char*>(&file), 14);
    bmp.append(reinterpret_cast<const char*>(&info), 40).append("\x00\x00\xFF\x00\xFF\x00\xFF\x00\x00\x00\x00\x00", 12);
    put(u8"Some Game/red.bmp", bmp);
    put(u8"Some Game/walls/墙 it's.png", "not a picture");
    put(u8"notes.txt", std::string(3000, 'x'));
    auto all = assets::list(root);
    check(all.size() == 3 && all[0].file == "Some Game/red.bmp" && all[1].file == reinterpret_cast<const char*>(u8"Some Game/walls/墙 it's.png") && all[2].file == "notes.txt" && all[2].bytes == 3000, "assets: files in folders, by their path");
    check(assets::list(root / "nothing").empty(), "assets: no folder yet");
    check(assets::is_picture("a/b.PNG") && assets::is_picture("b.jpeg") && !assets::is_picture("a.png/b") && !assets::is_picture("png"), "assets: pictures by their name");
    check(assets::code("G/it's.png") == "Lens.assets .. '/G/it\\'s.png'", "assets: the path as code");
    check(assets::size_text(12) == "12 B" && assets::size_text(3000) == "3 KB" && assets::size_text(5 << 20) == "5.0 MB", "assets: sizes");
    check(assets::rename(root, "Some Game/red.bmp", "blue.1").empty() && std::filesystem::exists(root / "Some Game" / "blue.1.bmp") && assets::stem("Some Game/blue.1.bmp") == "blue.1", "assets: renamed, the extension stays");
    put(u8"Some Game/other.bmp", "x");
    check(!assets::rename(root, "Some Game/blue.1.bmp", "other").empty() && !assets::rename(root, "Some Game/blue.1.bmp", "a/b").empty() && !assets::rename(root, "Some Game/blue.1.bmp", "").empty() &&
              std::filesystem::file_size(root / "Some Game" / "other.bmp") == 1, "assets: never onto another file, and no strange names");
    std::filesystem::create_directories(g_folder / "models" / "pictures");
    const auto model = [&](const char8_t* name, const std::string& text) { std::ofstream(g_folder / "models" / name, std::ios::binary) << text; };
    model(u8"a.obj", "# made by hand\r\nmtllib my house.mtl\r\nmtllib gone.mtl\r\nv 0 0 0\r\nmtllibrary x\r\n");
    model(u8"my house.mtl", reinterpret_cast<const char*>(u8"newmtl a\r\n\tmap_Kd pictures/墙.png\r\nnewmtl b\r\nmap_Kd C:\\Users\\someone\\roof tile.png\r\nnewmtl c\r\nmap_Kd -s 1 1 1 c.png\r\nmap_Kd none.png\r\n"));
    for (const char8_t* f : {u8"pictures/墙.png", u8"roof tile.png", u8"c.png"}) model(f, "x");
    const auto parts = obj_files(g_folder / "models" / "a.obj");
    check(parts.size() == 4 && parts[0].filename() == "my house.mtl" && parts[1].filename() == u8"墙.png" && parts[2].filename() == "roof tile.png" && parts[3].filename() == "c.png", "assets: the files that belong to a model");
    check(obj_files(g_folder / "models" / "none.obj").empty(), "assets: a model that is not there");
    (void)CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    // FBX files become GLB files. This one is in centimetres with Z up; its pictures are a TGA next to it, and one that is lost.
    std::filesystem::create_directories(g_folder / "models" / "source");
    std::filesystem::create_directories(g_folder / "models" / "textures");
    std::string tga(18, 0);
    tga[2] = 10, tga[12] = 3, tga[14] = 2, tga[16] = 24, tga[17] = 0x20;
    tga += std::string("\x82\x00\x00\xFF\x02\x01\x02\x03\x04\x05\x06\x07\x08\x09", 14);  // three red pixels, then three others
    model(u8"textures/墙 a.TGA", tga);
    model(u8"source/房子.fbx", reinterpret_cast<const char*>(u8R"(; FBX 7.4.0 project file
FBXHeaderExtension:  { FBXHeaderVersion: 1003
 FBXVersion: 7400 }
GlobalSettings:  { Version: 1000
 Properties70:  {
  P: "UpAxis", "int", "Integer", "",2
  P: "UpAxisSign", "int", "Integer", "",1
  P: "FrontAxis", "int", "Integer", "",1
  P: "FrontAxisSign", "int", "Integer", "",-1
  P: "CoordAxis", "int", "Integer", "",0
  P: "CoordAxisSign", "int", "Integer", "",1
  P: "UnitScaleFactor", "double", "Number", "",1
 } }
Objects:  {
 Geometry: 10, "Geometry::g", "Mesh" {
  Vertices: *12 { a: 0,0,0,100,0,0,100,0,200,0,0,200 }
  PolygonVertexIndex: *4 { a: 0,1,2,-4 }
  LayerElementUV: 0 { Name: "uv"
   MappingInformationType: "ByPolygonVertex"
   ReferenceInformationType: "Direct"
   UV: *8 { a: 0,0,1,0,1,1,0,1 } }
  LayerElementMaterial: 0 { MappingInformationType: "AllSame"
   ReferenceInformationType: "IndexToDirect"
   Materials: *1 { a: 0 } }
  Layer: 0 { LayerElement:  { Type: "LayerElementUV"
    TypedIndex: 0 }
   LayerElement:  { Type: "LayerElementMaterial"
    TypedIndex: 0 } } }
 Model: 20, "Model::wall", "Mesh" { Properties70:  { P: "Lcl Translation", "Lcl Translation", "", "A",300,0,0 } }
 Model: 21, "Model::UCX_wall", "Mesh" { }
 Model: 22, "Model::roof", "Mesh" { Properties70:  { P: "Lcl Scaling", "Lcl Scaling", "", "A",-1,1,1 } }
 Material: 30, "Material::brick", "" { ShadingModel: "phong" }
 Material: 31, "Material::tile", "" { ShadingModel: "phong" }
 Texture: 40, "Texture::t", "" { FileName: "C:\Users\someone\墙 a.tga"
  RelativeFilename: "..\..\墙 a.tga" }
 Texture: 41, "Texture::u", "" { FileName: "D:\lost.png"
  RelativeFilename: "lost.png" }
}
Connections:  {
 C: "OO",20,0
 C: "OO",21,0
 C: "OO",22,0
 C: "OO",10,20
 C: "OO",10,21
 C: "OO",10,22
 C: "OO",30,20
 C: "OO",31,22
 C: "OP",40,30, "DiffuseColor"
 C: "OP",41,31, "DiffuseColor"
}
)"));
    const auto glb = g_folder / "models" / u8"房子.glb";
    const Converted done = fbx_to_glb(g_folder / "models" / "source" / u8"房子.fbx", glb);
    check(done.error.empty() && done.pictures == std::vector<std::string>{"lost.png"}, "fbx: read, and says which picture is lost", done.error);
    std::ifstream in(glb, std::ios::binary);
    const std::string written{std::istreambuf_iterator<char>(in), {}};
    std::uint32_t length = 0;
    if (written.size() > 20) std::memcpy(&length, written.data() + 12, 4);
    Json json;
    const bool parsed = written.starts_with("glTF") && length < written.size() && !Json::parse(std::string_view(written).substr(20, length), json);
    const std::string_view bin = parsed ? std::string_view(written).substr(28 + length) : "";
    const auto reals = [&](std::size_t from, int count) {
        std::string out;
        for (int i = 0; i < count; ++i) {
            float v = 0;
            if (from + i * 4 + 4 <= bin.size()) std::memcpy(&v, bin.data() + from + i * 4, 4);
            char one[32];
            std::snprintf(one, sizeof(one), "%g ", std::round(v * 1000) / 1000 + 0.0);
            out += one;
        }
        return out;
    };
    const auto offset = [&](std::size_t view) {
        const Json* views = json.find("bufferViews");
        return views && view < views->items.size() ? static_cast<std::size_t>(views->items[view].find("byteOffset")->number) : 0;
    };
    // View 0 is the picture; then points, normals, uvs and corners of each material.
    check(parsed && json.find("materials")->items.size() == 2 && json.find("bufferViews")->items.size() == 9 && json.find("images")->items.size() == 1, "fbx: a part for each material, without the shape for collisions");
    check(reals(offset(1), 9) == "3 0 0 4 0 0 4 2 0 " && reals(offset(2), 3) == "0 0 1 " && reals(offset(3), 6) == "0 1 1 1 1 0 ", "fbx: metres, Y up, and uvs from the top", reals(offset(1), 9) + reals(offset(2), 3) + reals(offset(3), 6));
    std::uint32_t turned[3] = {};
    if (parsed) std::memcpy(turned, bin.data() + offset(8), 12);
    const std::string first = reals(offset(5) + turned[0] * 12, 2), second = reals(offset(5) + turned[1] * 12, 2);
    check(first == "-1 2 " && second == "-1 0 " && reals(offset(6), 3) == "0 0 1 ", "fbx: the faces of a mirror image are turned round", first + second);
    if (parsed) std::ofstream(g_folder / "models" / "wall.png", std::ios::binary) << bin.substr(0, offset(1));
    const auto wall = assets::read_picture(g_folder / "models" / "wall.png", 8);
    check(wall.width == 3 && wall.height == 2 && wall.pixels.size() == 24 && wall.pixels[8] == 255 && wall.pixels[9] == 0 && wall.pixels[12] == 3 && wall.pixels[14] == 1 && wall.pixels[20] == 9, "fbx: a TGA picture becomes a PNG");
    check(png_or_jpg("nothing").empty() && png_or_jpg(tga.substr(0, 25)).empty() && png_or_jpg("\xFF\xD8 x") == "\xFF\xD8 x", "fbx: other bytes are no picture");
    // A door that opens, and a sheet whose upper half is bent by a bone.
    model(u8"moves.fbx", R"(; FBX 7.4.0 project file
FBXHeaderExtension:  { FBXHeaderVersion: 1003
 FBXVersion: 7400 }
GlobalSettings:  { Version: 1000
 Properties70:  {
  P: "UpAxis", "int", "Integer", "",1
  P: "UpAxisSign", "int", "Integer", "",1
  P: "FrontAxis", "int", "Integer", "",2
  P: "FrontAxisSign", "int", "Integer", "",1
  P: "CoordAxis", "int", "Integer", "",0
  P: "CoordAxisSign", "int", "Integer", "",1
  P: "UnitScaleFactor", "double", "Number", "",100
 } }
Objects:  {
 Geometry: 10, "Geometry::d", "Mesh" {
  Vertices: *12 { a: 0,0,0,1,0,0,1,2,0,0,2,0 }
  PolygonVertexIndex: *4 { a: 0,1,2,-4 } }
 Geometry: 11, "Geometry::s", "Mesh" {
  Vertices: *12 { a: 0,0,0,1,0,0,1,2,0,0,2,0 }
  PolygonVertexIndex: *4 { a: 0,1,2,-4 } }
 Model: 20, "Model::door", "Mesh" { Properties70:  { P: "Lcl Translation", "Lcl Translation", "", "A",5,0,0 } }
 Model: 21, "Model::body", "Mesh" { }
 Model: 50, "Model::hip", "LimbNode" { }
 Model: 51, "Model::chest", "LimbNode" { Properties70:  { P: "Lcl Translation", "Lcl Translation", "", "A",0,1,0 } }
 Deformer: 60, "Deformer::skin", "Skin" { Version: 101 }
 Deformer: 61, "SubDeformer::a", "Cluster" { Version: 100
  Indexes: *2 { a: 0,1 }
  Weights: *2 { a: 1,1 }
  Transform: *16 { a: 1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1 }
  TransformLink: *16 { a: 1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1 } }
 Deformer: 62, "SubDeformer::b", "Cluster" { Version: 100
  Indexes: *2 { a: 2,3 }
  Weights: *2 { a: 1,1 }
  Transform: *16 { a: 1,0,0,0,0,1,0,0,0,0,1,0,0,-1,0,1 }
  TransformLink: *16 { a: 1,0,0,0,0,1,0,0,0,0,1,0,0,1,0,1 } }
 AnimationStack: 70, "AnimStack::Open", "" { Properties70:  { P: "LocalStop", "KTime", "Time", "",46186158000
  P: "ReferenceStop", "KTime", "Time", "",46186158000 } }
 AnimationLayer: 71, "AnimLayer::l", "" { }
 AnimationCurveNode: 72, "AnimCurveNode::R", "" { Properties70:  { P: "d|X", "Number", "", "A",0
  P: "d|Y", "Number", "", "A",0
  P: "d|Z", "Number", "", "A",0 } }
 AnimationCurveNode: 73, "AnimCurveNode::R", "" { Properties70:  { P: "d|X", "Number", "", "A",0
  P: "d|Y", "Number", "", "A",0
  P: "d|Z", "Number", "", "A",0 } }
 AnimationCurve: 74, "AnimCurve::", "" { Default: 0
  KeyVer: 4008
  KeyTime: *2 { a: 0,46186158000 }
  KeyValueFloat: *2 { a: 0,90 }
  KeyAttrFlags: *1 { a: 4 }
  KeyAttrDataFloat: *4 { a: 0,0,0,0 }
  KeyAttrRefCount: *1 { a: 2 } }
}
Connections:  {
 C: "OO",20,0
 C: "OO",21,0
 C: "OO",50,0
 C: "OO",51,50
 C: "OO",10,20
 C: "OO",11,21
 C: "OO",60,11
 C: "OO",61,60
 C: "OO",62,60
 C: "OO",50,61
 C: "OO",51,62
 C: "OO",71,70
 C: "OO",72,71
 C: "OO",73,71
 C: "OP",72,20, "Lcl Rotation"
 C: "OP",73,51, "Lcl Rotation"
 C: "OP",74,72, "d|Y"
 C: "OP",74,73, "d|Z"
}
)");
    const auto moves = g_folder / "models" / "moves.glb";
    const Converted moved = fbx_to_glb(g_folder / "models" / "moves.fbx", moves);
    std::ifstream moving(moves, std::ios::binary);
    const std::string moving_bytes{std::istreambuf_iterator<char>(moving), {}};
    if (moving_bytes.size() > 20) std::memcpy(&length, moving_bytes.data() + 12, 4);
    Json scene;
    const bool readable = moving_bytes.size() > 28 + length && !Json::parse(std::string_view(moving_bytes).substr(20, length), scene);
    const auto count = [&](const char* name) { const Json* j = scene.find(name); return j ? j->items.size() : 0; };
    check(moved.error.empty() && readable && count("nodes") == 5 && count("meshes") == 2 && count("skins") == 1 && count("animations") == 1, "fbx: objects that move stay objects, with their bones", moved.error);
    if (count("animations") == 1 && count("skins") == 1) {
        const Json& animation = scene.find("animations")->items[0];
        check(animation.find("name")->text == "Open" && animation.find("channels")->items.size() == 2 && scene.find("skins")->items[0].find("joints")->items.size() == 2, "fbx: an animation, only of what moves");
    }
    model(u8"broken.fbx", "Kaydara FBX Binary  ");
    check(!fbx_to_glb(g_folder / "models" / "broken.fbx", glb).error.empty() && !fbx_to_glb(g_folder / "models" / "none.fbx", glb).error.empty(), "fbx: files that cannot be read");
    assets::Worker worker(root);
    all = assets::list(root);
    for (const auto& a : all) worker.make_small(a);
    std::vector<assets::Picture> made;
    for (int i = 0; i < 300 && made.size() < all.size(); ++i, Sleep(10))
        for (auto& p : worker.take_pictures()) made.push_back(std::move(p));
    check(made.size() == 4 && made[0].width == 3 && made[0].height == 1 && made[0].pixels.size() == 12 && made[0].pixels[0] == 0xFF && made[0].pixels[2] == 0 && made[0].pixels[3] == 0xFF, "assets: a small picture");
    check(made.size() == 4 && !made[1].width && !made[2].width && made[2].pixels.empty(), "assets: what is no picture");
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    g_folder = std::filesystem::temp_directory_path() / ("ludolens-editor-test-" + std::to_string(GetCurrentProcessId()));
    std::filesystem::create_directories(g_folder);
    condition_tests();
    pin_tests();
    favorite_tests();
    folder_tests();
    layout_tests();
    watch_tests();
    asset_tests();
    text_tests();
    window_tests();
    hint_tests();
    engine_tests();
    console_tests();
    console_hint_tests();
    log_file_tests();
    std::error_code ignored;
    std::filesystem::remove_all(g_folder, ignored);
    std::printf(g_failures ? "%d FAILED\n" : "ALL PASSED\n", g_failures);
    return g_failures != 0;
}
