// Checks the Mono backend with the Mono of an installed Unity editor, but without Unity.
// mono_test <mono-2.0-bdwgc.dll> <...\MonoBleedingEdge, or the Managed folder of a game>
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

#include "agent/pins.h"
#include "runtime/runtime.h"

using namespace lens;

static int g_failures = 0, g_checks = 0;
static bool check(bool ok, const std::string& what, const std::string& detail = "") {
    ++g_checks;
    g_failures += !ok;
    std::printf("%s %s%s%s\n", ok ? "ok  " : "FAIL", what.c_str(), detail.empty() ? "" : ": ", detail.c_str());
    return ok;
}

static std::string text(const Value& v) {
    switch (v.kind) {
        case Value::Kind::Null: return "null";
        case Value::Kind::Bool: return v.truth ? "true" : "false";
        case Value::Kind::Int: return std::to_string(v.integer);
        case Value::Kind::Uint: return std::to_string(v.natural);
        case Value::Kind::Real: { char b[64]; std::snprintf(b, sizeof(b), "%g", v.real); return b; }
        case Value::Kind::Text: return "'" + v.text + "'";
        case Value::Kind::Object: return "object";
        case Value::Kind::Struct: {
            std::string s = "(";
            for (const auto& [n, x] : v.fields) s += (s.size() > 1 ? ", " : "") + text(x);
            return s + ")";
        }
    }
    return "?";
}
static Value I(std::int64_t v) { return Value::of(v); }
static Value R(double v) { return Value::of(v); }
static Value B(bool v) { return Value::of(v); }
static Value T(const char* v) { return Value::of(std::string(v)); }
static Value S(std::initializer_list<Value> list) {
    Value v;
    v.kind = Value::Kind::Struct;
    for (const auto& x : list) v.fields.emplace_back("", x);
    return v;
}

struct Watcher final : CallObserver {
    std::function<void(Call&)> on_enter, on_leave;
    void enter(Call& c) override { if (on_enter) on_enter(c); }
    void leave(Call& c) override { if (on_leave) on_leave(c); }
};

struct Tester {
    IRuntime& rt;
    ClassInfo cls(const char* name) { return rt.find_class(name); }
    MethodInfo method(const ClassInfo& c, const std::string& name) {
        for (const auto& m : rt.methods(c)) if (m.name == name) return m;
        check(false, "no method " + name);
        return {};
    }
    CallResult call(const char* c, const char* m, const std::vector<Value>& args = {}, const ObjectPtr& self = nullptr) { return rt.call(self, method(cls(c), m), args); }
    Value field(const ObjectPtr& o, const char* c, const char* name) {
        for (const auto& f : rt.fields(cls(c))) if (f.name == name) return rt.get(o, f).value;
        check(false, std::string("no field ") + name);
        return {};
    }
    std::vector<LogEntry> log() { std::vector<LogEntry> l; rt.take_log(l); return l; }

    void metadata() {
        const auto all = rt.classes();
        check(all.size() > 2000, "classes listed", std::to_string(all.size()));
        const ClassInfo player = cls("Player");
        check(player.handle && player.image == "UnityEngine.MonoTest.dll", "class found, image named as in IL2CPP", player.image);
        check(std::none_of(all.begin(), all.end(), [](const auto& c) { return c.image.starts_with("LudoLens"); }), "own assemblies not listed");
        for (const auto& m : rt.methods(cls("Abi")))
            if (m.name == "Refs") check(m.params[0].pass == ParamInfo::Ref && m.params[1].pass == ParamInfo::Out && m.params[0].name == "a" && m.params[1].type == "UnityEngine.Vector3&", "ref and out told apart", m.params[1].type);
        check(!method(cls("Shape"), "Area").has_code && method(cls("Square"), "Area").has_code, "abstract method has no code");
        size_t named = 0, lost = 0;
        std::string example;
        for (size_t i = 0; i < all.size(); ++i) {
            if (all[i].name.find('<') != std::string::npos || (i % 40 && all[i].image != player.image)) continue;  // a sample; each search looks at every class
            const std::string name = rt.script_name(all[i]);
            const ClassInfo found = rt.find_class(name);
            // Scripts have no way to write a class nested in a generic one, which goes by its own name alone.
            const auto same = std::count_if(all.begin(), all.end(), [&](const auto& c) { return c.full_name() == name; });
            if (name == all[i].full_name() && same > 1) continue;
            ++named;
            if (!found.handle || (found.image == all[i].image && found.handle != all[i].handle)) ++lost, example = name;
        }
        check(named > 50 && !lost, "classes found by the name that is copied", std::to_string(lost) + " of " + std::to_string(named) + ", " + example);
        const auto hidden = std::find_if(all.begin(), all.end(), [&](const auto& c) { return c.name == "Hidden" && c.image == player.image; });
        check(hidden != all.end() && rt.script_name(*hidden) == "Outer.Hidden", "a nested class is copied with the one around it");
        ClassInfo box;
        for (const auto& c : all) if (c.name == "Box`1" && c.image == player.image) box = c;
        check(box.handle && !method(box, "Swap").has_code, "open generic method has no code");
        rt.statics(box);
        const auto hits = rt.find_methods({"hurt"});
        check(hits.total >= 1 && hits.hits[0].method.name == "Hurt", "method search");
        const auto health = rt.find_fields({"HEALTH", player.image});
        check(health.total >= 1 && health.hits[0].field.name == "health" && health.hits[0].cls.handle == player.handle, "field search");
        check(rt.find_fields({"limit", player.image}).total == 0 && rt.find_fields({"angry", player.image}).total == 0, "constants not among the fields found");
        const auto best = rt.find_fields({"best", player.image});
        check(best.total == 1 && best.hits[0].field.is_static && best.hits[0].field.type == "Weapon", "static field found");
        const auto letters = rt.find_fields({"e", {}, false, 50});
        check(letters.total > 1000 && letters.hits.size() == 50, "field search in everything, cut", std::to_string(letters.total));
        // Everything a user can click on must at least not crash.
        size_t rows = 0, methods = 0;
        for (const auto& c : all) {
            methods += rt.methods(c).size();
            if (c.image == "UnityEngine.MonoTest.dll") rows += rt.statics(c).size();
        }
        check(methods > 20000 && rows > 3, "all methods and own statics read", std::to_string(methods) + ", " + std::to_string(rows));
    }

