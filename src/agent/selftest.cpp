#include "agent/pick.h"
#include "agent/selftest.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include "agent/game_assets.h"
#include "agent/pins.h"
#include "agent/scene.h"
#include "agent/style.h"
#include "common/language.h"

namespace lens {
namespace {

const char* sample(const std::string& type) {
    if (type == "System.Single") return "1.5";
    if (type == "System.Int32") return "7";
    if (type == "System.Boolean") return "true";
    if (type == "UnityEngine.Vector2") return "(1, 2.5)";
    if (type == "UnityEngine.Vector3") return "(1, 2.5, 3)";
    if (type == "UnityEngine.Vector4" || type == "UnityEngine.Color") return "(0.5, 0.25, 0.75, 1)";
    if (type == "UnityEngine.Quaternion") return "(0, 0, 0, 1)";
    return nullptr;
}

// Calls engine math with known arguments and compares what the monitor decoded with the truth.
void test_monitor(IRuntime& rt, const std::vector<ClassInfo>& classes, std::FILE* out) {
    const std::string capture = rt.capture_game_log();
    std::fprintf(out, "capture game log: %s\n", capture.empty() ? "ok" : capture.c_str());
    std::vector<LogEntry> log;
    size_t refused = 0, compared = 0, wrong = 0, silent = 0, conditions = 0, misjudged = 0;
    for (const auto& cls : classes) {
        if (cls.name_space != "UnityEngine") continue;
        const std::string& n = cls.name;
        if (n != "Vector2" && n != "Vector3" && n != "Vector4" && n != "Color" && n != "Quaternion" && n != "Mathf" && n != "Debug") continue;
        for (const auto& m : rt.methods(cls)) {
            if (!m.is_static || !m.has_code) continue;
            std::vector<std::string> args;
            for (const auto& p : m.params)
                if (const char* v = sample(p.type)) args.push_back(v);
            const bool prints = n == "Debug" && (m.name == "LogWarning" || m.name == "Log") && m.params.size() == 1;
            if (prints) args = {"null"};
            else if (n == "Debug" || args.size() != m.params.size() || !(sample(m.return_type))) continue;
            const std::string error = rt.watch(cls, m);
            if (!error.empty()) {
                if (++refused <= 3) std::fprintf(out, "watch %s.%s: %s\n", n.c_str(), m.name.c_str(), error.c_str());
                continue;
            }
            log.clear();
            rt.take_log(log);
            log.clear();
            const std::vector<Argument> given(args.begin(), args.end());
            const InvokeResult truth = rt.invoke(nullptr, m, given);
            rt.take_log(log);
            if (!prints && truth.ok) {  // each value has to equal itself in a condition, and not differ from itself
                std::vector<std::pair<std::string, std::string>> known;
                const auto add = [&](const std::string& name, const std::string& type, std::string value) {
                    const bool group = value.starts_with('(');
                    if (group) value = value.substr(1, value.find(',') - 1);
                    if (value == "true" || value == "false" || value.find_first_not_of("-.0123456789") == value.npos)  // not infinity
                        known.emplace_back(name + (!group ? "" : type == "UnityEngine.Color" ? ".r" : ".x"), std::move(value));
                };
                for (size_t i = 0; i < args.size(); ++i) add(m.params[i].name, m.params[i].type, args[i]);
                add("return", m.return_type, truth.text);
                for (const auto& [name, value] : known)
                    for (const bool met : {true, false}) {
                        const std::string condition = name + (met ? " == " : " != ") + value;
                        const std::string problem = rt.set_condition(m.handle, condition);
                        std::vector<LogEntry> hits;
                        rt.take_log(hits);
                        hits.clear();
                        rt.invoke(nullptr, m, given);
                        rt.take_log(hits);
                        const auto seen = std::count_if(hits.begin(), hits.end(), [](const LogEntry& e) { return e.source == LogSource::Call; });
                        ++conditions;
                        if (!problem.empty() || (seen > 0) != met)
                            if (++misjudged <= 5) std::fprintf(out, "WRONG condition %s.%s %s: %zu logged %s\n", n.c_str(), m.name.c_str(), condition.c_str(), static_cast<size_t>(seen), problem.c_str());
                    }
            }
            rt.unwatch(m.handle);
            if (prints) {
                for (const auto& e : log) std::fprintf(out, "%s -> kind %d [%s] caller [%s]\n", m.name.c_str(), static_cast<int>(e.kind), e.text.c_str(), e.caller.c_str());
                continue;
            }
            const LogEntry* e = nullptr;
            for (const auto& x : log)
                if (x.values.size() == args.size() + 1 && x.text.starts_with(n + "." + m.name)) { e = &x; break; }
            if (!e) { ++silent; continue; }
            bool same = truth.ok && e->values.back().text == truth.text;
            for (size_t i = 0; i < args.size(); ++i) same &= e->values[i].text == args[i];
            ++compared;
            if (!same) ++wrong;
            if (!same || compared <= 3) std::fprintf(out, "%s %s | invoke gave %s | caller %s\n", same ? "ok" : "WRONG", e->text.c_str(), truth.text.c_str(), e->caller.c_str());
        }
    }
    std::fprintf(out, "monitor: compared %zu, wrong %zu, not seen %zu, refused %zu\n", compared, wrong, silent, refused);
    std::fprintf(out, "%s conditions: %zu tried, %zu misjudged\n", conditions && !misjudged ? "ok" : "WRONG", conditions, misjudged);
}

// Calls struct methods the way compiled code does, on a value whose results are known.
void test_structs(IRuntime& rt, const std::vector<ClassInfo>& classes, std::FILE* out) {
    size_t seen = 0, wrong = 0, watched = 0, refused = 0;
    std::vector<LogEntry> log;
    for (const auto& cls : classes) {
        if (cls.name_space != "UnityEngine" || cls.image != "UnityEngine.CoreModule.dll") continue;
        const size_t size = cls.name == "Vector2" ? 2 : cls.name == "Vector3" ? 3 : cls.name == "Vector4" ? 4 : 0;
        if (!size) continue;
        for (const auto& m : rt.methods(cls)) {
            if (m.is_static || !m.has_code) continue;
            const std::string error = rt.watch(cls, m);
            if (!error.empty()) {
                if (++refused <= 3) std::fprintf(out, "watch %s.%s: %s\n", cls.name.c_str(), m.name.c_str(), error.c_str());
                continue;
            }
            ++watched;
            void* const code = rt.entry_point(m);
            const bool square = m.name == "get_sqrMagnitude", length = m.name == "get_magnitude", unit = m.name == "Normalize";
            if (m.params.empty() && (square || length || unit)) {
                float v[4] = {3, 4, 0, 0};
                rt.take_log(log);
                log.clear();
                float result = 5;
                if (unit) reinterpret_cast<void(__cdecl*)(void*, void*)>(code)(v, m.handle);
                else result = reinterpret_cast<float(__cdecl*)(void*, void*)>(code)(v, m.handle);
                rt.take_log(log);
                const std::string before = size == 2 ? "(3, 4)" : size == 3 ? "(3, 4, 0)" : "(3, 4, 0, 0)";
                const LogEntry* e = nullptr;
                for (const auto& x : log)
                    if (x.text.starts_with(cls.name + "." + m.name + "(")) e = &x;
                const std::string expected = square ? "25" : "5";
                const bool ok = e && e->values.size() == 2 && e->values[0].text == before && result == (square ? 25.0f : 5.0f) &&
                                (unit ? e->values[1].text.starts_with("(0.6") : e->values[1].text == expected);
                ++seen;
                wrong += !ok;
                std::fprintf(out, "%s %s this %s -> %s\n", ok ? "ok" : "WRONG", e ? e->text.c_str() : (cls.name + "." + m.name + " not seen").c_str(),
                             e && !e->values.empty() ? e->values[0].text.c_str() : "?", e && !e->values.empty() ? e->values.back().text.c_str() : "?");
            }
            rt.unwatch(m.handle);
        }
    }
    std::fprintf(out, "structs: watched %zu, refused %zu, checked %zu, wrong %zu\n", watched, refused, seen, wrong);
}

// One object uses up the limit of a method. Once it is hidden, calls on others must be logged all the same.
void test_filter(IRuntime& rt, const std::vector<ClassInfo>& classes, std::FILE* out) {
    const auto find = [&](const char* name) {
        return std::find_if(classes.begin(), classes.end(), [&](const ClassInfo& c) { return c.name_space == "UnityEngine" && c.name == name; });
    };
    const auto base = find("Object"), transform = find("Transform");
    if (base == classes.end() || transform == classes.end()) return;
    std::string error;
    const auto objects = rt.instances(*transform, error);
    for (const auto& m : rt.methods(*base)) {
        if (m.name != "ToString" || m.is_static || !m.params.empty() || !m.has_code || objects.size() < 2) continue;
        error = rt.watch(*base, m);
        if (!error.empty()) break;
        void* const code = rt.entry_point(m);
        const auto call = [&](const ObjectPtr& o, int times) {
            for (int i = 0; i < times; ++i) reinterpret_cast<void*(__cdecl*)(const void*, void*)>(code)(o->identity(), m.handle);
        };
        const ObjectPtr &busy = objects[0].object, &chosen = objects[1].object;
        const auto logged = [&](const InstanceFilter& filter) {
            std::vector<LogEntry> log;
            rt.take_log(log);
            log.clear();
            for (const ULONGLONG second = GetTickCount64() / 1000; GetTickCount64() / 1000 == second;) Sleep(1);
            rt.set_filter(filter);
            call(busy, 150);
            call(chosen, 5);
            rt.take_log(log);
            return std::make_pair(std::count_if(log.begin(), log.end(), [&](const LogEntry& e) { return e.self == busy->identity(); }),
                                  std::count_if(log.begin(), log.end(), [&](const LogEntry& e) { return e.self == chosen->identity(); }));
        };
        InstanceFilter one, rest;  // hide one object; hide the class except for one object
        one.show(busy->identity(), objects[0].cls, false, rt.parent_of());
        rest.show_class(base->handle, false, rt.parent_of());
        rest.show(chosen->identity(), objects[1].cls, true, rt.parent_of());
        const auto without = logged({}), with = logged(one), only = logged(rest);
        rt.set_filter({});
        rt.unwatch(m.handle);
        std::fprintf(out, "filter: %s none %d+%d, one hidden %d+%d, one shown %d+%d (expected 100+0, 100+5, 100+5)\n",
                     without.first == 100 && without.second == 0 && with.first == 100 && with.second == 5 && only == with ? "ok" : "WRONG",
                     static_cast<int>(without.first), static_cast<int>(without.second), static_cast<int>(with.first), static_cast<int>(with.second),
                     static_cast<int>(only.first), static_cast<int>(only.second));
        return;
    }
    std::fprintf(out, "filter: not tested %s\n", error.c_str());
}

// What the panel shows of engine objects, compared with calling the getters directly.
void test_properties(IRuntime& rt, const std::vector<ClassInfo>& classes, std::FILE* out) {
    const auto find = [&](const char* name) {
        return std::find_if(classes.begin(), classes.end(), [&](const ClassInfo& c) { return c.name_space == "UnityEngine" && c.name == name; });
    };
    const auto object = find("GameObject"), transform = find("Transform");
    if (object == classes.end() || transform == classes.end()) return;
    std::string error;
    size_t seen = 0, components = 0, without = 0, read = 0, wrong = 0, failed = 0, refused = 0;
    const auto property = [](const ObjectView& v, const char* name) {
        const auto at = std::find_if(v.properties.begin(), v.properties.end(), [&](const Property& p) { return p.row.field.name == name; });
        return at == v.properties.end() ? nullptr : &*at;
    };
    LARGE_INTEGER from, to, hz;
    QueryPerformanceFrequency(&hz);
    double slowest = 0;
    for (const auto& i : rt.instances(*object, error)) {
        if (++seen > 200) break;
        QueryPerformanceCounter(&from);
        const ObjectView view = rt.inspect(i.object);
        QueryPerformanceCounter(&to);
        if (seen > 1) slowest = std::max(slowest, 1000.0 * static_cast<double>(to.QuadPart - from.QuadPart) / static_cast<double>(hz.QuadPart));
        if (!view.components_error.empty() && !without++) std::fprintf(out, "components: %s\n", view.components_error.c_str());
        components += view.components.size();
        for (const auto& c : view.components) {
            const ObjectView part = rt.inspect(c.object);
            for (const auto& p : part.properties) {
                if (!p.automatic) continue;
                ++read;
                if (p.failed && ++failed <= 5) std::fprintf(out, "property %s.%s: %s\n", c.type.c_str(), p.row.field.name.c_str(), p.row.text.c_str());
            }
            const Property* owner = property(part, "gameObject");
            if (owner && (!owner->row.ref || owner->row.ref->identity() != i.object->identity())) ++wrong;
            if (part.cls.handle != transform->handle) continue;
            for (const auto& m : rt.methods(*transform))
                if (m.name.starts_with("get_local") && m.params.empty() && !m.is_static)
                    if (const Property* p = property(part, m.name.c_str() + 4); p && p->automatic && rt.invoke(c.object, m, {}).text != p->row.text) ++wrong;
            if (const Property* p = property(part, "localScale"); p && p->setter && seen <= 20) {
                const std::string before = p->row.text;
                error = rt.write_property(c.object, *p, "(1.5, 2, 3)");
                const std::string changed = rt.read_property(c.object, *p).row.text;
                refused += !rt.write_property(c.object, *p, before).empty() || !error.empty() || !p->row.writable;
                wrong += changed != "(1.5, 2, 3)" || rt.read_property(c.object, *p).row.text != before;
            }
        }
    }
    std::fprintf(out, "%s properties: objects %zu, components %zu, values read %zu, failed %zu, wrong %zu, not written %zu, slowest %.2f ms\n",
                 components && read && !wrong && !refused && !failed ? "ok" : "WRONG", std::min<size_t>(seen, 200), components, read, failed, wrong, refused, slowest);
}

// Reads the whole hierarchy, compares it with the engine's own list and frames some objects of each kind.
void test_scene(Scene& scene, IRuntime& rt, const std::vector<ClassInfo>& classes, std::FILE* out) {
    LARGE_INTEGER from, to, hz;
    QueryPerformanceFrequency(&hz);
    const auto walk = [&](SceneRequest q, double& slowest, int& steps) {
        SceneTree tree;
        for (steps = 0, slowest = 0; !tree.done && steps < 5000; ++steps) {
            QueryPerformanceCounter(&from);
            tree = scene.walk(q);
            QueryPerformanceCounter(&to);
            slowest = std::max(slowest, 1000.0 * static_cast<double>(to.QuadPart - from.QuadPart) / static_cast<double>(hz.QuadPart));
        }
        return tree;
    };
    double slowest = 0;
    int steps = 0;
    SceneRequest q;
    q.revision = 1;
    q.rescan = true;
    SceneTree tree = walk(q, slowest, steps);
    std::fprintf(out, "scene: %zu objects, %zu rows folded, %d steps, slowest %.2f ms %s\n", tree.objects, tree.rows.size(), steps, slowest, tree.error.c_str());
    // Unfold everything, one level at a time.
    for (size_t before = 0; before != tree.rows.size() && q.revision < 60;) {
        before = tree.rows.size();
        for (const auto& r : tree.rows)
            if (r.object) q.open.insert(r.object->identity());
        ++q.revision;
        tree = walk(q, slowest, steps);
    }
    size_t listed = 0, wrong = 0, heads = 0, inactive = 0, hidden = 0;
    std::set<const void*> seen;
    for (const auto& r : tree.rows) {
        if (!r.object) {
            ++heads;
            std::fprintf(out, "  scene \"%s\", %d roots\n", r.name.c_str(), r.children);
            continue;
        }
        ++listed;
        if (!seen.insert(r.object->identity()).second) ++wrong;
        const ObjectView view = rt.inspect(r.object);
        const auto flags = std::find_if(view.properties.begin(), view.properties.end(), [](const Property& p) { return p.row.field.name == "hideFlags"; });
        const bool marked = flags != view.properties.end() && flags->read && !flags->row.text.starts_with("0");
        hidden += marked;
        inactive += !r.active;
        if (listed % 50 == 0 && scene.path_to(r.object).size() != static_cast<size_t>(r.depth)) ++wrong;
    }
    const auto object = std::find_if(classes.begin(), classes.end(), [](const ClassInfo& c) { return c.full_name() == "UnityEngine.GameObject"; });
    std::string error;
    size_t active = 0, missing = 0;
    if (object != classes.end())
        for (const auto& i : rt.instances(*object, error)) ++active, missing += !seen.contains(i.object->identity());
    std::fprintf(out, "%s scene: scenes %zu, listed %zu of %zu, active %zu, inactive %zu, marked as hidden %zu, missing %zu, wrong %zu, all unfolded in %d steps, slowest %.2f ms\n",
                 heads && listed && listed >= tree.objects && listed - tree.objects <= hidden && !missing && !wrong ? "ok" : "WRONG", heads, listed, tree.objects, active, inactive, hidden, missing, wrong, steps, slowest);
    q.search = "a";
    ++q.revision;
    const SceneTree hits = walk(q, slowest, steps);
    size_t matches = 0, loose = 0;
    for (size_t i = 0; i < hits.rows.size(); ++i) {
        matches += hits.rows[i].match;
        const bool leaf = i + 1 == hits.rows.size() || hits.rows[i + 1].depth <= hits.rows[i].depth;
        loose += leaf && !hits.rows[i].match;
    }
    std::fprintf(out, "%s search: %zu matches in %zu rows%s, %zu loose, %d steps, slowest %.2f ms\n", matches && !loose ? "ok" : "WRONG", matches, hits.rows.size(), hits.cut ? " (cut)" : "", loose, steps, slowest);
}

// Fields are found by name, and the objects listed for them have them.
void test_field_search(IRuntime& rt, std::FILE* out) {
    LARGE_INTEGER from, to, hz;
    QueryPerformanceFrequency(&hz);
    for (const char* text : {"health", "e"}) {
        QueryPerformanceCounter(&from);
        const FieldHits result = rt.find_fields({text});
        QueryPerformanceCounter(&to);
        std::size_t objects = 0, without = 0, looked = 0;
        for (const auto& hit : result.hits) {
            if (hit.field.is_static || looked >= 300) continue;
            ++looked;
            std::string error;
            const auto list = rt.instances(hit.cls, error);
            if (list.empty()) continue;
            const ObjectView view = rt.inspect(list.back().object);
            ++objects;
            without += std::none_of(view.rows.begin(), view.rows.end(), [&](const Row& r) { return r.field.handle == hit.field.handle; });
        }
        std::fprintf(out, "%s find field \"%s\": %zu hits, %zu returned, %.1f ms, first %s.%s; %zu of %zu have objects, %zu of those lack the field\n",
                     without ? "WRONG" : "ok", text, result.total, result.hits.size(), 1000.0 * static_cast<double>(to.QuadPart - from.QuadPart) / static_cast<double>(hz.QuadPart),
                     result.hits.empty() ? "" : result.hits[0].cls.name.c_str(), result.hits.empty() ? "" : result.hits[0].field.name.c_str(), objects, looked, without);
    }
}

// Points at places all over the picture. What the game says is there must be at that place when it is asked the other way round.
void test_picker(IRuntime& rt, std::FILE* out) {
    Picker picker(rt);
    const bool unreal = rt.features().actors;
    const auto method = [&](const char* cls, const char* name, std::size_t params) {
        const ClassInfo c = rt.find_class(cls);
        if (c.handle)
            for (const auto& m : rt.methods(c))
                if (m.name == name && (unreal || m.params.size() == params)) return m;
        return MethodInfo{};
    };
    const MethodInfo project = unreal ? method("Engine.PlayerController", "ProjectWorldLocationToScreen", 0) : method("UnityEngine.Camera", "WorldToScreenPoint", 1);
    const MethodInfo size = unreal ? method("Engine.PlayerController", "GetViewportSize", 0) : method("UnityEngine.Camera", "get_pixelRect", 0);
    ObjectPtr viewer;
    if (unreal) {
        std::vector<Value> all;
        rt.objects(rt.find_class("Engine.PlayerController"), all);
        if (!all.empty()) viewer = all.front().object;
    } else if (const MethodInfo main = method("UnityEngine.Camera", "get_main", 0); main.handle) {
        viewer = rt.call(nullptr, main, {}).value.object;
    }
    double width = 0, height = 0;
    if (viewer && size.handle) {
        const CallResult r = rt.call(viewer, size, {});
        if (unreal && r.outs.size() == 2) width = static_cast<double>(r.outs[0].integer), height = static_cast<double>(r.outs[1].integer);
        if (!unreal && r.value.fields.size() == 4) width = r.value.fields[2].second.real, height = r.value.fields[3].second.real;
    }
    LARGE_INTEGER from, to, hz;
    QueryPerformanceFrequency(&hz);
    std::size_t hits = 0, nameless = 0, compared = 0, astray = 0;
    double slowest = 0, total = 0, nearest = 1e9, farthest = 0;
    std::string error;
    std::map<std::string, int> found;
    constexpr int kSide = 15;
    for (int i = 0; i < kSide * kSide; ++i) {
        const double x = (i % kSide + 0.5) / kSide, y = (i / kSide + 0.5) / kSide;
        QueryPerformanceCounter(&from);
        const auto hit = picker.at(x, y, error);
        QueryPerformanceCounter(&to);
        const double ms = 1000.0 * static_cast<double>(to.QuadPart - from.QuadPart) / static_cast<double>(hz.QuadPart);
        if (i) slowest = std::max(slowest, ms), total += ms;
        if (!hit) continue;
        ++hits;
        nearest = std::min(nearest, hit->distance), farthest = std::max(farthest, hit->distance);
        if (hit->object.object) ++found[rt.text_of(hit->object.object) + (hit->component.object ? " / " + rt.text_of(hit->component.object) : "")];
        else ++nameless;
        if (!viewer || !project.handle || !width || !height) continue;
        std::vector<Value> args{hit->point};
        if (unreal) args.resize(project.given(), Value::of(false));
        const CallResult r = rt.call(viewer, project, args);
        const Value& at = unreal && !r.outs.empty() ? r.outs[0] : r.value;
        if (!r.error.empty() || at.fields.size() < 2) continue;
        ++compared;
        const double u = at.fields[0].second.real / width, v = at.fields[1].second.real / height;
        astray += std::abs(u - x) > 0.005 || std::abs((unreal ? v : 1 - v) - y) > 0.005;
    }
    std::fprintf(out, "%s picker: %zu of %d places have something, %zu objects, %zu without one; %zu compared, %zu astray; %g to %g away; locked %d; on average %.3f ms, slowest %.3f ms %s\n",
                 error.empty() && !astray && !nameless ? "ok" : "WRONG", hits, kSide * kSide, found.size(), nameless, compared, astray, hits ? nearest : 0, farthest, picker.cursor_locked(), total / (kSide * kSide - 1), slowest, error.c_str());
    int shown = 0;
    for (const auto& [name, times] : found)
        if (++shown <= 12) std::fprintf(out, "  %d times %s\n", times, name.c_str());
}

void test_by_hand(IRuntime& rt, const std::vector<ClassInfo>& classes, std::FILE* out);
void test_successor(Scene& scene, IRuntime& rt, const std::vector<ClassInfo>& classes, std::FILE* out);

}  // namespace

void run_selftest(IRuntime& rt, Scene& scene, std::FILE* out) {
    const auto classes = rt.classes();
    std::fprintf(out, "classes %zu\n", classes.size());
    size_t methods = 0, searched = 0, found = 0, read = 0, refs = 0, statics = 0, written = 0, failed = 0;
    bool invoked = false, flipped = false;
    for (const auto& cls : classes) {
        if (cls.image != "Assembly-CSharp.dll") continue;
        const auto list = rt.methods(cls);
        methods += list.size();
        std::string error;
        const auto instances = rt.instances(cls, error);
        if (!error.empty()) {
            if (error.find("UnityEngine.Object") == error.npos) std::fprintf(out, "instances %s: %s\n", cls.full_name().c_str(), error.c_str());
            continue;
        }
        ++searched;
        if (instances.empty()) continue;
        ++found;
        // Only classes with live instances: their static constructors have already run.
        for (const auto& row : rt.statics(cls)) statics += !row.text.empty();
        const ObjectPtr object = instances.front().object;
        for (const auto& row : rt.inspect(object).rows) {
            ++read;
            refs += row.ref != nullptr;
            if (!row.writable || row.text == "null") continue;
            const std::string problem = rt.write(object, row.field, row.text);
            if (problem.empty()) ++written;
            else if (++failed <= 10) std::fprintf(out, "write %s.%s = %s: %s\n", cls.name.c_str(), row.field.name.c_str(), row.text.c_str(), problem.c_str());
        }
        // Flip one bool, read it back and restore it. No game code runs in between.
        const auto rows = rt.inspect(object).rows;
        for (size_t i = 0; i < rows.size() && !flipped; ++i) {
            if (!rows[i].writable || rows[i].field.type != "System.Boolean") continue;
            const std::string before = rows[i].text, other = before == "true" ? "false" : "true";
            rt.write(object, rows[i].field, other);
            const std::string changed = rt.inspect(object).rows[i].text;
            rt.write(object, rows[i].field, before);
            const std::string restored = rt.inspect(object).rows[i].text;
            std::fprintf(out, "flip %s.%s: %s -> %s -> %s %s\n", cls.name.c_str(), rows[i].field.name.c_str(), before.c_str(),
                         changed.c_str(), restored.c_str(), changed == other && restored == before ? "ok" : "FAILED");
            flipped = true;
        }
        for (const auto& m : list)
            if (!invoked && !m.is_static && m.params.empty() && m.name.starts_with("Can")) {
                const auto r = rt.invoke(object, m, {});
                std::fprintf(out, "invoke %s.%s -> %s %s\n", cls.name.c_str(), m.name.c_str(), r.ok ? "ok" : "failed", r.text.c_str());
                invoked = true;
            }
    }
    std::fprintf(out, "Assembly-CSharp: methods %zu, unity classes %zu, with instances %zu\n", methods, searched, found);
    std::fprintf(out, "fields read %zu (references %zu, statics %zu), written back %zu, write failures %zu\n", read, refs, statics, written, failed);
    LARGE_INTEGER from, to, hz;
    QueryPerformanceFrequency(&hz);
    for (const char* text : {"update", "e"}) {
        QueryPerformanceCounter(&from);
        const MethodHits result = rt.find_methods({text});
        QueryPerformanceCounter(&to);
        std::fprintf(out, "find \"%s\": %zu hits, %zu returned, %.1f ms, first %s.%s\n", text, result.total, result.hits.size(),
                     1000.0 * static_cast<double>(to.QuadPart - from.QuadPart) / static_cast<double>(hz.QuadPart),
                     result.hits.empty() ? "" : result.hits[0].cls.name.c_str(), result.hits.empty() ? "" : result.hits[0].method.name.c_str());
    }
    test_field_search(rt, out);
    test_picker(rt, out);
    test_monitor(rt, classes, out);
    test_structs(rt, classes, out);
    test_filter(rt, classes, out);
    test_properties(rt, classes, out);
    test_scene(scene, rt, classes, out);
    test_by_hand(rt, classes, out);
    test_successor(scene, rt, classes, out);
}

std::vector<ObjectPtr> scene_objects(Scene& scene) {
    SceneRequest q;
    q.revision = 100;
    q.search = "a";
    SceneTree tree;
    for (int i = 0; !tree.done && i < 5000; ++i) tree = scene.walk(q);
    std::vector<ObjectPtr> out;
    for (const auto& r : tree.rows)
        if (r.match && r.active) out.push_back(r.object);
    return out;
}

void print_script_log(IRuntime& rt, std::FILE* out) {
    std::vector<LogEntry> log;
    rt.take_log(log);
    for (const auto& e : log)
        if (e.source == LogSource::Script) std::fprintf(out, "script: %s\n", e.text.c_str());
}

namespace {

// Calls and writes the way the panel does: with chosen objects, ref and out parameters, and into arrays.
void test_by_hand(IRuntime& rt, const std::vector<ClassInfo>& classes, std::FILE* out) {
    const auto find = [&](const char* name) {
        return std::find_if(classes.begin(), classes.end(), [&](const ClassInfo& c) { return c.name_space == "UnityEngine" && c.name == name; });
    };
    const auto base = find("Object"), object = find("GameObject");
    if (base == classes.end() || object == classes.end()) return;
    std::string error;
    const auto list = rt.instances(*object, error);
    size_t equal = 0, variables = 0, wrong = 0, cells = 0;
    if (list.size() > 1) {
        const ObjectPtr &a = list[0].object, &b = list[1].object;
        for (const auto& m : rt.methods(*base)) {
            if (m.name != "op_Equality" || !m.has_code) continue;
            const auto takes = rt.object_params(m);
            wrong += takes.size() != 2 || takes[0] != base->handle || !rt.accepts(takes[0], a);
            for (const auto& [x, y, expected] : {std::tuple<Argument, Argument, const char*>{a, a, "true"}, {a, b, "false"}, {a, "null", "false"}, {"null", "null", "true"}}) ++equal, wrong += rt.invoke(nullptr, m, {x, y}).text != expected;
        }
        const ObjectPtr array = rt.make_array(*object, 300).value.object;
        const ObjectView page = rt.inspect(array, 200);
        wrong += page.first != 200 || page.rows.size() != 100 || page.elements != 300;
        for (const Row& row : page.rows) {
            const Instance& i = list[cells++ % list.size()];
            wrong += row.accepts != object->handle || !rt.write(array, row.field, i.object).empty();
        }
        const ObjectView filled = rt.inspect(array, 200);
        for (size_t i = 0; i < filled.rows.size(); ++i) wrong += !filled.rows[i].ref || filled.rows[i].ref->identity() != list[i % list.size()].object->identity();
        for (const auto& c : classes)
            if (c.full_name() == "System.String" && page.rows.size()) wrong += rt.write(array, page.rows[0].field, rt.make_array(c, 1).value.object).empty();  // of another class
    }
    const auto numbers = [](const Value& v) {
        std::vector<float> all;
        if (v.kind == Value::Kind::Real) all.push_back(static_cast<float>(v.real));
        for (const auto& f : v.fields) all.push_back(static_cast<float>(f.second.real));
        return all;
    };
    for (const char* name : {"Mathf", "Vector2", "Vector3", "Quaternion"}) {
        const auto cls = find(name);
        if (cls == classes.end()) continue;
        for (const auto& m : rt.methods(*cls)) {
            if (!m.is_static || !m.has_code || !m.returned()) continue;
            std::vector<Argument> text;
            std::vector<Value> values;
            for (const auto& p : m.params) {
                const std::string type = p.type.ends_with('&') ? p.type.substr(0, p.type.size() - 1) : p.type;
                const char* v = type.starts_with("System.Single") || type.starts_with("UnityEngine.") ? sample(type) : nullptr;
                if (!v) break;
                text.push_back(v);
                float n[Pin::kSeries];
                size_t count = 0;
                numbers_in(v, n, count);
                Value value = Value::of(static_cast<double>(n[0]));
                if (count > 1) {
                    value = {};
                    value.kind = Value::Kind::Struct;
                    for (size_t i = 0; i < count; ++i) value.fields.emplace_back("", Value::of(static_cast<double>(n[i])));
                }
                if (p.pass != ParamInfo::Out) values.push_back(std::move(value));
            }
            if (text.size() != m.params.size()) continue;
            const CallResult truth = rt.call(nullptr, m, values);
            const InvokeResult r = rt.invoke(nullptr, m, text);
            if (!truth.error.empty() || !r.ok || r.outs.size() != truth.outs.size()) {
                ++wrong;
                std::fprintf(out, "%s.%s: %s %s\n", name, m.name.c_str(), truth.error.c_str(), r.text.c_str());
                continue;
            }
            for (size_t i = 0; i < r.outs.size(); ++i, ++variables) {
                float n[Pin::kSeries];
                size_t count = 0;
                const auto expected = numbers(truth.outs[i]);
                const bool same = numbers_in(r.outs[i].text, n, count) && std::equal(expected.begin(), expected.end(), n, n + count);
                if (!same && ++wrong) std::fprintf(out, "%s.%s gave %s\n", name, m.name.c_str(), r.outs[i].text.c_str());
            }
        }
    }
    std::fprintf(out, "%s by hand: %zu calls with objects, %zu ref and out values, %zu array elements, wrong %zu\n", (equal || cells) && !wrong ? "ok" : "WRONG", equal, variables, cells, wrong);
}

// Pins a value of an object of our own, which is then replaced, as in a change of scene.
void test_successor(Scene& scene, IRuntime& rt, const std::vector<ClassInfo>& classes, std::FILE* out) {
    const auto find = [&](const char* name) {
        return std::find_if(classes.begin(), classes.end(), [&](const ClassInfo& c) { return c.name_space == "UnityEngine" && c.name == name; });
    };
    const auto base = find("Object"), object = find("GameObject");
    if (base == classes.end() || object == classes.end()) return;
    const auto method = [&](const ClassInfo& cls, const char* name, const char* type) {
        for (const auto& m : rt.methods(cls))
            if (m.name == name && m.has_code && m.params.size() == 1 && m.params[0].type == type) return m;
        return MethodInfo{};
    };
    const MethodInfo make = method(*object, ".ctor", "System.String"), destroy = method(*base, "DestroyImmediate", "UnityEngine.Object");
    if (!make.handle || !destroy.handle) return void(std::fprintf(out, "successor: not tested, the game has no %s\n", make.handle ? "DestroyImmediate" : "constructor for objects"));
    const auto create = [&] {
        const Value v = rt.allocate(*object).value;
        rt.call(v.object, make, {Value::of(std::string("LudoLens test"))});
        return v;
    };
    PinReader reader(rt, [&](const ObjectPtr& o) {
        std::string place;
        for (const auto& parent : scene.path_to(o)) place += rt.text_of(parent) + "/";
        return place;
    });
    Value first = create();
    Pins pins;
    for (const auto& p : rt.inspect(first.object).properties)
        if (p.row.field.name == "transform") {  // of a component, so that its place matters
            const ObjectPtr part = p.row.ref;
            for (const auto& q : rt.inspect(part).properties)
                if (q.automatic && q.row.field.name == "gameObject") pins.add("test", {part, q.row.field, q}, {{first.object, std::nullopt}, {part, std::nullopt}});
        }
    if (pins.all().empty()) {
        rt.call(nullptr, destroy, {first});
        return void(std::fprintf(out, "WRONG successor: nothing to pin\n"));
    }
    const Pin& pin = pins.all()[0];
    pins.update(reader.read(pins.requests()));
    const bool before = pin.now.alive && pin.origin && pin.origin->place.find("LudoLens test") != std::string::npos;
    rt.call(nullptr, destroy, {first});
    pins.update(reader.read(pins.requests()));
    const bool gone = !pin.now.alive;
    const Value second = create();
    Sleep(1100);
    LARGE_INTEGER from, to, hz;
    QueryPerformanceFrequency(&hz);
    QueryPerformanceCounter(&from);
    pins.update(reader.read(pins.requests()));
    QueryPerformanceCounter(&to);
    const bool after = pin.now.alive && pin.now.row.ref && pin.now.row.ref->identity() == second.object->identity() && pin.history.size() == 1 && pin.history[0].moved;
    rt.call(nullptr, destroy, {second});
    std::fprintf(out, "%s successor: pinned %d, noticed as gone %d, followed %d, search took %.2f ms\n", before && gone && after ? "ok" : "WRONG", before, gone, after,
                 1000.0 * static_cast<double>(to.QuadPart - from.QuadPart) / static_cast<double>(hz.QuadPart));
}

}  // namespace

// Follows values of real objects.
void test_pins(IRuntime& rt, const std::vector<ClassInfo>& classes, std::FILE* out) {
    const auto transform = std::find_if(classes.begin(), classes.end(), [](const ClassInfo& c) { return c.name_space == "UnityEngine" && c.name == "Transform"; });
    if (transform == classes.end()) return;
    std::string error;
    Pins pins;
    PinReader reader(rt, [](const ObjectPtr&) { return std::string(); });
    size_t objects = 0;
    for (const auto& i : rt.instances(*transform, error)) {
        if (++objects > 20) break;
        const ObjectView view = rt.inspect(i.object);
        for (const auto& p : view.properties)
            if (p.automatic) pins.add(view.label, {i.object, p.row.field, p}, {{i.object, std::nullopt}});
        for (const auto& r : view.rows) pins.add(view.label, {i.object, r.field, std::nullopt});
    }
    LARGE_INTEGER from, to, hz;
    QueryPerformanceFrequency(&hz);
    QueryPerformanceCounter(&from);
    for (int i = 0; i < 10; ++i) pins.update(reader.read(pins.requests()));
    QueryPerformanceCounter(&to);
    size_t failed = 0, changed = 0, curves = 0;
    for (const auto& p : pins.all()) failed += !p.read || !p.now.error.empty(), changed += p.changes != 0, curves += p.series != 0;
    std::fprintf(out, "%s pins: %zu values, %zu with curves, %zu failed, %zu changed by themselves, %.2f ms for all\n", !pins.all().empty() && curves && !failed && !changed ? "ok" : "WRONG",
                 pins.all().size(), curves, failed, changed, 100.0 * static_cast<double>(to.QuadPart - from.QuadPart) / static_cast<double>(hz.QuadPart));
}

// Writes values back unchanged, changes a few for a moment, and runs harmless functions of the engine.
static void survey_changes(IRuntime& rt, const std::vector<Instance>& all, std::FILE* out) {
    size_t written = 0, texts = 0, refused = 0, changed = 0;
    std::map<std::string, std::string> reasons;
    bool text_changed = false;
    std::string text_result = "nothing to try it on";
    for (const auto& i : all) {
        if (written > 30000) break;
        for (const Row& row : rt.inspect(i.object).rows) {
            if (!row.writable) continue;
            const bool text = row.field.type == "String" || row.field.type == "Name" || row.field.type == "Text";
            if (text && (row.field.type == "Text" || ++texts > 100)) continue;  // writing a Text ends its translation
            const std::string error = rt.write(i.object, row.field, row.text);
            std::string problem;
            ++written;
            if (!error.empty()) ++refused, reasons.emplace(row.field.type, error + " <- " + row.text);
            else if (const Row again = rt.read_field(i.object, row.field, problem); again.text != row.text) ++changed, reasons.emplace(row.field.type, again.text + " <- " + row.text);
            if (row.field.type == "String" && !text_changed && !row.text.empty()) {
                text_changed = true;
                const std::string wanted = "LudoLens \xE6\xB5\x8B\xE8\xAF\x95 with quite a long text";
                text_result = rt.write(i.object, row.field, wanted);
                const std::string now = rt.read_field(i.object, row.field, problem).text;
                const std::string back = rt.write(i.object, row.field, row.text);
                text_result += now == wanted && back.empty() && rt.read_field(i.object, row.field, problem).text == row.text ? "ok" : " WRONG " + now + " " + back;
            }
        }
    }
    std::fprintf(out, "%s wrote back %zu values: %zu refused, %zu changed\n%s string: %s\n", written && !refused && !changed ? "ok" : "WRONG", written, refused, changed,
                 text_result == "ok" ? "ok" : "WRONG", text_result.c_str());
    for (const auto& [type, why] : reasons) std::fprintf(out, "  %s: %s\n", type.c_str(), why.c_str());

    std::string error;
    const auto pawns = rt.instances(rt.find_class("Engine.Actor"), error);
    size_t tried = 0, wrong = 0;
    for (const auto& a : pawns) {
        if (tried >= 40) break;
        const ObjectView before = rt.inspect(a.object);
        for (const Row& row : before.rows) {
            const bool flag = row.field.type == "bool";
            if (!row.writable || (!flag && row.field.name != "CustomTimeDilation")) continue;
            ++tried;
            const std::string other = flag ? row.text == "true" ? "false" : "true" : "2.5";
            wrong += !rt.write(a.object, row.field, other).empty();
            const ObjectView now = rt.inspect(a.object);  // bits that share a byte must stay
            for (size_t r = 0; r < now.rows.size(); ++r) wrong += now.rows[r].text != (now.rows[r].field.handle == row.field.handle ? other : before.rows[r].text);
            wrong += !rt.write(a.object, row.field, row.text).empty() || rt.read_field(a.object, row.field, error).text != row.text;
            wrong += rt.write(a.object, row.field, "nonsense").empty();
        }
    }
    std::fprintf(out, "%s changed and restored %zu values, %zu wrong\n", tried && !wrong ? "ok" : "WRONG", tried, wrong);
    if (!rt.features().calls) return void(std::fprintf(out, "WRONG no functions can be run\n"));

    const auto find = [&](const char* cls, const char* name) {
        for (const auto& m : rt.methods(rt.find_class(cls)))
            if (m.name == name) return m;
        return MethodInfo{};
    };
    const auto check = [&](const char* cls, const char* name, const std::vector<Argument>& args, const std::string& expected) {
        const MethodInfo m = find(cls, name);
        if (!m.handle) return void(std::fprintf(out, "WRONG no function %s\n", name));
        const InvokeResult r = rt.invoke(nullptr, m, args);
        std::string got = r.text;
        for (const Row& row : r.outs) got += "; " + row.field.name + " " + row.text;
        std::fprintf(out, "%s %s -> %s\n", (r.ok ? got : "") == expected ? "ok" : "WRONG", name, got.c_str());
    };
    check("KismetMathLibrary", "Add_IntInt", {"19", "23"}, "42");
    check("KismetMathLibrary", "FClamp", {"7.5", "1", "2.5"}, "2.5");
    check("KismetMathLibrary", "MakeVector", {"1.5", "-2", "3"}, "(1.5, -2, 3)");
    check("KismetMathLibrary", "BreakVector", {"(4, 5, 6.5)", "", "", ""}, std::string(tr("Done", "已执行")) + "; X 4; Y 5; Z 6.5");
    check("KismetMathLibrary", "Not_PreBool", {"true"}, "false");
    check("KismetStringLibrary", "Concat_StrStr", {"Game", "Lens \xE6\xB5\x8B"}, "LudoLens \xE6\xB5\x8B");
    check("KismetStringLibrary", "Conv_StringToName", {"Some_12"}, "Some_12");
    check("KismetTextLibrary", "Conv_StringToText", {"LudoLens \xE6\xB5\x8B"}, "LudoLens \xE6\xB5\x8B");
    check("KismetStringLibrary", "ParseIntoArray", {"a,b,c", ",", "true"}, "Array<String> (3)");
    const auto named = [](std::initializer_list<std::pair<std::string, Value>> fields) {
        Value v;
        v.kind = Value::Kind::Struct;
        v.fields.assign(fields.begin(), fields.end());
        return v;
    };
    const CallResult size = rt.call(nullptr, find("KismetMathLibrary", "VSize"), {named({{"X", Value::of(3.0)}, {"Y", Value::of(std::int64_t{4})}, {"Z", Value::of(0.0)}})});
    std::fprintf(out, "%s VSize -> %g %s\n", size.value.real == 5 ? "ok" : "WRONG", size.value.real, size.error.c_str());

    // A list made for the call.
    if (const MethodInfo count = find("KismetArrayLibrary", "FilterArray"); count.handle && !pawns.empty()) {
        const ClassInfo actor = rt.find_class("Engine.Actor");
        Value a_pawn;
        a_pawn.kind = Value::Kind::Object;
        a_pawn.object = pawns[0].object;
        std::vector<Value> args;
        std::size_t position = 0;
        for (const auto& p : count.params) {
            if (p.pass == ParamInfo::Out) continue;
            if (position++ == 0) args.push_back(named({{"", a_pawn}, {"", a_pawn}, {"", a_pawn}}));
            else args.push_back(rt.type_object(actor).value);
        }
        const CallResult r = rt.call(nullptr, count, args);
        const std::size_t got = !r.outs.empty() && r.outs[0].object ? rt.array_length(r.outs[0].object) : 0;
        std::fprintf(out, "%s list of 3 given, %zu came back %s\n", got == 3 ? "ok" : "WRONG", got, r.error.c_str());
    }

    // On objects: where actors are, asked in two ways, and a list as an out parameter.
    const MethodInfo location = find("Engine.Actor", "K2_GetActorLocation");
    size_t same = 0, differ = 0;
    for (const auto& a : pawns) {
        if (rt.life_of(a.object) != Life::Unity || !rt.placed_as(a.object)) continue;  // sequences hold actors that are in no level
        const auto field = [&](const ObjectPtr& o, const char* name) {
            for (Row& row : rt.inspect(o).rows)
                if (row.field.name == name) return row;
            return Row{};
        };
        const Row root = field(a.object, "RootComponent");
        if (!root.ref || field(root.ref, "AttachParent").ref || field(root.ref, "bAbsoluteLocation").text == "true") continue;
        const std::string there = field(root.ref, "RelativeLocation").text, asked = rt.invoke(a.object, location, {}).text;
        if (there == asked) ++same;
        else if (++differ < 4) std::fprintf(out, "  %s: %s, function %s\n", a.label.c_str(), there.c_str(), asked.c_str());
        if (same + differ >= 300) break;
    }
    std::fprintf(out, "%s locations: %zu same, %zu differ\n", same > differ * 20 ? "ok" : "WRONG", same, differ);
    const auto worlds = rt.instances(rt.find_class("PlayerController"), error);
    if (!worlds.empty()) {
        Value world, cls = rt.type_object(rt.find_class("Engine.Actor")).value;
        world.kind = Value::Kind::Object, world.object = worlds.back().object, world.cls = worlds.back().cls;
        const CallResult list = rt.call(nullptr, find("GameplayStatics", "GetAllActorsOfClass"), {world, cls});
        const size_t count = list.outs.empty() || !list.outs[0].object ? 0 : rt.array_length(list.outs[0].object);
        const bool first = count && rt.get_element(list.outs[0].object, 0).value.object && !rt.get_element(list.outs[0].object, count).error.empty();
        std::fprintf(out, "%s GetAllActorsOfClass: %zu of %zu actors %s\n", count && first && count <= pawns.size() ? "ok" : "WRONG", count, pawns.size(), list.error.c_str());
        const InvokeResult typed = rt.invoke(nullptr, find("GameplayStatics", "GetAllActorsOfClass"), {worlds.back().object, "Engine.Actor", ""});
        std::fprintf(out, "%s the same with text: %s, first %s\n", typed.ok && typed.outs.size() == 1 && typed.outs[0].ref && !rt.inspect(typed.outs[0].ref).rows.empty() ? "ok" : "WRONG",
                     typed.ok ? typed.outs[0].text.c_str() : typed.text.c_str(), typed.ok && typed.outs[0].ref ? rt.inspect(typed.outs[0].ref).rows[0].text.c_str() : "-");
    }
    const InvokeResult none = rt.invoke(nullptr, location, {}), few = rt.invoke(nullptr, find("KismetMathLibrary", "Add_IntInt"), {"1"}), bad = rt.invoke(nullptr, find("KismetMathLibrary", "Add_IntInt"), {"1", "x"});
    std::fprintf(out, "%s refused: %s | %s | %s\n", !none.ok && !few.ok && !bad.ok ? "ok" : "WRONG", none.text.c_str(), few.text.c_str(), bad.text.c_str());
}

void survey_assets(IRuntime& rt, std::FILE* out) {
    LARGE_INTEGER hz, from, to;
    QueryPerformanceFrequency(&hz);
    const auto lap = [&] {
        QueryPerformanceCounter(&to);
        const double ms = 1000.0 * static_cast<double>(to.QuadPart - from.QuadPart) / static_cast<double>(hz.QuadPart);
        QueryPerformanceCounter(&from);
        return ms;
    };
    QueryPerformanceCounter(&from);
    GameAssets source(rt);
    for (std::size_t k = 0; k < source.kinds().size(); ++k) {
        const AssetKind& kind = source.kinds()[k];
        std::vector<GameAsset> all;
        std::string error;
        double slowest = 0, total = 0;
        int steps = 0;
        for (bool done = false; !done; ++steps) {
            AssetPart part = source.list(k, !steps);
            done = part.done;
            if (error.empty()) error = part.error;
            all.insert(all.end(), std::make_move_iterator(part.assets.begin()), std::make_move_iterator(part.assets.end()));
            const double ms = lap();
            slowest = std::max(slowest, ms), total += ms;
        }
        std::vector<const GameAsset*> loaded;
        std::size_t unnamed = 0;
        for (const auto& a : all) {
            unnamed += a.name.empty();
            if (a.object) loaded.push_back(&a);
        }
        std::fprintf(out, "%s assets, %s: %zu, loaded %zu, unnamed %zu; %d steps, slowest %.1f ms, %.1f ms in all; such as %s %s\n", error.empty() ? "ok" : "--", kind.english, all.size(), loaded.size(), unnamed, steps, slowest, total,
                     all.empty() ? "nothing" : (all.back().path.empty() ? all.back().name : all.back().path).c_str(), error.c_str());
        const std::size_t step = std::max<std::size_t>(1, loaded.size() / 12);
        std::size_t facts = 0, looked = 0, small = 0, large = 0, varied = 0;
        std::map<std::string, int> problems;
        double small_most = 0, small_all = 0, large_most = 0;
        lap();
        for (std::size_t i = 0; i < loaded.size(); i += step, ++looked) {
            facts += !source.details(loaded[i]->object).facts.empty();
            if (!kind.pictures) continue;
            lap();
            const AssetPicture s = source.picture(loaded[i]->object, 96, true);
            double ms = lap();
            small_all += ms;
            if (looked) small_most = std::max(small_most, ms);
            const AssetPicture l = source.picture(loaded[i]->object, 512, false);
            if (ms = lap(); looked) large_most = std::max(large_most, ms);
            small += s.pixels.size() == 96 * 96 * 4;
            large += !l.pixels.empty() && l.pixels.size() == std::size_t{4} * l.width * l.height;
            varied += std::any_of(s.pixels.begin(), s.pixels.end(), [&](std::uint8_t p) { return p != s.pixels.front() && p != 255; });
            if (!s.error.empty()) ++problems[s.error];
        }
        std::fprintf(out, "   looked at %zu: with facts %zu", looked, facts);
        if (kind.pictures) std::fprintf(out, "; pictures %zu small, %zu large, %zu not of one colour; %.1f ms each, slowest %.1f, large %.1f", small, large, varied, looked ? small_all / static_cast<double>(looked) : 0, small_most, large_most);
        std::fprintf(out, "\n");
        for (const auto& [text, n] : problems) std::fprintf(out, "   %d x %s\n", n, text.c_str());
        if (const auto closed = std::find_if(all.begin(), all.end(), [](const GameAsset& a) { return !a.object && a.path.starts_with("/Game/"); }); closed != all.end()) {
            std::string refused;
            lap();
            const GameAsset opened = source.load(closed->path, refused);
            const double ms = lap();
            const AssetPicture p = opened.object && kind.pictures ? source.picture(opened.object, 512, false) : AssetPicture{};
            std::fprintf(out, "%s loaded %s: %s, %.1f ms; picture %u x %u %s\n", opened.object && source.details(opened.object).alive ? "ok" : "WRONG", closed->path.c_str(), opened.object ? opened.type.c_str() : refused.c_str(), ms, p.width, p.height, p.error.c_str());
        }
        lap();
    }
}

void survey_actors(Scene& scene, IRuntime& rt, std::FILE* out) {
    if (!rt.features().actors) return void(std::fprintf(out, "WRONG no hierarchy\n"));
    LARGE_INTEGER from, to, hz;
    QueryPerformanceFrequency(&hz);
    double slowest = 0;
    int steps = 0;
    SceneRequest q;
    q.revision = 1;
    q.rescan = true;
    const auto walk = [&] {
        SceneTree tree;
        for (steps = 0, slowest = 0; !tree.done && steps < 5000; ++steps) {
            QueryPerformanceCounter(&from);
            tree = scene.walk(q);
            QueryPerformanceCounter(&to);
            slowest = std::max(slowest, 1000.0 * static_cast<double>(to.QuadPart - from.QuadPart) / static_cast<double>(hz.QuadPart));
        }
        return tree;
    };
    SceneTree tree = walk();
    std::fprintf(out, "hierarchy: %zu actors, %zu rows folded, scanned in %d steps, slowest %.2f ms\n", tree.objects, tree.rows.size(), steps, slowest);
    q.rescan = false;
    for (size_t before = 0; before != tree.rows.size() && q.revision < 60;) {
        before = tree.rows.size();
        for (const auto& r : tree.rows)
            if (r.object) q.open.insert(r.object->identity());
        ++q.revision;
        tree = walk();
    }
    // The engine's functions tell what an actor is attached to, whether it is hidden, and which actors there are.
    const ClassInfo actor = rt.find_class("Engine.Actor");
    std::optional<MethodInfo> parent_of, all_of, root_of, above_of, owner_of;  // UE 4.14 only tells it for components
    for (const auto& m : rt.methods(actor))
        if (m.name == "GetAttachParentActor") parent_of = m;
        else if (m.name == "K2_GetRootComponent") root_of = m;
    for (const auto& m : rt.methods(rt.find_class("Engine.SceneComponent")))
        if (m.name == "GetAttachParent") above_of = m;
    for (const auto& m : rt.methods(rt.find_class("Engine.ActorComponent")))
        if (m.name == "GetOwner") owner_of = m;
    const ClassInfo statics = rt.find_class("Engine.GameplayStatics");
    for (const auto& m : rt.methods(statics))
        if (m.name == "GetAllActorsOfClass") all_of = m;
    std::map<const void*, const SceneRow*> seen;
    std::vector<const SceneRow*> above;
    size_t listed = 0, twice = 0, astray = 0, paths = 0, attached = 0, hidden = 0, asked = 0, second = 0, deepest = 0, shown = 0;
    ObjectPtr context;
    for (const auto& r : tree.rows) {
        if (!r.object) {
            if (shown++ < 12) std::fprintf(out, "  level \"%s\", %d actors\n", r.name.c_str(), r.children);
            above.clear();
            continue;
        }
        ++listed;
        if (!context) context = r.object;
        twice += !seen.emplace(r.object->identity(), &r).second;
        above.resize(static_cast<size_t>(r.depth) - 1);
        const SceneRow* parent = above.empty() ? nullptr : above.back();
        above.push_back(&r);
        attached += parent != nullptr;
        hidden += !r.active;
        deepest = std::max(deepest, above.size());
        if (parent && attached <= 8) std::fprintf(out, "  %s is attached to %s\n", r.name.c_str(), parent->name.c_str());
        const auto path = scene.path_to(r.object);
        paths += path.size() != above.size() || path.back()->identity() != r.object->identity() || (parent && path[path.size() - 2]->identity() != parent->object->identity());
        if (parent_of || (root_of && above_of && owner_of)) {
            const auto ask = [&](const ObjectPtr& o, const MethodInfo& m) { return o ? rt.call(o, m, {}).value : Value{}; };
            const bool chain = root_of && above_of && owner_of;
            const auto by_component = [&] { return ask(ask(ask(r.object, *root_of).object, *above_of).object, *owner_of); };
            const void* const listed_under = parent ? parent->object->identity() : nullptr;
            const auto told_by = [](const Value& v) -> const void* { return v.kind == Value::Kind::Object && v.object ? v.object->identity() : nullptr; };
            Value v = parent_of ? ask(r.object, *parent_of) : by_component();
            // The engine silently skips functions of actors whose level is not in use, but not those of their components.
            if (parent_of && chain && told_by(v) != listed_under)
                for (const auto& f : rt.fields(actor))
                    if (f.name == "RootComponent") v = ask(ask(rt.get(r.object, f).value.object, *above_of).object, *owner_of), ++second;
            const void* told = told_by(v);
            ++asked;
            if (told != listed_under && astray++ < 5)
                std::fprintf(out, "  %s: listed under %s, the engine says %s\n", rt.text_of(r.object).c_str(), parent ? rt.text_of(parent->object).c_str() : "nothing", told ? rt.text_of(v.object).c_str() : "nothing");
        }
    }
    size_t told = 0, missing = 0;
    std::string error;
    if (all_of && context) {
        std::vector<Value> args(all_of->given());
        args[0].kind = args[1].kind = Value::Kind::Object;
        args[0].object = context;
        args[1] = rt.type_object(actor).value;
        const CallResult r = rt.call(nullptr, *all_of, args);
        error = r.error;
        std::vector<ObjectPtr> arrays;
        if (r.value.object) arrays.push_back(r.value.object);
        for (const Value& v : r.outs)
            if (v.object) arrays.push_back(v.object);
        for (const auto& array : arrays) {
            for (size_t i = 0, n = rt.array_length(array); i < n; ++i) {
                const Value v = rt.get_element(array, i).value;
                if (v.kind != Value::Kind::Object || !v.object) continue;
                ++told;
                missing += !seen.contains(v.object->identity());
            }
        }
    }
    std::fprintf(out, "%s hierarchy: listed %zu of %zu, attached %zu, %zu deep, hidden %zu; twice %zu, wrong paths %zu; %zu asked about their parent, %zu of them in a second way, %zu differ; the engine lists %zu, missing %zu %s\n",
                 listed && listed == tree.objects && !twice && !paths && asked == listed && !astray && told && !missing ? "ok" : "WRONG", listed, tree.objects, attached, deepest, hidden, twice, paths, asked, second, astray, told, missing, error.c_str());
    q.search = "er";
    ++q.revision;
    const SceneTree hits = walk();
    size_t matches = 0, loose = 0, expected = 0;
    for (const auto& r : tree.rows) expected += r.object && contains(r.name, q.search);
    for (size_t i = 0; i < hits.rows.size(); ++i) {
        matches += hits.rows[i].match;
        loose += (i + 1 == hits.rows.size() || hits.rows[i + 1].depth <= hits.rows[i].depth) && !hits.rows[i].match;
    }
    std::fprintf(out, "%s hierarchy search: %zu of %zu matches in %zu rows%s, %zu loose, %d steps, slowest %.2f ms\n", !loose && (hits.cut || matches == expected) ? "ok" : "WRONG", matches, expected, hits.rows.size(), hits.cut ? " (cut)" : "", loose, steps, slowest);
    // From a component to its actor, and nothing for what is in no level.
    size_t parts = 0, lost = 0;
    for (const auto& i : rt.instances(rt.find_class("Engine.SceneComponent"), error)) {
        if (++parts > 2000) break;
        const auto path = scene.path_to(i.object);
        if (!path.empty()) lost += !seen.contains(path.back()->identity());
    }
    const bool none = scene.path_to(rt.instances(rt.find_class("Package"), error).front().object).empty();
    std::fprintf(out, "%s hierarchy of components: %zu tried, %zu lost\n", parts && !lost && none ? "ok" : "WRONG", parts, lost);
}

// Frames many actors and compares with where the engine says their middle is in the picture.
void survey_frames(Scene& scene, IRuntime& rt, std::FILE* out) {
    std::string error;
    const auto method = [&](const char* cls, const char* name) {
        for (const auto& m : rt.methods(rt.find_class(cls)))
            if (m.name == name) return m;
        return MethodInfo{};
    };
    const MethodInfo project = method("Engine.PlayerController", "ProjectWorldLocationToScreen"), bounds = method("Engine.KismetSystemLibrary", "GetComponentBounds"), size_of = method("Engine.PlayerController", "GetViewportSize"),
                     player_of = method("Engine.GameplayStatics", "GetPlayerController");
    const auto number = [](const Value& v, size_t i) { return i < v.fields.size() ? v.fields[i].second.real : 0.0; };
    size_t kinds[5] = {}, tried = 0, turned = 0, close = 0, dashed = 0, in_view = 0, compared = 0, astray = 0, failed = 0, lines = 0, refused = 0;
    double slowest = 0, total = 0;
    auto all = rt.instances(rt.find_class("Engine.Actor"), error);
    // Single components as well: these can be compared, as the engine tells the bounds of each.
    const auto meshes = rt.instances(rt.find_class("Engine.StaticMeshComponent"), error);
    const size_t actors = all.size(), some = std::max<size_t>(1, actors / 150);
    std::vector<ObjectPtr> objects;
    for (size_t i = 0; i < actors; i += some) objects.push_back(all[i].object);
    const size_t first_mesh = objects.size();
    for (size_t i = 0, step = std::max<size_t>(1, meshes.size() / 300); i < meshes.size(); i += step) objects.push_back(meshes[i].object);
    std::map<std::string, int> errors;
    for (size_t i = 0; i < objects.size(); ++i) {
        if (!scene.frame(objects[i])) {
            ++refused;
            continue;
        }
        scene.frame_lines();
        const FrameView view = scene.frame_lines();
        ++tried;
        if (!view.state.error.empty()) {
            failed += !view.state.error.starts_with(tr("The level", "这个物体所在的关卡")), ++errors[view.state.error];
            continue;
        }
        ++kinds[view.state.kind];
        turned += view.state.turned, close += view.state.close, dashed += view.state.dashed, lines += view.lines.size(), in_view += !view.lines.empty();
        slowest = std::max(slowest, view.state.milliseconds), total += view.state.milliseconds;
        if (i < first_mesh || view.state.close || view.state.kind != FrameState::Renderers) continue;
        Value self, zero = Value::of(std::int64_t{0});
        self.kind = Value::Kind::Object, self.object = objects[i];
        const ObjectPtr player = rt.call(nullptr, player_of, {self, zero}).value.object;
        const CallResult box = rt.call(nullptr, bounds, {self});
        if (!player || box.outs.size() < 2) continue;
        std::vector<Value> args(project.given(), Value::of(false));
        args[0] = box.outs[0];
        const CallResult middle = rt.call(player, project, args), size = rt.call(player, size_of, {});
        if (!middle.value.truth || size.outs.size() != 2 || view.lines.empty()) continue;
        float low_x = 1e9f, low_y = 1e9f, high_x = -1e9f, high_y = -1e9f;
        for (const auto& l : view.lines) low_x = std::min({low_x, l.x0, l.x1}), low_y = std::min({low_y, l.y0, l.y1}), high_x = std::max({high_x, l.x0, l.x1}), high_y = std::max({high_y, l.y0, l.y1});
        const double x = number(middle.outs[0], 0) / static_cast<double>(size.outs[0].integer), y = number(middle.outs[0], 1) / static_cast<double>(size.outs[1].integer);
        if (std::abs(x) > 5 || std::abs(y) > 5) continue;  // next to the plane of the camera, where numbers grow without limit
        ++compared;
        if (x < low_x - 0.002 || x > high_x + 0.002 || y < low_y - 0.002 || y > high_y + 0.002) {
            if (astray++ < 5) std::fprintf(out, "  frame of %s: %.3f..%.3f, %.3f..%.3f does not contain %.3f, %.3f\n", rt.text_of(objects[i]).c_str(), low_x, high_x, low_y, high_y, x, y);
        }
    }
    scene.frame(nullptr);
    const bool cleared = scene.frame_lines().lines.empty();
    for (const auto& [what, times] : errors) std::fprintf(out, "  frame: %d times %s\n", times, what.c_str());
    std::fprintf(out, "%s frames: %zu objects, %zu in no level, failed %zu; none %zu, renderers %zu, colliders %zu, position %zu; turning %zu, camera inside %zu, telling what is hidden %zu, ahead %zu with %zu lines; %zu compared, %zu astray; on average %.2f ms, slowest %.2f ms\n",
                 tried && !failed && !kinds[0] && compared && !astray && cleared ? "ok" : "WRONG", tried, refused, failed, kinds[0], kinds[1], kinds[2], kinds[4], turned, close, dashed, in_view, lines, compared, astray, total / static_cast<double>(std::max<size_t>(1, tried)), slowest);
}

void run_survey(IRuntime& rt, std::FILE* out) {
    LARGE_INTEGER hz, from, to;
    QueryPerformanceFrequency(&hz);
    const auto lap = [&] {
        QueryPerformanceCounter(&to);
        const double ms = 1000.0 * static_cast<double>(to.QuadPart - from.QuadPart) / static_cast<double>(hz.QuadPart);
        QueryPerformanceCounter(&from);
        return ms;
    };
    QueryPerformanceCounter(&from);
    const auto classes = rt.classes();
    std::fprintf(out, "%s\nclasses %zu, %.1f ms\n", rt.backend(), classes.size(), lap());
    test_field_search(rt, out);
    test_picker(rt, out);
    lap();
    // The same, in small steps, as the panel does to notice when classes are loaded or unloaded.
    {
        int steps = 0;
        double longest = 0;
        const auto look = [&] {
            for (;;) {
                ClassLook l = rt.look_for_classes();
                ++steps, longest = std::max(longest, lap());
                if (l.done) return l;
            }
        };
        lap();
        const ClassLook at_first = look();
        const int first_steps = steps;
        const double first_longest = std::exchange(longest, 0);
        const ClassLook then = look();
        std::set<Handle> all;
        for (const auto& c : at_first.classes) all.insert(c.handle);
        size_t absent = 0;
        for (const auto& c : classes) absent += !all.contains(c.handle);
        std::fprintf(out, "%s classes in steps: %zu, absent %zu, changed %d then %d; %d steps, slowest %.2f ms, then %.2f ms\n",
                     at_first.changed && !then.changed && all.size() == classes.size() && !absent ? "ok" : "WRONG", all.size(), absent, at_first.changed, then.changed, first_steps, first_longest, longest);
    }
    {
        std::set<std::string> loaded;
        for (const auto& c : classes) loaded.insert(c.full_name());
        lap();
        int steps = 0;
        double longest = 0, total = 0;
        ClassLook list;
        do {
            list = rt.list_blueprints();
            const double ms = lap();
            ++steps, longest = std::max(longest, ms), total += ms;
        } while (!list.done);
        size_t known = 0, bad = 0;
        std::string sample;
        for (const auto& c : list.classes) {
            known += loaded.contains(c.full_name());
            bad += c.handle || !c.path.starts_with("/" + c.name_space + "/") || !c.path.ends_with("." + c.name) || !c.name.ends_with("_C");
            if (!loaded.contains(c.full_name())) sample = c.path;
        }
        // Listing them must not have loaded any.
        std::fprintf(out, "%s Blueprints among the files %zu, loaded %zu, malformed %zu; classes now %zu; %d steps, slowest %.2f ms, %.1f ms in all; such as %s\n",
                     !bad ? "ok" : "WRONG", list.classes.size(), known, bad, rt.classes().size(), steps, longest, total, sample.c_str());
        lap();
    }
    size_t methods = 0, unnamed = 0;
    for (const auto& c : classes) {
        unnamed += c.name.empty() || c.name == "?";
        for (const auto& m : rt.methods(c)) {
            ++methods;
            unnamed += m.name == "?" || m.return_type.find('?') != std::string::npos;
            for (const auto& p : m.params) unnamed += p.name == "?" || p.type.find('?') != std::string::npos;
        }
    }
    std::fprintf(out, "%s methods %zu, %.1f ms; %zu without a name\n", methods && !unnamed ? "ok" : "WRONG", methods, lap(), unnamed);

    const ClassInfo object = rt.find_class("Object"), actor = rt.find_class("Engine.Actor");
    std::string error;
    const auto all = rt.instances(object, error);
    std::fprintf(out, "%s objects %zu, %.1f ms %s\n", all.size() > 1000 && actor.handle ? "ok" : "WRONG", all.size(), lap(), error.c_str());
    std::map<std::string, std::pair<size_t, std::string>> unreadable;  // by type
    size_t rows = 0, parts = 0, elements = 0, dead = 0, differ = 0, moved = 0, components = 0;
    double slowest = 0;
    std::string slow;
    std::map<std::string, int> samples;
    std::map<std::string, std::string> texts;  // different ones, to look over
    const auto look = [&](const ObjectPtr& o, bool deeper, const auto& self) -> void {
        LARGE_INTEGER start, end;
        QueryPerformanceCounter(&start);
        const ObjectView view = rt.inspect(o);
        QueryPerformanceCounter(&end);
        if (const double ms = 1000.0 * static_cast<double>(end.QuadPart - start.QuadPart) / static_cast<double>(hz.QuadPart); ms > slowest) slowest = ms, slow = view.label;
        dead += !view.alive;
        elements += view.array ? view.rows.size() : 0;
        const std::string kind = view.array ? view.cls.name.substr(0, view.cls.name.find('<')) : "";
        if (!view.rows.empty() && (kind == "Map" || kind == "Set") && samples[kind]++ < 3) {
            std::fprintf(out, "  %s\n", view.label.c_str());
            for (size_t i = 0; i < view.rows.size() && i < 4; ++i) std::fprintf(out, "    %s = %s\n", view.rows[i].field.name.c_str(), view.rows[i].text.c_str());
        }
        components += view.components.size();
        for (const Row& row : view.rows) {
            ++rows;
            if ((row.field.type == "Text" || row.field.type.starts_with("Soft<")) && !row.text.empty() && row.text != "null" && texts.size() < 5000) texts.emplace(row.text, view.label + " " + row.field.name);
            if (row.text == "…" || row.text == "?" || row.field.type.find('?') != std::string::npos) {
                auto& at = unreadable[row.field.type];
                if (!at.first++) at.second = view.label + " " + row.field.name;
            }
            std::string problem;
            const Row again = rt.read_field(o, row.field, problem);
            differ += !problem.empty() || again.text != row.text;
            if (!row.ref) continue;
            moved += !again.ref || again.ref->identity() != row.ref->identity();
            if (rt.life_of(row.ref) == Life::Plain && deeper) ++parts, self(row.ref, view.rows.size() < 200 && !view.array, self);
        }
    };
    for (const auto& i : all) look(i.object, true, look);
    std::fprintf(out, "%s looked at all: %zu values, %zu structs and containers, %zu elements, %zu components; %zu not found, %zu differ when read again, %zu lead elsewhere; %.1f ms, slowest %.2f ms (%s)\n",
                 dead || differ || moved || !components ? "WRONG" : "ok", rows, parts, elements, components, dead, differ, moved, lap(), slowest, slow.c_str());
    for (const auto& [type, what] : unreadable) std::fprintf(out, "  not shown: %zu of type %s, for example %s\n", what.first, type.c_str(), what.second.c_str());
    size_t place = 0;
    for (const auto& [text, where] : texts)
        if (place++ % (texts.size() / 40 + 1) == 0) std::fprintf(out, "  text: %s | %s\n", text.substr(0, 90).c_str(), where.c_str());
    // A few in full, to compare with what the game shows.
    for (const char* name : {"PlayerController", "Pawn", "WorldSettings", "TextBlock"}) {
        const auto found = rt.instances(rt.find_class(name), error);
        std::fprintf(out, "%s: %zu\n", name, found.size());
        if (found.empty()) continue;
        const ObjectView view = rt.inspect(found.back().object);
        std::fprintf(out, " %s\n", view.label.c_str());
        for (const auto& c : view.components) std::fprintf(out, "  + %s %s\n", c.type.c_str(), c.name.c_str());
        for (const auto& row : view.rows) std::fprintf(out, "  %s %s = %s\n", row.field.type.c_str(), row.field.name.c_str(), row.text.c_str());
    }
    survey_changes(rt, all, out);
    std::fprintf(out, "changes %.1f ms\n", lap());
}

// Monitors calls that this makes itself, whose arguments and results are known.
static void survey_calls(IRuntime& rt, std::FILE* out) {
    const ClassInfo math = rt.find_class("KismetMathLibrary"), strings = rt.find_class("KismetStringLibrary");
    const auto find = [&](const ClassInfo& cls, const char* name) {
        for (const auto& m : rt.methods(cls))
            if (m.name == name) return m;
        return MethodInfo{};
    };
    const auto run = [&](const MethodInfo& m, const std::vector<Argument>& args) { return rt.invoke(nullptr, m, args).text; };
    std::vector<LogEntry> log;
    const auto check = [&](const char* what, const std::string& expected) {
        log.clear();
        rt.take_log(log);
        std::string got;
        for (const auto& e : log)
            if (e.source == LogSource::Call) got += (got.empty() ? "" : " | ") + e.text;
        std::fprintf(out, "%s %s: %s\n", got == expected ? "ok" : "WRONG", what, got.c_str());
    };
    const MethodInfo add = find(math, "Add_IntInt"), split = find(math, "BreakVector"), join = find(strings, "Concat_StrStr");
    std::string error;
    for (const auto& [cls, m] : {std::pair(math, add), std::pair(math, split), std::pair(strings, join)}) error += rt.watch(cls, m);
    run(add, {"19", "23"});
    run(split, {"(4, 5, 6.5)", "", "", ""});
    run(join, {"Game", "Lens"});
    check("monitored calls", "KismetMathLibrary.Add_IntInt(19, 23) = 42 | KismetMathLibrary.BreakVector((4, 5, 6.5)) = X 4, Y 5, Z 6.5 | KismetStringLibrary.Concat_StrStr(Game, Lens) = LudoLens" + error);
    error = rt.set_condition(add.handle, "A > 5 && return < 100") + rt.set_condition(split.handle, "InVec.Y == 2") + rt.set_condition(join.handle, "B ~ \"LEN\"");
    for (const char* a : {"3", "50", "99"}) run(add, {a, "4"});
    for (const char* v : {"(1, 2, 3)", "(3, 2.5, 1)"}) run(split, {v, "", "", ""});
    for (const char* b : {"Lens", "Boy"}) run(join, {"Game", b});
    check("conditions", "KismetMathLibrary.Add_IntInt(50, 4) = 54 | KismetMathLibrary.BreakVector((1, 2, 3)) = X 1, Y 2, Z 3 | KismetStringLibrary.Concat_StrStr(Game, Lens) = LudoLens" + error);
    const std::string bad = rt.set_condition(add.handle, "C > 1"), whole = rt.set_condition(split.handle, "InVec == 1");
    std::fprintf(out, "%s refused conditions: %s | %s\n", !bad.empty() && !whole.empty() ? "ok" : "WRONG", bad.c_str(), whole.c_str());
    for (const auto* m : {&add, &split, &join}) rt.unwatch(m->handle);
    run(add, {"1", "1"});
    check("no longer monitored", "");

    // As a script does it: sees the values, and changes them.
    struct Change final : CallObserver {
        std::string seen, errors;
        void enter(Call& c) override {
            seen += std::to_string(c.argument(0).integer) + "," + std::to_string(c.argument(1).integer);
            errors += c.set_argument(0, Value::of(std::int64_t{100}));
        }
        void leave(Call& c) override {
            seen += "=" + std::to_string(c.result().integer);
            errors += c.set_result(Value::of(c.result().integer * 2));
        }
    };
    const auto change = std::make_shared<Change>();
    error = rt.observe(math, add, change);
    const std::string got = run(add, {"1", "2"});
    rt.unobserve(change.get());
    const std::string after = run(add, {"1", "2"});
    std::fprintf(out, "%s changed by a hook: saw %s, gave %s, afterwards %s %s\n", change->seen == "1,2=102" && got == "204" && after == "3" && error.empty() && change->errors.empty() ? "ok" : "WRONG",
                 change->seen.c_str(), got.c_str(), after.c_str(), (error + change->errors).c_str());
}

// Monitors thousands of functions at once and lets the game run.
void begin_call_survey(IRuntime& rt, std::FILE* out) {
    survey_calls(rt, out);
    {  // print something the way a Blueprint does
        std::vector<LogEntry> log;
        rt.take_log(log);
        std::string ignored;
        const std::string problem = rt.capture_game_log();
        const ClassInfo library = rt.find_class("Engine.KismetSystemLibrary");
        const auto context = rt.instances(rt.find_class("Engine.Actor"), ignored);
        int printed = 0, told = 0;
        bool errors = true;
        for (const auto& m : rt.methods(library)) {
            if (m.name != "PrintString" && m.name != "PrintText" && m.name != "PrintWarning") continue;
            if (const std::string refused = rt.watch(library, m); !refused.empty()) std::fprintf(out, "WRONG %s cannot be monitored as well: %s\n", m.name.c_str(), refused.c_str());
            std::vector<Argument> args;
            for (const auto& p : m.params) args.push_back(p.name == "WorldContextObject" ? Argument(context.front().object) : p.type == "String" || p.type == "Text" ? Argument("LudoLens 测试 " + m.name) : p.type == "LinearColor" ? Argument("(0, 0, 0, 0)") : p.type == "bool" ? Argument("false") : Argument(p.type == "Name" ? "None" : "0"));
            const InvokeResult r = rt.invoke(nullptr, m, args);
            printed += r.ok;
            if (!r.ok) std::fprintf(out, "  %s: %s\n", m.name.c_str(), r.text.c_str());
        }
        // Ask the game's own libraries about objects that are missing; these functions only look something up.
        int asked = 0;
        const Handle libraries = rt.find_class("Engine.BlueprintFunctionLibrary").handle;
        for (const auto& cls : rt.classes()) {
            if (!libraries || cls.handle == libraries || rt.parent_of()(cls.handle) != libraries) continue;
            for (const auto& m : rt.methods(cls)) {
                if (m.address || !m.is_static || !(m.name.starts_with("Get") || m.name.starts_with("Is"))) continue;
                const auto objects = rt.object_params(m);
                std::vector<Argument> args;
                bool simple = true;
                for (size_t i = 0; i < m.params.size(); ++i) {
                    const std::string& type = m.params[i].type;
                    const bool world = m.params[i].name.find("WorldContext") != std::string::npos;
                    simple &= objects[i] || type == "bool" || type == "int32" || type == "float" || type == "double" || type == "String" || type == "Name" || m.params[i].pass == ParamInfo::Out;
                    args.push_back(world ? Argument(context.front().object) : objects[i] ? Argument("null") : type == "bool" ? Argument("false") : Argument(type == "Name" || type == "String" ? "None" : "0"));
                }
                if (simple && ++asked <= 60) rt.invoke(nullptr, m, args);
            }
        }
        std::fprintf(out, "  asked %d functions about nothing\n", asked);
        rt.take_log(log);
        const auto calls = std::count_if(log.begin(), log.end(), [](const LogEntry& e) { return e.source == LogSource::Call && e.text.find("LudoLens 测试 Print") != e.text.npos && e.kind == LogKind::Call; });
        std::fprintf(out, "%s %d of these calls monitored at the same time\n", calls == printed ? "ok" : "WRONG", static_cast<int>(calls));
        for (const auto& e : log) {
            if (e.source != LogSource::Game) continue;
            const bool ours = e.text.starts_with("LudoLens 测试 Print");
            told += ours && (e.kind == LogKind::Warning) == e.text.ends_with("Warning");
            errors &= !e.text.starts_with("Errors of Blueprints");
            std::fprintf(out, "  log: %d %s   <- %s\n", static_cast<int>(e.kind), e.text.c_str(), e.caller.c_str());
        }
        std::fprintf(out, "%s game log: %d printed, %d told, %s %s\n", printed == 3 && told == 3 && errors && problem.empty() ? "ok" : "WRONG", printed, told, errors ? "errors as well" : "without errors", problem.c_str());
    }
    LARGE_INTEGER hz, from, to;
    QueryPerformanceFrequency(&hz);
    QueryPerformanceCounter(&from);
    std::size_t scripts = 0, natives = 0;
    std::map<std::string, std::size_t> refused;
    for (const auto& cls : rt.classes())
        for (const auto& m : rt.methods(cls)) {
            if ((m.address ? natives : scripts) >= (m.address ? 5000u : 6000u)) continue;
            if (const std::string error = rt.watch(cls, m); error.empty()) ++(m.address ? natives : scripts);
            else ++refused[error];
        }
    QueryPerformanceCounter(&to);
    std::fprintf(out, "%s monitoring %zu functions of C++, %zu of Blueprints, %.0f ms\n", natives && scripts ? "ok" : "WRONG", natives, scripts,
                 1000.0 * static_cast<double>(to.QuadPart - from.QuadPart) / static_cast<double>(hz.QuadPart));
    for (const auto& [why, n] : refused) std::fprintf(out, "  %zu refused: %s\n", n, why.c_str());
}

void end_call_survey(IRuntime& rt, std::FILE* out) {
    std::vector<LogEntry> log;
    rt.take_log(log);
    std::map<Handle, bool> native;
    for (const auto& cls : rt.classes())
        for (const auto& m : rt.methods(cls)) native[m.handle] = m.address != nullptr;
    std::uint64_t calls[2]{}, busy[2]{};
    for (const auto& w : rt.watches()) calls[native[w.method]] += w.calls, busy[native[w.method]] += w.calls != 0;
    std::size_t entries = 0, values = 0, unknown = 0, broken = 0, from_script = 0, other_thread = 0, deep = 0;
    std::map<std::string, int> shown;
    std::map<std::string, int> messages;
    for (const auto& e : log)
        if (e.source == LogSource::Game) ++messages[std::to_string(static_cast<int>(e.kind)) + " " + e.text.substr(0, 200) + "   <- " + e.caller + (e.values.empty() ? "" : " of " + e.values[0].text)];
    for (const auto& [what, times] : messages) std::fprintf(out, "  game log, %d times: %s\n", times, what.c_str());
    for (const auto& e : log) {
        if (e.source != LogSource::Call) continue;
        ++entries;
        other_thread += e.thread != GetCurrentThreadId();
        from_script += e.stack && e.stack->size() > 1;
        deep += e.stack && e.stack->size() > 2;
        broken += e.text.find("<unreadable>") != e.text.npos || e.text.find("<?>") != e.text.npos || e.kind == LogKind::Error;
        for (const auto& v : e.values) ++values, unknown += v.text == "…";
        if (shown.size() < 60 && !shown[e.text.substr(0, e.text.find('('))]++) std::fprintf(out, "  %s   <- %s\n", e.text.substr(0, 230).c_str(), e.caller.c_str());
    }
    std::fprintf(out, "%s live: %llu calls of %llu C++ functions, %llu of %llu Blueprint ones; %zu entries, %zu called by Blueprints, %zu deeper, %zu on other threads, %zu values, %zu not told, %zu broken\n",
                 calls[0] + calls[1] && entries && !broken ? "ok" : "WRONG", calls[1], busy[1], calls[0], busy[0], entries, from_script, deep, other_thread, values, unknown, broken);
}

void begin_live_test(IRuntime& rt, std::FILE* out) {
    test_pins(rt, rt.classes(), out);
    size_t watched = 0, refused = 0;
    std::map<std::string, std::vector<std::string>> reasons;
    for (const auto& cls : rt.classes())
        if (cls.image == "Assembly-CSharp.dll" || cls.image == "UnityEngine.UI.dll")
            for (const auto& m : rt.methods(cls))
                if (m.params.empty() && (m.name == "Update" || m.name == "LateUpdate" || m.name == "FixedUpdate" || m.name == "PerformUpdate"))
                    if (const std::string error = rt.watch(cls, m); error.empty()) ++watched;
                    else ++refused, reasons[error].push_back(cls.name + "." + m.name);
    std::fprintf(out, "live: watching %zu, refused %zu\n", watched, refused);
    for (const auto& [reason, names] : reasons) {
        std::fprintf(out, "  %zu refused: %s:", names.size(), reason.c_str());
        for (size_t i = 0; i < names.size() && i < 20; ++i) std::fprintf(out, " %s", names[i].c_str());
        std::fputc('\n', out);
    }
}

void end_live_test(IRuntime& rt, std::FILE* out) {
    std::vector<LogEntry> log;
    rt.take_log(log);
    size_t called = 0, deep = 0, wrong = 0;
    const LogEntry* deepest = nullptr;
    for (const auto& e : log) {
        if (e.source != LogSource::Call) continue;
        wrong += !e.stack || e.stack->empty() || e.stack->front() != e.caller;
        if (!e.stack) continue;
        deep += e.stack->size() > 2;
        if (!deepest || e.stack->size() > deepest->stack->size()) deepest = &e;
    }
    if (deepest) {
        std::fprintf(out, "%s stacks: %zu longer than two, the longest is that of %s:\n", wrong ? "WRONG" : "ok", deep, deepest->text.c_str());
        for (const auto& name : *deepest->stack) std::fprintf(out, "    %s\n", name.c_str());
    }
    for (const auto& w : rt.watches())
        if (w.calls) {
            ++called;
            std::fprintf(out, "  %s: %llu calls, %llu not logged, shared %d\n", w.label.c_str(), static_cast<unsigned long long>(w.calls),
                         static_cast<unsigned long long>(w.skipped), w.shared);
        }
    for (size_t i = 0; i < log.size() && i < 4; ++i)
        std::fprintf(out, "  depth %d %s this=[%s] %.3f ms from %s\n", log[i].depth, log[i].text.c_str(),
                     log[i].values.empty() ? "" : log[i].values[0].text.c_str(), log[i].milliseconds, log[i].caller.c_str());
    std::fprintf(out, "live: %zu methods called, %zu entries\nDONE\n", called, log.size());
}

}  // namespace lens