    void values() {
        const ClassInfo player = cls("Player");
        std::string error;
        const auto list = rt.instances(player, error);
        if (!check(list.size() == 3 && error.empty(), "instances", error)) return;
        const ObjectPtr p = list[1].object;
        check(list[1].label == "Player 1 : Player", "label", list[1].label);
        const ObjectView view = rt.inspect(p);
        const auto row = [&](const char* name) { for (const auto& r : view.rows) if (r.field.name == name) return r; return Row{}; };
        const auto property = [&](const char* name) { for (const auto& r : view.properties) if (r.row.field.name == name) return r; return Property{}; };
        for (const auto& [name, expected] : std::initializer_list<std::pair<const char*, const char*>>{
                 {"health", "100"}, {"speed", "2.5"}, {"mood", "7 Angry"}, {"home", "(1, 2, 3)"}, {"nick", "Ann"}, {"scores", "System.Int32[] (3)"}, {"counter", "(0, 0)"}, {"friend", "Player 0 : Player"}})
            check(row(name).text == expected, std::string("field ") + name, row(name).text);
        check(property("name").read && property("name").row.text == "Player 1", "harmless property read by itself", property("name").row.text);
        const Property maybe = rt.read_property(p, property("Maybe")), none = rt.read_property(p, property("None"));
        check(maybe.row.text == row("maybe").text && !maybe.failed, "property of type int?", maybe.row.text + " and field " + row("maybe").text);
        check(none.row.text == "null", "empty int?", none.row.text);
        check(rt.write_property(p, property("Double"), "60").empty() && text(field(p, "Player", "health")) == "30", "property written");
        for (const auto& [name, value] : std::initializer_list<std::pair<const char*, const char*>>{{"health", "55"}, {"mood", "Calm"}, {"home", "(4, 5, 6.5)"}, {"nick", "Bö 测试"}, {"speed", "-1"}}) {
            const std::string problem = rt.write(p, row(name).field, value);
            check(problem.empty(), std::string("write ") + name, problem);
        }
        check(text(field(p, "Player", "home")) == "(4, 5, 6.5)" && text(field(p, "Player", "nick")) == "'Bö 测试'" && text(field(p, "Player", "mood")) == "0", "written values read back");
        check(text(field(nullptr, "Player", "Title")) == "'测试 player'" && text(field(nullptr, "Player", "Limit")) == "12" && text(field(nullptr, "Player", "alive")) == "3", "statics and constants");
        for (const auto& f : rt.fields(player)) if (f.name == "alive") check(rt.set(nullptr, f, I(9)).empty() && text(field(nullptr, "Player", "alive")) == "9", "static written");
        check(text(field(nullptr, "Broken", "value")) == "0", "a static constructor that throws does no harm");
        const Value scores = field(p, "Player", "scores"), bag = field(p, "Player", "bag"), shape = field(p, "Player", "shape");
        check(rt.array_length(scores.object) == 3 && text(rt.get_element(scores.object, 1).value) == "6" && rt.set_element(scores.object, 1, I(60)).empty() && text(rt.get_element(scores.object, 1).value) == "60", "array");
        check(rt.inspect(bag.object).rows.size() >= 3, "List<string> opened", rt.inspect(bag.object).cls.name);
        check(text(rt.call(shape.object, method(cls("Shape"), "Area"), {}).value) == "9", "virtual call on an abstract method");
        check(text(call("Player", "Hurt", {I(5), S({R(1), R(2), R(3)})}, p).value) == "50", "instance call");
        const CallResult risky = call("Player", "Risky", {I(2)}, p);
        check(risky.error.find("ArgumentException: risky 2") != risky.error.npos, "exception text", risky.error.substr(0, risky.error.find('\n')));
        check(!rt.allocate(cls("Shape")).error.empty() && rt.allocate(cls("Square")).error.empty(), "abstract classes cannot be made");
        const CallResult made = rt.make_array(cls("System.String"), 2);
        check(rt.set_element(made.value.object, 0, T("zero")).empty() && text(rt.get_element(made.value.object, 0).value) == "'zero'", "array of strings made");
        check(text(call("Abi", "Join", {S({T("a"), T("b"), T("c")}), T("-")}).value) == "'a-b-c'", "a list becomes an array of strings");
        check(text(call("Abi", "Join", {S({}), T("-")}).value) == "''", "an empty list becomes an empty array");
        const std::string wrong = call("Abi", "Join", {S({T("a"), I(1)}), T("-")}).error;
        check(wrong.find("[1]") != wrong.npos, "which item of a list is wrong", wrong);
        check(!call("Abi", "Join", {T("abcd"), T("-")}).error.empty(), "bytes do not become an array of strings");
        for (const auto& f : rt.fields(player))
            if (f.name == "scores") {
                const std::int32_t numbers[] = {7, 0, -3};
                const std::string bytes(reinterpret_cast<const char*>(numbers), sizeof(numbers));
                const std::string trouble = rt.set(p, f, Value::of(bytes));
                const Value now = field(p, "Player", "scores");
                check(trouble.empty() && rt.array_length(now.object) == 3 && text(rt.get_element(now.object, 0).value) == "7" && text(rt.get_element(now.object, 2).value) == "-3", "bytes become an array of numbers", trouble);
                const std::string odd = rt.set(p, f, Value::of(bytes.substr(1)));
                check(odd.find('4') != odd.npos && rt.array_length(field(p, "Player", "scores").object) == 3, "bytes that do not fit are refused", odd);
                Value many = S({});
                for (int i = 0; i < 100000; ++i) many.fields.emplace_back("", I(i));
                const ULONGLONG start = GetTickCount64();
                const std::string problem = rt.set(p, f, many);
                std::printf("     a list of 100000 numbers: %llu ms\n", GetTickCount64() - start);
                const Value set = field(p, "Player", "scores");
                check(problem.empty() && rt.array_length(set.object) == 100000 && text(rt.get_element(set.object, 99999).value) == "99999", "a long list becomes an array", problem);
                check(rt.set(p, f, scores).empty() && rt.array_length(field(p, "Player", "scores").object) == 3, "the old array put back");
            }
        const Value victim = rt.allocate(player).value;
        rt.call(victim.object, method(player, ".ctor"), {});
        call("UnityEngine.Object", "Destroy", {victim});
        check(rt.inspect(victim.object).destroyed, "destroyed object noticed");
    }

    // Each call is made three times: plain, hooked, and with the hook changing something.
    void abi() {
        const ClassInfo c = cls("Abi");
        struct Case { const char* name; std::vector<Value> args; const char* result; std::vector<const char*> seen; };
        const Value v1 = S({R(1), R(2), R(3)}), v2 = S({R(4), R(5), R(6)}), big = S({I(1), I(2), I(3), R(4.5)});
        const std::vector<Case> cases{
            {"Floats", {R(1), R(2), R(3), R(4), R(5), R(6)}, "91", {"1", "2", "3", "4", "5", "6"}},
            {"Mixed", {I(1), R(2.5), I(-3), R(4.25), I(5), I(-6), B(true), I(65)}, "75", {"1", "2.5", "-3", "4.25", "5", "-6", "true", "65"}},
            {"Longs", {I(1LL << 33), I(-2), I(3), I(4)}, "8589934613", {"8589934592", "-2", "3", "4"}},
            {"Single", {S({R(1.5)}), I(2)}, "(3.5)", {"(1.5)", "2"}},
            {"Double", {S({R(1.25)}), I(2)}, "(3.25)", {"(1.25)", "2"}},
            {"Bytes", {S({I(1), I(2), I(3)}), I(4)}, "(5, 2, 7)", {"(1, 2, 3)", "4"}},
            {"Two", {S({R(1), R(2)}), S({R(3), R(4)})}, "(4, 8)", {"(1, 2)", "(3, 4)"}},
            {"Cross", {v1, R(1.5), v2}, "(5, 3, -3)", {"(1, 2, 3)", "1.5", "(4, 5, 6)"}},
            {"FromText", {T("four"), v1, I(9)}, "(5, 2, 9)", {"'four'", "(1, 2, 3)", "9"}},
            {"Large", {I(2), big, big}, "(3, 4, 0, 9)", {"2", "(1, 2, 3, 4.5)", "(1, 2, 3, 4.5)"}},
            {"WithText", {S({I(1), T("x")}), T("y")}, "(2, 'xy')", {"(1, 'x')", "'y'"}},
            {"Mix", {I(0), B(true)}, "7", {"0", "true"}},
            {"Boxed", {I(21)}, "42", {"21"}},
        };
        for (const auto& t : cases) {
            const MethodInfo m = method(c, t.name);
            const CallResult plain = rt.call(nullptr, m, t.args);
            check(text(plain.value) == t.result, std::string(t.name) + " called", text(plain.value) + plain.error);
            std::vector<std::string> args;
            std::string returned;
            auto w = std::make_shared<Watcher>();
            w->on_enter = [&](Call& call) { for (size_t i = 0; i < call.argument_count(); ++i) args.push_back(text(call.argument(i))); };
            w->on_leave = [&](Call& call) { returned = text(call.result()); };
            const std::string problem = rt.observe(c, m, w);
            if (!check(problem.empty(), std::string(t.name) + " hooked", problem)) continue;
            const CallResult hooked = rt.call(nullptr, m, t.args);
            rt.unobserve(w.get());
            check(text(hooked.value) == text(plain.value) && returned == text(plain.value), std::string(t.name) + " result", text(hooked.value) + " seen " + returned);
            check(std::equal(args.begin(), args.end(), t.seen.begin(), t.seen.end()), std::string(t.name) + " arguments", args.empty() ? "none" : args[0]);
        }
        // Tables in Lua cannot hold nil: an empty reference is missing, but numbers and wrong names are mistakes.
        const auto with_text = [&](std::vector<std::pair<std::string, Value>> fields) {
            Value pair;
            pair.kind = Value::Kind::Struct;
            pair.fields = std::move(fields);
            const CallResult r = rt.call(nullptr, method(c, "WithText"), {pair, T("y")});
            return r.error.empty() ? text(r.value) : r.error;
        };
        check(with_text({{"b", T("x")}, {"a", I(1)}}) == "(2, 'xy')", "struct by names");
        check(with_text({{"a", I(1)}}) == "(2, 'y')", "missing reference is null", with_text({{"a", I(1)}}));
        check(with_text({{"b", T("x")}}).find("(") != 0, "missing number refused");
        check(with_text({{"a", I(1)}, {"c", T("x")}}).find("(") != 0, "wrong name refused");
        // Changing arguments and results.
        auto w = std::make_shared<Watcher>();
        w->on_enter = [&](Call& call) { call.set_argument(0, S({R(10), R(20), R(30)})); };
        w->on_leave = [&](Call& call) { Value r = call.result(); r.fields[1].second = R(-7); call.set_result(r); };
        rt.observe(c, method(c, "Cross"), w);
        const std::string changed = text(rt.call(nullptr, method(c, "Cross"), {v1, R(1.5), v2}).value);
        rt.unobserve(w.get());
        check(changed == "(14, -7, 24)", "struct argument and result replaced", changed);
        w = std::make_shared<Watcher>();
        w->on_enter = [&](Call& call) { call.set_argument(0, I(50)); };
        w->on_leave = [&](Call& call) { call.set_argument(1, S({R(9), R(8), R(7)})); };
        rt.observe(c, method(c, "Refs"), w);
        const CallResult refs = rt.call(nullptr, method(c, "Refs"), {I(3), R(0.5)});
        rt.unobserve(w.get());
        check(refs.outs.size() >= 2 && text(refs.outs[0]) == "100" && text(refs.outs[1]) == "(9, 8, 7)", "ref and out changed", refs.outs.empty() ? refs.error : text(refs.outs[0]));
        w = std::make_shared<Watcher>();
        w->on_leave = [&](Call& call) { call.set_result(T("mine")); };
        rt.observe(c, method(c, "Join"), w);
        const Value words = rt.make_array(cls("System.String"), 2).value;
        check(text(call("Abi", "Join", {words, T("-")}).value) == "'mine'", "string result replaced");
        rt.unobserve(w.get());
        check(text(call("Abi", "Join", {words, T("-")}).value) == "'-'", "hook removed");
        CallResult maybe = call("Abi", "Maybe", {S({B(true), I(4)}), B(true)});
        if (!maybe.error.empty()) maybe = call("Abi", "Maybe", {S({I(4), B(true)}), B(true)});  // the order of its fields has changed
        check(text(maybe.value) == "5" || text(maybe.value) == "4", "int? as an argument", text(maybe.value) + maybe.error);
    }

    // Code compiled by Mono calls hooked methods.
    void compiled() {
        const std::string before = text(call("Game", "Everything").value);
        std::vector<std::pair<ClassInfo, MethodInfo>> all;
        for (const char* n : {"Abi", "Counter"}) for (const auto& m : rt.methods(cls(n))) if (m.name != ".ctor") all.emplace_back(cls(n), m);
        const Value box = field(rt.instances(cls("Player"), scratch)[0].object, "Player", "box");
        const ClassInfo boxed = rt.class_info(rt.class_of(box.object));
        all.emplace_back(boxed, method(boxed, "Swap"));
        size_t failed = 0;
        for (const auto& [c, m] : all)
            if (const std::string e = rt.watch(c, m); !e.empty()) ++failed, check(false, "watch " + m.name, e);
        log();
        const std::string after = text(call("Game", "Everything").value);
        const auto entries = log();
        check(before == after, "results unchanged with everything hooked", after + (before == after ? "" : " instead of " + before));
        size_t called = 0;
        for (const auto& w : rt.watches()) called += w.calls > 0;
        check(!failed && called == all.size(), "all hooks reached", std::to_string(called) + " of " + std::to_string(all.size()));
        const auto find = [&](const char* start) { for (const auto& e : entries) if (e.text.starts_with(start)) return e; return LogEntry{}; };
        check(find("Abi.Cross").text == "Abi.Cross((1, 2, 3), 1.5, (4, 5, 6)) = (5, 3, -3)" && find("Abi.Cross").caller == "Game.Everything", "log entry", find("Abi.Cross").text + " from " + find("Abi.Cross").caller);
        const LogEntry add = find("Counter.Add");
        check(add.text == "Counter.Add(5) = 7" && add.values[0].text == "(2, 0.5)" && add.values.size() == 4 && add.values[2].text == "(7, 0.5)", "struct method", add.text);
        check(find("Counter.Spread").text == "Counter.Spread(2) = (7, 14, 0.5)", "struct method that returns a struct", find("Counter.Spread").text);
        check(find("Box`1.Swap").text == "Box`1.Swap(\"new\") = \"old\"", "method of a generic class", find("Box`1.Swap").text);
        for (const auto& [c, m] : all) rt.unwatch(m.handle);
        for (const char* refused : {"Name"}) check(!rt.watch(boxed, method(boxed, refused)).empty(), "static generic method refused");
        check(text(call("Game", "Everything").value) == before, "and after removing the hooks");
    }

    void exceptions() {
        const ObjectPtr p = rt.instances(cls("Player"), scratch)[0].object;
        for (const char* n : {"Guarded", "Risky"}) check(rt.watch(cls("Player"), method(cls("Player"), n)).empty(), std::string("watch ") + n);
        log();
        std::string got = text(call("Player", "Guarded", {I(4)}, p).value);
        got += text(field(p, "Player", "caught")) + text(field(p, "Player", "cleaned"));
        check(got == "211", "exception passes a hook and is caught above it", got);
        check(text(call("Player", "Guarded", {I(5)}, p).value) == "1", "and without an exception");
        const auto entries = log();
        check(std::any_of(entries.begin(), entries.end(), [](const auto& e) { return e.text.starts_with("Player.Risky(4)") && e.kind == LogKind::Error; }), "logged as not returned");
        const auto inner = std::find_if(entries.begin(), entries.end(), [](const auto& e) { return e.text.starts_with("Player.Risky(5)"); });
        check(inner != entries.end() && inner->depth == 1 && inner->caller == "Player.Guarded", "nesting and caller", inner == entries.end() ? "" : inner->caller);
        check(call("Player", "Risky", {I(8)}, p).error.find("risky 8") != std::string::npos, "uncaught exception still arrives");
        for (const char* n : {"Guarded", "Risky"}) rt.unwatch(method(cls("Player"), n).handle);
        rt.watch(cls("Player"), method(cls("Player"), "Trace"));
        const std::string trace = text(call("Player", "AskTrace", {}, p).value);
        check(trace.find("AskTrace") != trace.npos, "stack trace goes on above a hook");
        rt.unwatch(method(cls("Player"), "Trace").handle);
        check(rt.watch(cls("Player"), method(cls("Player"), "Locked")).empty(), "watch a synchronized method");
        log();
        call("Player", "Locked", {I(1)}, p);
        const auto locked = log();
        check(std::any_of(locked.begin(), locked.end(), [](const auto& e) { return e.text == "Player.Locked(1) = 2"; }), "synchronized method seen");
        rt.unwatch(method(cls("Player"), "Locked").handle);
    }

    void conditions() {
        const ObjectPtr p = rt.instances(cls("Player"), scratch)[1].object;
        const MethodInfo hurt = method(cls("Player"), "Hurt");
        check(!rt.set_condition(hurt.handle, "amount > 1").empty(), "condition refused before monitoring");
        rt.watch(cls("Player"), hurt);
        FieldInfo health;
        for (const auto& f : rt.fields(cls("Player"))) if (f.name == "health") health = f;
        const auto logged = [&](const char* condition) -> std::string {
            const std::string error = rt.set_condition(hurt.handle, condition);
            if (!error.empty()) return "error";
            log();
            std::string out;
            for (int amount : {5, 60}) {
                rt.set(p, health, I(100));
                rt.call(p, hurt, {I(amount), S({R(1), R(2), R(0.1)})});
            }
            for (const auto& e : log()) out += e.text.starts_with("Player.Hurt(5,") ? "a" : "b";
            return out;
        };
        for (const auto& [text, expected] : std::initializer_list<std::pair<const char*, const char*>>{
                 {"", "ab"}, {"amount > 10", "b"}, {"amount < 10 && at.y == 2", "a"}, {"this.health == 100", "ab"}, {"this.nick ~ \"测试\"", "ab"}, {"this.nick == null", ""}, {"this.mood == \"Calm\"", "ab"},
                 {"this.friend != null && this.friend != this", "ab"}, {"this.friend.friend.health > 0", ""}, {"this.counter.scale >= 0", "ab"}, {"this.speed < 0", "ab"}, {"at.z == 0.1", "ab"}, {"at.z > 0.1", ""}, {"return < 50", "b"},
                 {"return < 50 || amount == 5", "ab"}, {"return > this.health", ""}, {"return < amount", "b"}, {"at > 1", "error"}, {"this.nothing", "error"}, {"amount.x > 1", "error"}, {"other > 1", "error"},
                 {"this.alive > 1", "error"}, {"this.mood == \"Sad\"", "error"}}) {
            const std::string got = logged(text);
            check(got == expected, std::string("condition ") + text, got);
        }
        logged("amount > 10");
        const auto w = rt.watches();
        check(w.size() == 1 && w[0].condition == "amount > 10" && w[0].unmatched == 1 && w[0].names == "this, amount, at, return", "condition listed", w.empty() ? "" : w[0].names);
        rt.unwatch(hurt.handle);

        const MethodInfo risky = method(cls("Player"), "Risky"), guarded = method(cls("Player"), "Guarded"), update = method(cls("Player"), "Update");
        rt.watch(cls("Player"), risky);
        rt.watch(cls("Player"), guarded);
        rt.set_condition(guarded.handle, "return == 2");
        log();
        for (int i = 0; i < 4; ++i) rt.call(p, update, {});
        size_t outer = 0, wrong = 0;
        for (const auto& e : log()) {
            if (e.text.starts_with("Player.Guarded(")) ++outer, wrong += !e.text.ends_with(" = 2");
            if (!e.text.starts_with("Player.Risky(")) continue;
            std::string stack;
            for (const auto& name : *e.stack) stack += name + " < ";
            if (!stack.starts_with("Player.Guarded < Player.Beat < Player.Update < ") || e.caller != "Player.Guarded") ++wrong, std::printf("     stack: %s\n", stack.c_str());
        }
        check(outer == 2 && !wrong, "call stack through monitored methods, and a condition on the result while exceptions pass", std::to_string(outer) + ", " + std::to_string(wrong));
        rt.unwatch(risky.handle);
        rt.unwatch(guarded.handle);

        std::string error;
        const ObjectView view = rt.inspect(p);
        size_t same = 0;
        for (const auto& r : view.rows) same += rt.read_field(p, r.field, error).text == r.text && error.empty();
        check(same == view.rows.size() && same > 10, "fields read one by one", std::to_string(same));
        const Value scores = field(p, "Player", "scores");
        const auto elements = rt.inspect(scores.object).rows;
        check(rt.read_field(scores.object, elements[2].field, error).text == elements[2].text && error.empty(), "array element read", error);
        for (const auto& r : rt.statics(cls("Player"))) check(rt.read_field(nullptr, r.field, error).text == r.text && error.empty(), "static read: " + r.field.name, error);
        FieldInfo outside = elements[0].field;
        outside.offset = 99;
        rt.read_field(scores.object, outside, error);
        check(!error.empty(), "element outside the array refused");
    }

    // What the panel does: arguments and new values are text or chosen objects.
    void by_hand() {
        std::string error;
        const auto list = rt.instances(cls("Player"), error);
        const ObjectPtr a = list[0].object, b = list[2].object;
        const Value shape = field(a, "Player", "shape");
        const MethodInfo meet = method(cls("Game"), "Meet");
        const auto wanted = rt.object_params(meet);
        check(wanted.size() == 7 && wanted[0] == cls("Player").handle && wanted[1] && wanted[2] == wanted[0] && !wanted[3] && !wanted[4] && !wanted[5] && !wanted[6], "which parameters take an object");
        check(rt.accepts(wanted[0], a) && rt.accepts(wanted[1], shape.object) && !rt.accepts(wanted[0], shape.object), "what they accept");
        InvokeResult r = rt.invoke(nullptr, meet, {a, shape.object, b, "", "text", "", "21"});
        check(r.ok && r.text == "Player 0SquarePlayer 2text", "called with objects", r.text);
        const char* outs[] = {"Player 0 : Player", "out", "text!", "(1, 2, 21)", "42"};
        bool same = r.outs.size() == 5;
        for (size_t i = 0; same && i < 5; ++i) same = r.outs[i].text == outs[i];
        check(same && r.outs[0].field.name == "b" && r.outs[0].ref && r.outs[0].ref->identity() == a->identity(), "ref and out parameters shown", r.outs.empty() ? "" : r.outs[0].text);
        r = rt.invoke(nullptr, meet, {"null", "null", "null", "", "null", "", "1"});
        check(r.ok && r.text == "nobodynobody" && r.outs[0].text == "null", "called with null", r.text);
        check(!rt.invoke(nullptr, meet, {shape.object, "null", "null", "", "", "", "1"}).ok, "object of another class refused");
        check(!rt.invoke(nullptr, meet, {"Player 0", "null", "null", "", "", "", "1"}).ok, "text for an object refused");
        check(!rt.invoke(nullptr, meet, {a, "null", "null", "", "", "", "x"}).ok, "wrong text for a ref parameter refused");
        for (const char* n : {"Hurt"}) {
            r = rt.invoke(a, method(cls("Player"), n), {"1", "(1, 2, 3)"});
            check(r.ok && r.outs.empty(), std::string("still works: ") + n, r.text);
        }

        const auto row = [&](const ObjectPtr& o, const std::string& name) { for (const auto& x : rt.inspect(o).rows) if (x.field.name == name) return x; return Row{}; };
        check(rt.write(a, row(a, "friend").field, b).empty() && row(a, "friend").ref->identity() == b->identity() && row(a, "friend").accepts, "object put into a field");
        check(!rt.write(a, row(a, "friend").field, shape.object).empty() && !rt.write(a, row(a, "health").field, b).empty(), "wrong object refused");
        check(rt.write(a, row(a, "friend").field, "null").empty() && row(a, "friend").text == "null", "field cleared");
        const ObjectPtr team = row(a, "team").ref;
        check(rt.write(team, row(team, "[1]").field, b).empty() && row(team, "[1]").text == "Player 2 : Player" && row(team, "[0]").text == "null", "object put into an array");
        check(!rt.write(team, row(team, "[1]").field, shape.object).empty(), "wrong object refused by an array");

        const Value numbers = rt.make_array(cls("System.Int32"), 450).value, words = rt.make_array(cls("System.String"), 3).value, points = rt.make_array(cls("UnityEngine.Vector3"), 2).value;
        ObjectView page = rt.inspect(numbers.object, 200);
        check(page.array && page.elements == 450 && page.first == 200 && page.rows.size() == 200 && page.rows[5].field.name == "[205]" && page.rows[5].writable, "second page of an array");
        check(rt.write(numbers.object, page.rows[5].field, "77").empty() && text(rt.get_element(numbers.object, 205).value) == "77" && text(rt.get_element(numbers.object, 206).value) == "0", "number written");
        check(!rt.write(numbers.object, page.rows[5].field, "x").empty(), "text for a number refused");
        page = rt.inspect(numbers.object, 900);
        check(page.first == 400 && page.rows.size() == 50, "past the end: last page", std::to_string(page.first));
        FieldInfo outside = page.rows[0].field;
        outside.offset = 450;
        check(!rt.write(numbers.object, outside, "1").empty(), "element outside refused");
        check(rt.write(words.object, row(words.object, "[2]").field, "测试").empty() && row(words.object, "[2]").text == "测试" && row(words.object, "[1]").text == "null", "text written");
        check(rt.write(points.object, row(points.object, "[1]").field, "(1, 2, 3)").empty() && row(points.object, "[1]").text == "(1, 2, 3)" && row(points.object, "[0]").text == "(0, 0, 0)", "struct written");
        check(rt.inspect(rt.make_array(cls("System.Int32"), 0).value.object, 5).rows.empty(), "empty array");
        call("System.GC", "Collect", {}, nullptr);
        check(row(team, "[1]").text == "Player 2 : Player" && row(words.object, "[2]").text == "测试", "kept by the collector");
    }

    // Pinned values go on with the object that takes the place of one that is gone.
    void successors() {
        std::string error;
        const auto join = [&](const char* name, int power) { const std::string e = call("Game", "Join", {T(name), I(power)}).error; if (!e.empty()) check(false, "join", e); };
        const auto named = [&](const std::string& name) { std::vector<ObjectPtr> out; for (auto& i : rt.instances(cls("Player"), error)) if (i.label == name + " : Player") out.push_back(i.object); return out; };
        const auto row = [&](const ObjectPtr& o, const char* name) { for (const auto& x : rt.inspect(o).rows) if (x.field.name == name) return x; return Row{}; };
        const auto destroy = [&](const ObjectPtr& o) { Value v; v.kind = Value::Kind::Object; v.object = o; v.cls = rt.class_of(o); call("UnityEngine.Object", "Destroy", {v}); };
        join("Hero", 11);
        const ObjectPtr hero = named("Hero")[0], weapon = row(hero, "weapon").ref;
        Row best;
        for (const auto& r : rt.statics(cls("Player"))) if (r.field.name == "best") best = r;
        Pins pins;
        pins.add("Hero", {hero, row(hero, "health").field, std::nullopt}, {{hero, std::nullopt}});
        pins.add("Weapon", {weapon, row(weapon, "power").field, std::nullopt}, {{hero, std::nullopt}, {weapon, Step{row(hero, "weapon").field, std::nullopt}}});
        pins.add("Weapon", {best.ref, row(best.ref, "power").field, std::nullopt}, {{best.ref, Step{best.field, std::nullopt}}});
        pins.add("Weapon", {weapon, row(weapon, "power").field, std::nullopt}, {{weapon, std::nullopt}});
        const auto& all = pins.all();
        check(all.size() == 3, "one value is pinned once");
        PinReader reader(rt, [](const ObjectPtr&) { return std::string("place"); });
        const auto update = [&](bool wait = false) { if (wait) Sleep(1100); pins.update(reader.read(pins.requests())); };
        update();
        check(all[0].now.row.text == "100" && all[1].now.row.text == "11" && all[2].now.row.text == "9", "pinned values read", all[1].now.row.text);
        check(all[0].origin && all[0].origin->steps.empty() && all[1].origin && all[1].origin->root == hero && all[1].origin->steps.size() == 1 && all[2].origin && !all[2].origin->root, "their origins found");
        std::vector<Pin::Request> lost = pins.requests();
        for (auto& q : lost) q.lost = true;
        const auto again = PinReader(rt, [](const ObjectPtr&) { return std::string("place"); }).read(lost);
        check(again[1].alive && again[1].row.text == "11" && again[2].alive && again[2].row.text == "9" && again[2].found->identity() == best.ref->identity(), "reached again through fields and statics");
        destroy(hero);
        update();
        check(!all[0].now.alive && !all[1].now.alive && all[2].now.alive && all[0].now.row.text == "100", "destroyed, last value kept");
        join("Other", 1);
        update(true);
        check(!all[0].now.alive && !all[0].now.rivals, "another name is not taken for it");
        join("Hero", 22);
        update(true);
        check(all[0].now.alive && all[1].now.alive && all[1].now.row.text == "22" && all[1].history.size() == 1 && all[1].history[0].moved && all[1].source.object->identity() != weapon->identity(), "successor followed", all[1].now.row.text);
        destroy(named("Hero")[0]);
        join("Hero", 33);
        join("Hero", 44);
        update();
        update(true);
        check(!all[1].now.alive && all[1].now.rivals == 2, "two candidates: none is taken", std::to_string(all[1].now.rivals));
        destroy(named("Hero")[0]);
        update(true);
        check(all[1].now.alive && all[1].now.row.text == "44", "one left: it is taken", all[1].now.row.text);
    }

    void game_log() {
        const std::string error = rt.capture_game_log();
        check(error.empty(), "game log captured", error);
        log();
        call("Game", "Speak");
        auto e = log();
        std::erase_if(e, [](const LogEntry& x) { return x.text.find("did not return") != std::string::npos || x.text.starts_with("Player."); });  // noticed late
        check(e.size() == 3 && e[0].text == "tick 测试" && e[0].kind == LogKind::Info && e[1].text == "3 of warning" && e[1].kind == LogKind::Warning && e[2].kind == LogKind::Error &&
                  e[2].text.find("loud") != std::string::npos, "messages", e.empty() ? "none" : e[0].text);
    }

    void storm() {
        const Value plain = call("Game", "Speed", {I(200000)}).value;
        std::vector<std::pair<ClassInfo, MethodInfo>> all;
        for (const char* n : {"Risky", "Guarded", "Deep"}) all.emplace_back(cls("Player"), method(cls("Player"), n));
        for (const auto& m : rt.methods(cls("Abi"))) all.emplace_back(cls("Abi"), m);
        for (const auto& [c, m] : all) rt.watch(c, m);
        const ULONGLONG from = GetTickCount64();
        const CallResult r = call("Game", "Storm", {I(1000)});
        check(text(r.value) == "0", "threads, exceptions and collections together", text(r.value) + " wrong, " + std::to_string(GetTickCount64() - from) + " ms " + r.error);
        for (const auto& [c, m] : all) rt.unwatch(m.handle);
        rt.watch(cls("Counter"), method(cls("Counter"), "Add"));
        const Value hooked = call("Game", "Speed", {I(200000)}).value;
        std::printf("     200000 calls: %s ms plain, %s ms monitored\n", text(plain).c_str(), text(hooked).c_str());
    }
    std::string scratch;
};

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc != 3) return std::printf("usage: mono_test <mono dll> <MonoBleedingEdge folder>\n"), 2;
    const std::string home = argv[2];
    HMODULE mono = LoadLibraryExA(argv[1], nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!mono) return std::printf("cannot load %s (%lu)\n", argv[1], GetLastError()), 2;
#define CALL(ret, name, args) reinterpret_cast<ret(__cdecl*) args>(GetProcAddress(mono, #name))
    std::string error;
    check(!create_mono_runtime(error) && !error.empty(), "refused before Mono has started", error);
    CALL(void, mono_set_dirs, (const char*, const char*))((home + "\\lib").c_str(), (home + "\\etc").c_str());
    if (GetFileAttributesA((home + "\\mscorlib.dll").c_str()) != INVALID_FILE_ATTRIBUTES) CALL(void, mono_set_assemblies_path, (const char*))(home.c_str());
    else if (const std::string path = home + "\\lib\\mono\\unityjit-win32"; GetFileAttributesA(path.c_str()) != INVALID_FILE_ATTRIBUTES)
        CALL(void, mono_set_assemblies_path, (const char*))(path.c_str());
    void* domain = CALL(void*, mono_jit_init_version, (const char*, const char*))("mono_test", "v4.0.30319");
    void* game = domain ? CALL(void*, mono_domain_assembly_open, (void*, const char*))(domain, TEST_GAME) : nullptr;
    if (!game) return std::printf("Mono did not start\n"), 2;
    const auto rt = create_runtime(error);
    if (!rt) return std::printf("%s\n", error.c_str()), 2;
    check(std::string(rt->backend()) == "Mono", "backend");
    Tester t{*rt};
    t.call("Game", "Begin");
    t.metadata();
    t.values();
    t.abi();
    t.compiled();
    t.exceptions();
    t.conditions();
    t.by_hand();
    t.successors();
    t.game_log();
    t.storm();
    check(rt->stop_watching(), "stopped");
    rt->collect();
    if (g_failures) std::printf("%d of %d FAILED\n", g_failures, g_checks);
    else std::printf("ALL %d PASSED\n", g_checks);
    std::fflush(stdout);
    TerminateProcess(GetCurrentProcess(), g_failures ? 1 : 0);  // Mono's own shutdown is not what is tested
}
