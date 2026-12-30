#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <shared_mutex>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "common/language.h"
#include "runtime/monitor.h"
#include "runtime/runtime.h"
#include "runtime/unreal/layout.h"
#include "runtime/unreal/relay.h"

// Unreal describes its classes with objects of its own, which are read directly from memory; see runtime/unreal/layout.h.
// Changes are written there as well, and functions run through UObject::ProcessEvent. Only the engine can make names and
// can allocate the memory of strings, so it is asked to by calling functions of its own.
namespace lens {
namespace {

using unreal::Name;
using Bytes = const std::uint8_t*;

constexpr std::size_t P = sizeof(void*);

template <class T> T load(const void* base, std::size_t offset = 0) { return unreal::get<T>(base, offset); }

constexpr std::uint32_t kDefaultObject = 0x10, kArchetype = 0x20;                              // EObjectFlags
constexpr std::uint32_t kPendingKill = 1u << 29, kGarbage = 1u << 21;                           // EInternalObjectFlags; the latter since 5.0
constexpr std::uint64_t kConst = 0x2, kParam = 0x80, kOut = 0x100, kReturn = 0x400, kReference = 0x8000000;  // EPropertyFlags
constexpr std::uint32_t kBlueprintEvent = 0x8000000, kNative = 0x400, kStatic = 0x2000;         // EFunctionFlags
constexpr std::size_t kMaxText = 2000, kMaxStructText = 200, kMaxCallText = 200;

enum class Kind {
    Unknown, Bool, I8, I16, I32, I64, U8, U16, U32, U64, F32, F64, Name, Str, Text,
    Object, Class, Weak, Lazy, Asset, Soft, Interface, Struct, Array, Set, Map, Delegate, Multicast, Enum, Sparse,
};

bool is_number(Kind k) { return k >= Kind::I8 && k <= Kind::F64; }
bool is_container(Kind k) { return k == Kind::Array || k == Kind::Set || k == Kind::Map; }

template <class T> std::string number(T v) {
    char buf[64];
    const auto r = std::to_chars(buf, buf + sizeof(buf), v);
    return {buf, r.ptr};
}

std::string hex(std::uintptr_t v) {
    char buf[32];
    const auto r = std::to_chars(buf, buf + sizeof(buf), v, 16);
    return "0x" + std::string(buf, r.ptr);
}

std::string unsupported() { return tr("Not supported for Unreal games yet", "暂不支持虚幻引擎游戏"); }
std::string gone() { return tr("The object no longer exists", "对象已被回收"); }

// The way from a struct or container to one of its parts.
struct Step {
    const void* property{};  // a member; null for an element
    std::int32_t index{};    // of an element, its place in memory: sets and maps have gaps
    auto operator<=>(const Step&) const = default;
};

// An object, or a struct or container inside of one. The latter move in memory, so the way to them is followed anew each time.
class Ref final : public ObjectRef {
public:
    const void* identity() const override { return id; }
    bool is_same(const ObjectRef& other) const override {
        const auto* o = dynamic_cast<const Ref*>(&other);
        return o && id == o->id && object == o->object && cls == o->cls && name == o->name && index == o->index && (!serial || serial == o->serial);
    }
    const void* object{};
    const void* cls{};
    Name name;
    std::int32_t index{}, serial{};  // parts of menus often have the same names, and get the addresses of earlier ones
    std::vector<Step> steps;
    const void* id{};
    std::shared_ptr<void> held;  // `object` is not one, but what a call left behind: a struct of the type `cls`
};

// What a Ref leads to.
struct Place {
    enum What { Nothing, Struct, Items } what = Nothing;  // an object counts as a struct
    const void* type{};  // the struct or class, or the property that holds the items
    Bytes at{};
    bool fixed{};  // the items are the `ArrayDim` values of a property like `int32 Ammo[4]`
};

struct Element {
    const void* property{};
    Bytes at{};
    bool single{};  // one of several values of the property
    const void* key{};
    Bytes key_at{};
};

std::size_t g_super;  // for functions that take no context
void* parent(void* cls) { return const_cast<void*>(load<const void*>(cls, g_super)); }

class UnrealRuntime final : public IRuntime {
    struct Observed;
    struct End;

public:
    explicit UnrealRuntime(unreal::Tables tables) : t_(std::move(tables)), l_(t_.layout()), name_("Unreal " + version()) {
        g_super = l_.super;
        each_object([&](const void* o) {
            if (!level_class_ && name_of(o) == "Level" && class_of(o) == t_.class_class) level_class_ = o;
            if (!soft_path_ && name_of(o) == "SoftObjectPath" && name_of(class_of(o)) == "ScriptStruct") soft_path_ = o;
            if (!interface_class_ && name_of(o) == "Interface" && class_of(o) == t_.class_class) interface_class_ = o;
        });
        const auto member = [&](const void* cls, const char* name) -> const void* {
            for (const void* p : properties(cls))
                if (field_name(p) == name) return p;
            return nullptr;
        };
        root_ = member(t_.actor_class, "RootComponent"), hidden_ = member(t_.actor_class, "bHidden");
        if (root_) attached_ = member(detail(root_), "AttachParent");
        if (level_class_) owning_world_ = member(level_class_, "OwningWorld");
        find_interfaces();
    }

    const char* backend() const override { return name_.c_str(); }
    Features features() const override { return {false, l_.process_event != 0, l_.interpreter != nullptr, false, level_class_ && root_ && attached_ && hidden_, l_.process_event != 0}; }

    std::vector<ClassInfo> classes() override {
        std::vector<ClassInfo> out;
        each_object([&](const void* o) {
            if (is_class(o)) out.push_back(describe(o));
        });
        return out;
    }
    ClassLook look_for_classes() override {
        const auto now = [] {
            LARGE_INTEGER t, hz;
            QueryPerformanceCounter(&t), QueryPerformanceFrequency(&hz);
            return 1000.0 * static_cast<double>(t.QuadPart) / static_cast<double>(hz.QuadPart);
        };
        const double until = now() + 1.2;
        for (const std::size_t n = t_.object_count(); look_.at < n;) {
            for (const std::size_t end = std::min(n, look_.at + 500); look_.at < end; ++look_.at) {
                const void* o = t_.object(look_.at);
                if (!o || load<std::uint32_t>(o, unreal::Layout::flags) & (kDefaultObject | kArchetype)) continue;
                const auto [it, fresh] = look_.kinds.try_emplace(class_of(o));
                if (fresh) it->second = derives(it->first, t_.class_class);
                if (it->second) look_.found.push_back(o);
            }
            if (look_.at < n && now() > until) return {};
        }
        ClassLook out{true, false, {}};
        std::unordered_map<const void*, Known> current;
        const bool first = known_.empty();
        for (const void* o : look_.found) {
            if (!is_listed(o)) continue;  // unloaded in the meantime
            Known k{load<Name>(o, unreal::Layout::name), load<const void*>(o, unreal::Layout::outer), {}};
            // Another class may have taken its place in memory.
            if (const auto old = known_.find(o); old != known_.end() && old->second.name == k.name && old->second.outer == k.outer) k.info = std::move(old->second.info), known_.erase(old);
            else k.info = describe(o), out.changed = true;
            current.emplace(o, std::move(k));
        }
        out.changed = first || out.changed || !known_.empty();
        known_ = std::move(current);
        look_ = {};
        {
            const std::lock_guard lock(caches_);  // these go by the addresses of structs, which are unloaded as well
            plain_.clear();
            editable_.clear();
        }
        if (!out.changed) return out;
        for (const auto& [handle, k] : known_) out.classes.push_back(k.info);
        follow_watches();
        return out;
    }

    // From the asset registry. Games have the Blueprints, the classes made from them, or both, depending on how they were
    // packaged. The first steps ask for one kind each, which takes the engine a moment; the others read what it gave.
    ClassLook list_blueprints() override {
        static constexpr std::pair<const char*, const char*> kKinds[] = {
            {"/Script/Engine", "BlueprintGeneratedClass"}, {"/Script/Engine", "Blueprint"}, {"/Script/Engine", "AnimBlueprint"}, {"/Script/UMGEditor", "WidgetBlueprint"}};
        if (catalog_.asked < std::size(kKinds)) {
            const auto [module, kind] = kKinds[catalog_.asked++];
            if (const Assets list = ask_registry(module, kind); list.data) catalog_.lists.push_back(list);
            return {};
        }
        const ULONGLONG begin = GetTickCount64();
        while (!catalog_.lists.empty()) {
            const Assets& list = catalog_.lists.back();
            for (const std::size_t end = std::min(list.count, catalog_.at + 200); catalog_.at < end; ++catalog_.at) {
                const Bytes asset = list.data + catalog_.at * list.stride;
                std::string package = t_.text(load<Name>(asset, list.package)), name = t_.text(load<Name>(asset, list.name));
                if (!package.starts_with('/') || name.empty()) continue;
                if (!name.ends_with("_C")) name += "_C";  // the class that is made from the Blueprint
                std::string path = package + "." + name;
                ClassInfo info = in_package(std::move(package), std::move(name));
                info.path = std::move(path);
                catalog_.found.try_emplace(info.path, std::move(info));
            }
            if (catalog_.at == list.count) catalog_.lists.pop_back(), catalog_.at = 0;
            if (GetTickCount64() != begin) return {};
        }
        ClassLook out{true, true, {}};
        for (auto& [path, info] : catalog_.found) out.classes.push_back(std::move(info));
        catalog_ = {};
        return out;
    }

    bool loaded_assets(Handle cls, std::size_t& at, std::size_t count, std::vector<LoadedAsset>& out) override {
        const std::size_t n = t_.object_count();
        if (!is_class(cls)) return false;
        for (const std::size_t end = std::min(n, at + count); at < end; ++at) {
            const void* o = t_.object(at);
            if (!o || load<std::uint32_t>(o, unreal::Layout::flags) & (kDefaultObject | kArchetype)) continue;
            if (!derives(class_of(o), cls) || is_destroyed(o)) continue;
            // What a game makes while it runs is in a package of the engine's own, or inside another object.
            const void* package = load<const void*>(o, unreal::Layout::outer);
            if (!package || load<const void*>(package, unreal::Layout::outer)) continue;
            const std::string file = name_of(package);
            if (!file.starts_with('/') || file.starts_with("/Engine/Transient") || file.starts_with("/Script/") || file.starts_with("/Temp/")) continue;
            out.push_back({ref_to(o), const_cast<void*>(class_of(o)), file + "." + name_of(o)});
        }
        return at < n;
    }

    bool asset_files(const std::string& module, const std::string& kind, std::size_t& at, std::size_t count, std::vector<std::string>& paths) override {
        const auto [it, fresh] = files_.try_emplace(module + "." + kind);
        if (fresh) {
            it->second = ask_registry(module.c_str(), kind.c_str());
            return it->second.data != nullptr;
        }
        const Assets& list = it->second;
        for (const std::size_t end = std::min(list.count, at + count); at < end; ++at) {
            const Bytes asset = list.data + at * list.stride;
            const std::string package = t_.text(load<Name>(asset, list.package)), name = t_.text(load<Name>(asset, list.name));
            if (package.starts_with('/') && !name.empty()) paths.push_back(package + "." + name);
        }
        return at < list.count;
    }

    std::vector<MethodInfo> methods(const ClassInfo& cls) override {
        if (cls.handle == delegates_) return {mount_pak()};
        std::vector<MethodInfo> out;
        for (const void* f : functions(cls.handle)) out.push_back(describe_function(f));
        // What C++ classes implement is only registered with the interface.
        const std::size_t own = out.size();
        for (const void* i : interfaces(cls.handle))
            for (int depth = 0; i && i != interface_class_ && depth < 64; ++depth, i = load<const void*>(i, l_.super))
                for (const void* f : functions(i))
                    if (const std::string name = name_of(f); std::none_of(out.begin(), out.begin() + static_cast<std::ptrdiff_t>(own), [&](const MethodInfo& m) { return m.name == name; })) out.push_back(describe_function(f));
        return out;
    }

    MethodHits find_methods(const MemberSearch& search) override {
        MethodHits out;
        const auto matches = find_members(search, [this](const void* cls) { return functions(cls); }, [this](const void* f) { return name_of(f); }, out.total);
        for (const auto& m : matches) out.hits.push_back({m.cls, describe_function(m.member)});
        return out;
    }

    FieldHits find_fields(const MemberSearch& search) override {
        FieldHits out;
        const auto list = [this](const void* cls) { return is_struct(cls) ? properties(cls, false) : std::vector<const void*>{}; };
        for (const auto& m : find_members(search, list, [this](const void* p) { return field_name(p); }, out.total)) out.hits.push_back({m.cls, field_info(m.member)});
        return out;
    }

    struct Match { int rank; ClassInfo cls; const void* member; std::string name; };

    template <class List, class NameOf>
    std::vector<Match> find_members(const MemberSearch& search, List list, NameOf name, std::size_t& total) {
        std::vector<Match> matches;
        if (search.text.empty()) return matches;
        for (const ClassInfo& cls : classes()) {
            if (!search.image.empty() && search.image != cls.image) continue;
            for (const void* m : list(cls.handle)) {
                std::string text = name(m);
                if (const int rank = match_rank(text, search.text); rank >= 0) matches.push_back({rank, cls, m, std::move(text)});
            }
        }
        total = matches.size();
        std::stable_sort(matches.begin(), matches.end(), [](const Match& a, const Match& b) {
            if (a.rank != b.rank) return a.rank < b.rank;
            if (const int order = _stricmp(a.cls.name.c_str(), b.cls.name.c_str())) return order < 0;
            return _stricmp(a.name.c_str(), b.name.c_str()) < 0;
        });
        matches.resize(std::min(matches.size(), search.limit));
        return matches;
    }

    std::vector<Row> statics(const ClassInfo&) override { return {}; }

    ObjectView inspect(const ObjectPtr& object, std::size_t first) override {
        ObjectView view;
        const Ref* ref = as_ref(object);
        const Place place = resolve(ref);
        if (place.what == Place::Nothing) return view;
        view.alive = true;
        view.cls = class_info(const_cast<void*>(place.type));
        view.label = text_of(object);
        if (place.what == Place::Items) {
            const auto items = items_of(place);
            if (first >= items.size()) first = items.empty() ? 0 : (items.size() - 1) / ObjectView::kPage * ObjectView::kPage;
            view.array = true;
            view.first = first;
            view.elements = items.size();
            for (std::size_t i = first; i < std::min(items.size(), first + ObjectView::kPage); ++i) {
                FieldInfo f;
                f.offset = static_cast<std::uint32_t>(items[i]);
                view.rows.push_back(element_row(*ref, place, std::move(f)));
            }
            return view;
        }
        for (const void* p : properties(place.type)) view.rows.push_back(make_row(field_info(p), p, place.at + load<std::int32_t>(p, l_.offset), false, *ref, {p, 0}));
        view.destroyed = !ref->held && is_destroyed(ref->object);
        if (ref->steps.empty() && !view.destroyed && derives(place.type, t_.actor_class)) view.components = components(ref->object);
        if (ref->steps.empty() && !view.destroyed) view.placed = placed_as(object) != nullptr;
        return view;
    }

    Row read_field(const ObjectPtr& object, const FieldInfo& field, std::string& error) override {
        const Ref* ref = as_ref(object);
        const Place place = resolve(ref);
        if (place.what == Place::Nothing) error = gone();
        else if (place.what == Place::Items && !field.handle) {
            if (element(place, static_cast<std::int32_t>(field.offset)).at) return element_row(*ref, place, field);
            error = tr("Index out of range", "下标越界");
        } else if (place.what == Place::Struct && field.handle) {
            return make_row(field, field.handle, place.at + load<std::int32_t>(field.handle, l_.offset), false, *ref, {field.handle, 0});
        } else error = gone();
        return {};
    }

    Property read_property(const ObjectPtr&, const Property& property) override { return property; }
    std::string write_property(const ObjectPtr&, const Property&, const Argument&) override { return unsupported(); }

    std::vector<Instance> instances(const ClassInfo& cls, std::string& error) override {
        std::vector<Instance> out;
        if (!is_class(cls.handle)) {
            error = tr("Only objects can be listed; reach structs and containers through the fields that hold them", "只有对象才能直接列出；结构体和容器请从所在的字段进入");
            return out;
        }
        // The engine keeps what was destroyed for up to a minute.
        each_instance(cls.handle, [&](const void* o) { if (!is_destroyed(o)) out.push_back({ref_to(o), const_cast<void*>(class_of(o)), describe_object(o)}); });
        return out;
    }

    std::string write(const ObjectPtr& object, const FieldInfo& field, const Argument& value) override {
        const Target to = target(object, field);
        if (!to.at) return to.error;
        return change(to, [&](std::uint8_t* out) { return parse(to.property, out, to.single, value, false); });
    }

    InvokeResult invoke(const ObjectPtr& object, const MethodInfo& method, const std::vector<Argument>& args) override {
        const auto fail = [](std::string why) { return InvokeResult{false, std::move(why), nullptr, {}}; };
        Call call;
        if (std::string error = prepare(object, method, call); !error.empty()) return fail(error);
        if (args.size() != call.params.size()) return fail(tr("Wrong number of arguments", "参数数量不对"));
        for (std::size_t i = 0; i < args.size(); ++i) {
            const void* p = call.params[i];
            if (pass_of(p) == ParamInfo::Out) continue;
            if (const std::string error = parse(p, call.at(p, l_), false, args[i], true); !error.empty()) return fail(field_name(p) + tr(": ", "：") + error);
        }
        if (std::string error = run(call); !error.empty()) return fail(error);
        InvokeResult out{true, tr("Done", "已执行"), nullptr, {}};
        const Ref left = leave(call);
        const auto row = [&](const void* p) { return make_row(field_info(p), p, call.at(p, l_), false, left, {p, 0}); };
        if (call.result) {
            Row r = row(call.result);
            out.text = std::move(r.text), out.ref = std::move(r.ref);
        }
        for (const void* p : call.params)
            if (const auto pass = pass_of(p); pass == ParamInfo::Ref || pass == ParamInfo::Out) out.outs.push_back(row(p));
        return out;
    }

    std::vector<Handle> object_params(const MethodInfo& method) override {
        std::vector<Handle> out;
        for (const void* p : properties(method.handle, false))
            if (const auto flags = flags_of(p); (flags & kParam) && !(flags & kReturn))
                out.push_back(kind(p) == Kind::Object ? const_cast<void*>(load<const void*>(p, l_.data)) : nullptr);
        return out;
    }

    bool accepts(Handle cls, const ObjectPtr& object) override {
        const Ref* ref = as_ref(object);
        return cls && ref && ref->steps.empty() && !ref->held && is_alive(*ref) && derives(ref->cls, cls);
    }

    Life life_of(const ObjectPtr& object) override {
        const Ref* ref = as_ref(object);
        if (resolve(ref).what == Place::Nothing) return Life::Gone;
        if (ref->held) return Life::Plain;
        if (is_destroyed(ref->object)) return Life::Destroyed;
        return ref->steps.empty() ? Life::Unity : Life::Plain;
    }

    // ---- monitoring ----
    std::string watch(const ClassInfo& cls, const MethodInfo& method) override {
        Plan plan;
        if (std::string error = make_plan(method, plan); !error.empty()) return error;
        Monitor::Target t;
        t.key = method.handle;
        t.label = cls.name + "." + method.name;
        t.address = plan.point;
        t.signature = relay_signature();
        t.detour = unreal::relay();
        if (plan.instance)
            t.hidden = [this](const hook::Frame& f) {
                if (!filtering_) return false;
                const void* self = context_of(f);
                const auto filter = filter_.load();
                return filter && is_listed(self) && !filter->shows(self, const_cast<void*>(class_of(self)), parent);
            };
        t.enter = [this, plan](const hook::Frame& f, LogEntry& e) { describe_call(plan, f, e); };
        t.leave = [this, plan](const hook::Frame& f, LogEntry& e) { describe_return(plan, f, e); };
        if (plan.instance) t.names = "this";
        for (const auto& p : method.params) t.names += (t.names.empty() ? "" : ", ") + p.name;
        if (plan.result) t.names += t.names.empty() ? "return" : ", return";
        std::string error = monitor_.add(std::move(t));
        if (error.empty()) {
            plan.cls = cls;
            plan.method = method.name;
            plan.name = load<Name>(method.handle, unreal::Layout::name);
            std::erase_if(away_, [&](const Plan& p) { return p.method == method.name && p.cls.full_name() == cls.full_name(); });
            plans_[method.handle] = std::move(plan);
        }
        return error;
    }
    void unwatch(Handle method) override {
        monitor_.remove(method);
        plans_.erase(method);
        std::erase_if(away_, [method](const Plan& p) { return p.function == method; });
    }
    std::string set_condition(Handle method, const std::string& text) override {
        const auto plan = plans_.find(method);
        if (plan == plans_.end()) return tr("This method is not monitored", "这个方法没有在监听");
        std::shared_ptr<const Condition> condition;
        if (text.find_first_not_of(" \t\r\n") != text.npos) {
            std::string error;
            condition = Condition::parse(text, [&](const std::string& path, Condition::Variable& out, std::string& why) { return resolve_name(plan->second, path, out, why); }, error);
            if (!condition) return error;
        }
        monitor_.set_condition(method, std::move(condition));
        plan->second.condition = text;
        return {};
    }
    // Lets go of monitored functions that were unloaded, and takes them up again when their class is back.
    void follow_watches() {
        std::vector<Handle> gone;
        for (const auto& [handle, plan] : plans_)
            if (!is_function(handle) || load<Name>(handle, unreal::Layout::name) != plan.name || load<const void*>(handle, unreal::Layout::outer) != plan.owner) gone.push_back(handle);
        std::map<std::string, int> lost, back;  // by class
        for (const Handle handle : gone) {
            const Plan plan = plans_[handle];
            unwatch(handle);
            ++lost[plan.cls.name];
            away_.push_back(plan);
        }
        for (const auto& [name, count] : lost)
            write_log(LogKind::Warning, LogSource::Game, name + tr(" was unloaded by the game; monitoring goes on when it is back. Functions: ", " 已被游戏卸载，重新加载后会自动继续监听。函数数量：") + std::to_string(count));
        if (away_.empty()) return;
        const std::vector<Plan> waiting = away_;
        for (const auto& [cls, k] : known_)
            for (const Plan& plan : waiting) {
                if (k.info.name != plan.cls.name || k.info.name_space != plan.cls.name_space) continue;
                for (const auto& m : methods(k.info))
                    if (m.name == plan.method && watch(k.info, m).empty()) {
                        ++back[plan.cls.name];
                        if (!plan.condition.empty()) set_condition(m.handle, plan.condition);
                    }
            }
        for (const auto& [name, count] : back)
            write_log(LogKind::Info, LogSource::Game, name + tr(" is loaded again and monitored. Functions: ", " 已重新加载，继续监听。函数数量：") + std::to_string(count));
    }
    // Released games contain nothing of the engine's own log. What is left is what Blueprints print, and their errors.
    std::string capture_game_log() override {
        int printing = 0;
        std::string error = unsupported();
        const ClassInfo library = find_class("Engine.KismetSystemLibrary");
        const auto add = [&](Monitor::Target t) {
            t.internal = true;
            const std::string problem = monitor_.add(std::move(t));
            if (!problem.empty()) error = problem;
            return problem.empty();
        };
        if (l_.message) add(message_target());
        for (const auto& m : library.handle ? methods(library) : std::vector<MethodInfo>{}) {
            const bool warning = m.name == "PrintWarning";
            if (m.name != "PrintString" && m.name != "PrintText" && m.name != "LogString" && m.name != "LogText" && !warning) continue;
            Plan plan;
            if (std::string problem = make_plan(m, plan); !problem.empty()) {
                error = problem;
                continue;
            }
            std::size_t text = 0;
            while (text < plan.params.size() && kind(plan.params[text]) != Kind::Str && kind(plan.params[text]) != Kind::Text) ++text;
            if (text == plan.params.size()) continue;
            Monitor::Target t;
            t.key = plan.point.target;  // not the function, which the user may monitor as well
            t.address = plan.point;
            t.signature = relay_signature();
            t.detour = unreal::relay();
            t.enter = [this, plan, text, warning](const hook::Frame& f, LogEntry& e) {
                e.kind = warning ? LogKind::Warning : LogKind::Info;
                const auto from = arguments(plan, f, text + 1);
                e.text = text < from.size() && from[text].at ? format(plan.params[text], from[text].at, false) : "…";
                e.stack = callers(plan, f);
                e.caller = e.stack->front();
            };
            printing += add(std::move(t));
        }
        const bool exceptions = l_.exception && add(exception_target());
        if (printing && !exceptions) write_log(LogKind::Warning, LogSource::Game, tr("Errors of Blueprints cannot be shown in this game", "这个游戏里无法显示蓝图的运行错误"));
        return printing || exceptions ? "" : error;
    }
    void set_filter(const InstanceFilter& filter) override {
        filter_ = std::make_shared<const InstanceFilter>(filter);
        filtering_ = !filter.empty();
    }
    InstanceFilter::Parent parent_of() const override { return parent; }
    std::vector<WatchInfo> watches() override { return monitor_.list(); }
    void take_log(std::vector<LogEntry>& out) override { monitor_.take(out); }
    void set_log_sink(std::function<void(const LogEntry&)> sink) override { monitor_.set_sink(std::move(sink)); }
    void write_log(LogKind kind, LogSource source, std::string text) override {
        LogEntry entry;
        entry.kind = kind;
        entry.source = source;
        entry.text = std::move(text);
        monitor_.write(std::move(entry));
    }
    bool stop_watching() override {
        monitor_.stop();
        return hub_.stop();
    }

    // ---- scripting ----
    // "Engine.Actor", or just "Actor".
    ClassInfo find_class(const std::string& full_name) override {
        ClassInfo out;
        const std::string last = full_name.substr(full_name.find_last_of('.') + 1);
        each_object([&](const void* o) {
            if (out.handle || name_of(o) != last || !is_class(o)) return;
            ClassInfo info = describe(o);
            if (last == full_name || info.full_name() == full_name) out = std::move(info);
        });
        if (!out.handle && (full_name == "Core.CoreDelegates" || full_name == "CoreDelegates")) out = class_info(delegates_);
        return out;
    }

    // Structs and containers have "classes" as well: their UStruct or the property that holds them.
    ClassInfo class_info(Handle cls) override {
        if (!cls) return {};
        if (cls == delegates_) return {delegates_, "Core", "CoreDelegates", "Core", {}};
        if (!is_property(cls)) return describe(cls);
        ClassInfo out;
        out.handle = cls;
        out.name = type_name(cls);
        return out;
    }

    std::uint64_t class_stamp(Handle cls) override {
        if (!cls || cls == delegates_ || is_property(cls) || !is_struct(cls)) return 0;
        const auto name = load<Name>(cls, unreal::Layout::name);
        std::uint64_t out = 1469598103934665603u;
        for (const std::uint64_t part : {static_cast<std::uint64_t>(load<std::int32_t>(cls, unreal::Layout::index)), static_cast<std::uint64_t>(name.index), static_cast<std::uint64_t>(name.number),
                                         static_cast<std::uint64_t>(load<std::uintptr_t>(cls, l_.super)), static_cast<std::uint64_t>(load<std::uintptr_t>(cls, l_.children)), static_cast<std::uint64_t>(load<std::uintptr_t>(cls, l_.properties))})
            out = (out ^ part) * 1099511628211u;
        return out;
    }

    std::vector<FieldInfo> fields(const ClassInfo& cls) override {
        std::vector<FieldInfo> out;
        if (is_struct(cls.handle))
            for (const void* p : properties(cls.handle, false)) out.push_back(field_info(p));
        return out;
    }

    CallResult get(const ObjectPtr& object, const FieldInfo& field) override {
        const Ref* ref = as_ref(object);
        const Place place = resolve(ref);
        if (place.what != Place::Struct) return {gone(), {}, {}};
        return {{}, read_value(field.handle, place.at + load<std::int32_t>(field.handle, l_.offset), false, *ref, {field.handle, 0}), {}};
    }
    std::string set(const ObjectPtr& object, const FieldInfo& field, const Value& value) override { return assign(target(object, field), value); }

    static std::string wrong_count(const MethodInfo& method) {
        std::string error = tr("Wrong number of arguments", "参数数量不对");
        if (method.given() != method.params.size()) error += tr("; out parameters are not passed, they are returned", "；out 参数不用传，会作为返回值给出");
        return error;
    }

    int fit(const MethodInfo& method, const std::vector<Value>& args, std::string& error) override {
        if (args.size() != method.given()) {
            error = wrong_count(method);
            return 0;
        }
        if (method.handle == mounting_) {
            const bool ok = args[0].kind == Value::Kind::Text && (args[1].kind == Value::Kind::Int || args[1].kind == Value::Kind::Uint || args[1].kind == Value::Kind::Real);
            if (!ok) error = tr("needs the path of a file and a number", "需要文件路径和一个数字");
            return ok;
        }
        Memory scratch(size_of_frame(method.handle));
        int total = 1;
        std::size_t next = 0;
        for (const void* p : params_of(method.handle)) {
            if (pass_of(p) == ParamInfo::Out) continue;
            std::string why;
            const Value& given = args[next++];
            const int score = is_new_array(p, given) ? fit_list(p, given, why)
                                                                       : convert(p, scratch.data() + load<std::int32_t>(p, l_.offset), false, given, true, true, why);
            if (!score) {
                error = field_name(p) + ": " + why;
                return 0;
            }
            total += score;
        }
        return total;
    }

    CallResult call(const ObjectPtr& object, const MethodInfo& method, const std::vector<Value>& args) override {
        if (method.handle == mounting_) return mount(args);
        Call call;
        if (std::string error = prepare(object, method, call); !error.empty()) return {error, {}, {}};
        if (args.size() != method.given()) return {wrong_count(method), {}, {}};
        std::size_t next = 0;
        for (const void* p : call.params) {
            if (pass_of(p) == ParamInfo::Out) continue;
            std::string why;
            const Value& given = args[next++];
            if (is_new_array(p, given) ? !lend_list(p, call, given, why) : !convert(p, call.at(p, l_), false, given, true, false, why)) return {field_name(p) + ": " + why, {}, {}};
        }
        if (std::string error = run(call); !error.empty()) return {error, {}, {}};
        const Ref left = leave(call);
        CallResult out;
        const auto value = [&](const void* p) { return read_value(p, call.at(p, l_), false, left, {p, 0}); };
        if (call.result) out.value = value(call.result);
        for (const void* p : call.params)
            if (const auto pass = pass_of(p); pass == ParamInfo::Ref || pass == ParamInfo::Out) out.outs.push_back(value(p));
        return out;
    }
    CallResult allocate(const ClassInfo&) override { return {unsupported(), {}, {}}; }
    CallResult type_object(const ClassInfo& cls) override {
        if (!is_struct(cls.handle)) return {unsupported(), {}, {}};
        return {{}, object_value(cls.handle), {}};  // classes are objects themselves
    }
    CallResult objects(const ClassInfo& cls, std::vector<Value>& out) override {
        if (!is_class(cls.handle)) return {unsupported(), {}, {}};
        each_instance(cls.handle, [&](const void* o) { if (!is_destroyed(o)) out.push_back(object_value(o)); });
        return {};
    }
    Handle class_of(const ObjectPtr& object) override { return const_cast<void*>(resolve(as_ref(object)).type); }
    CallResult make_array(const ClassInfo&, std::size_t) override { return {unsupported(), {}, {}}; }
    std::string fill_array(const ObjectPtr&, const void*, std::size_t) override { return unsupported(); }
    std::string read_array(const ObjectPtr& array, std::string& out) override {
        out.clear();
        const Place place = resolve(as_ref(array));
        if (place.what != Place::Items) return gone();
        if (place.fixed || kind(place.type) != Kind::Array) return unsupported();
        const void* inner = item_type(place.type);
        const auto only_numbers = [this](const auto& self, const void* p) -> bool {
            switch (kind(p)) {
                case Kind::Struct: {
                    const auto members = properties(detail(p));
                    return !members.empty() && std::all_of(members.begin(), members.end(), [&](const void* m) { return self(self, m); });
                }
                case Kind::I8: case Kind::I16: case Kind::I32: case Kind::I64: case Kind::U8: case Kind::U16: case Kind::U32: case Kind::U64: case Kind::F32: case Kind::F64: return true;
                default: return false;
            }
        };
        if (!only_numbers(only_numbers, inner)) return unsupported();
        const Bytes data = load<Bytes>(place.at);
        const std::size_t bytes = static_cast<std::size_t>(sane(load<std::int32_t>(place.at, P))) * static_cast<std::size_t>(size_of(inner));
        if (bytes > Value::kMostBytes) return tr("too large", "太大");
        out.resize(bytes);
        if (bytes && (!data || !unreal::copy(data, out.data(), bytes))) return out.clear(), gone();
        return {};
    }
    bool call_engine(const char*, const ObjectPtr&, bool, void*) override { return false; }

    // Sets and maps cannot be indexed by position.
    bool is_array(Handle cls) override {
        if (!cls || !is_property(cls)) return false;
        const Kind k = kind(cls);
        return k != Kind::Set && k != Kind::Map;
    }
    std::size_t array_length(const ObjectPtr& array) override {
        const Place place = resolve(as_ref(array));
        return place.what == Place::Items ? items_of(place).size() : 0;
    }
    CallResult get_element(const ObjectPtr& array, std::size_t index) override {
        const Ref* ref = as_ref(array);
        const Place place = resolve(ref);
        if (place.what != Place::Items) return {gone(), {}, {}};
        const auto i = static_cast<std::int32_t>(std::min<std::size_t>(index, INT32_MAX));
        const Element e = element(place, i);
        if (!e.at) return {tr("Index out of range", "下标越界"), {}, {}};
        return {{}, read_value(e.property, e.at, e.single, *ref, {nullptr, i}), {}};
    }
    std::string set_element(const ObjectPtr& array, std::size_t index, const Value& value) override {
        FieldInfo item;
        item.offset = static_cast<std::uint32_t>(std::min<std::size_t>(index, INT32_MAX));
        return assign(target(array, item), value);
    }

    std::string text_of(const ObjectPtr& object) override {
        const Ref* ref = as_ref(object);
        const Place place = resolve(ref);
        if (place.what == Place::Nothing) return "null";
        if (ref->steps.empty()) return describe_object(ref->object);
        std::string path = ref->held ? name_of(ref->cls) + "()" : path_of(ref->object);
        for (const Step& s : ref->steps) path += s.property ? "." + field_name(s.property) : "[" + number(s.index) + "]";
        return path + " : " + (place.what == Place::Items ? items_text(place) : name_of(place.type));
    }

    std::string observe(const ClassInfo&, const MethodInfo& method, std::shared_ptr<CallObserver> observer) override {
        auto listener = std::make_shared<Observed>();
        if (std::string error = make_plan(method, listener->plan); !error.empty()) return error;
        listener->runtime = this;
        listener->observer = std::move(observer);
        if (std::string error = hub_.attach(listener->plan.point, relay_signature(), listener, unreal::relay()); !error.empty()) return error;
        std::lock_guard lock(observed_mutex_);
        listener->end = hear_end(listener.get());
        observed_.push_back(std::move(listener));
        return {};
    }
    void unobserve(const CallObserver* observer) override {
        std::lock_guard lock(observed_mutex_);
        std::erase_if(observed_, [&](const auto& o) {
            if (o->observer.get() != observer) return false;
            detach(*o);
            return true;
        });
        for (auto i = heard_.begin(); i != heard_.end();) {
            if ((*i)->observer.get() != observer) {
                ++i;
                continue;
            }
            hub_.detach(i->get());
            unheard_.push_back(std::move(*i));
            i = heard_.erase(i);
        }
    }

    // Functions of Blueprints end when the game unloads their class. A script has to hook the new class itself, as the objects
    // it knew are gone as well. The first virtual function of every UObject is its destructor, which the garbage collector calls.
    std::shared_ptr<End> hear_end(const Observed* of) {
        if (P != 8 || of->plan.native) return nullptr;  // on x86 it takes its arguments in another way
        auto end = std::make_shared<End>();
        end->runtime = this;
        end->of = of;
        hook::Point point = load<void* const*>(of->plan.function)[0];
        point.key_of = [](const hook::Frame& f) { return *static_cast<const void* const*>(f.argument(0)); };
        point.key = of->plan.function;
        const hook::Signature destructor{{{}, {}}, true, {}};  // this and flags, returns this
        return hub_.attach(point, destructor, end).empty() ? end : nullptr;
    }
    void detach(const Observed& o) {
        hub_.detach(&o);
        if (o.end) hub_.detach(o.end.get());
    }
    void ended(const Observed* of) {  // on any thread
        std::shared_ptr<Observed> gone;
        {
            const std::lock_guard lock(observed_mutex_);
            const auto it = std::find_if(observed_.begin(), observed_.end(), [&](const auto& o) { return o.get() == of; });
            if (it == observed_.end()) return;
            gone = *it;
            observed_.erase(it);
            detach(*gone);
        }
        gone->observer->lost();
    }

    // An event keeps a list of objects and names of their functions. Ours is a function of UObject that is empty, on an object
    // that is there for as long as the game runs and does nothing else. So an entry that stays behind does no harm. Which
    // object it is tells the listeners apart.
    std::string listen(const ObjectPtr& object, const FieldInfo& field, std::shared_ptr<CallObserver> observer) override {
        collect();
        const Ref* ref = as_ref(object);
        const void* p = field.handle;
        if (!ref || !ref->steps.empty() || ref->held || !is_alive(*ref) || is_destroyed(ref->object)) return tr("A live instance is required", "需要一个存活的实例");
        if (kind(p) != Kind::Multicast && kind(p) != Kind::Sparse) return field.name + tr(" is not an event that can have listeners", " 不是可以添加监听的事件");
        const void* signature = detail(p);
        if (!is_function(signature)) return tr("The arguments of this event are not known", "无法得知这个事件的参数");
        if (std::string error = find_ears(); !error.empty()) return error;
        auto listener = std::make_shared<Heard>();
        {
            const std::lock_guard lock(observed_mutex_);
            const auto used = [&](const void* o) {
                const auto is_it = [&](const auto& h) { return h->ear == o; };
                return std::any_of(heard_.begin(), heard_.end(), is_it) || std::any_of(unheard_.begin(), unheard_.end(), is_it);
            };
            const auto unused = [&] { return std::find_if(ears_.begin(), ears_.end(), [&](const void* o) { return !used(o); }); };
            auto free = unused();
            if (free == ears_.end()) {  // those of objects that are gone, and their lists with them
                std::erase_if(heard_, [&](const auto& h) {
                    if (is_alive(h->object) && !is_destroyed(h->object.object)) return false;
                    hub_.detach(h.get());
                    return true;
                });
                free = unused();
            }
            if (free == ears_.end()) return tr("There are too many listeners", "监听太多了");
            listener->ear = *free;
            heard_.push_back(listener);
        }
        listener->runtime = this;
        listener->observer = observer;
        listener->object = *ref;
        listener->property = p;
        listener->plan.function = signature;
        listener->plan.params = params_of(signature);
        listener->plan.event = true;
        hook::Point point = load<void* const*>(listener->ear)[l_.process_event];
        point.key_of = event_of;
        point.key = nothing_;
        std::string error = hub_.attach(point, relay_signature(), listener, unreal::relay());
        if (error.empty()) error = change_event(*listener, true);
        if (!error.empty()) unobserve(observer.get());
        return error;
    }
    void collect() override {
        std::vector<std::shared_ptr<Heard>> gone;
        {
            const std::lock_guard lock(observed_mutex_);
            if (unheard_.empty()) return;
            gone = unheard_;  // they stay there until they are removed, so that nobody takes their ears
        }
        for (const auto& h : gone)
            if (is_alive(h->object) && !is_destroyed(h->object.object)) change_event(*h, false);
        const std::lock_guard lock(observed_mutex_);
        std::erase_if(unheard_, [&](const auto& h) { return std::find(gone.begin(), gone.end(), h) != gone.end(); });
    }

    // ---- the hierarchy ----
    bool placed(std::size_t& at, std::size_t count, std::vector<Placed>& out) override {
        const std::size_t n = t_.object_count();
        for (const std::size_t end = std::min(n, at + count); at < end; ++at) {
            const void* o = t_.object(at);
            if (!is_placed(o)) continue;
            Placed a;
            a.object = ref_to(o);
            a.parent = attached_to(o);
            a.name = name_of(o);
            a.level = load<const void*>(o, unreal::Layout::outer);
            const void* world = load<const void*>(a.level, unreal::Layout::outer);
            a.level_name = name_of(world);
            a.main_level = owning_world_ && object_at(owning_world_, member_at(a.level, owning_world_)) == world;
            a.hidden = bool_at(hidden_, member_at(o, hidden_));
            out.push_back(std::move(a));
        }
        return at < n;
    }
    ObjectPtr placed_as(const ObjectPtr& object) override {
        const Ref* ref = as_ref(object);
        if (!ref || ref->held || !is_alive(*ref)) return nullptr;
        const void* actor = actor_of(ref->object);
        return actor && is_placed(actor) ? ref_to(actor) : nullptr;
    }
    ObjectPtr placed_under(const ObjectPtr& actor) override {
        const Ref* ref = as_ref(actor);
        if (!ref || ref->held || !is_alive(*ref) || !is_placed(ref->object)) return nullptr;
        const void* parent = attached_to(ref->object);
        return parent && is_placed(parent) ? ref_to(parent) : nullptr;
    }

private:
    static const Ref* as_ref(const ObjectPtr& object) { return static_cast<const Ref*>(object.get()); }

    // ---- objects ----
    const void* class_of(const void* object) const { return load<const void*>(object, unreal::Layout::cls); }
    std::string name_of(const void* object) const { return t_.text(load<Name>(object, unreal::Layout::name)); }

    bool derives(const void* cls, const void* base) const {
        for (int depth = 0; cls && depth < 64; ++depth, cls = load<const void*>(cls, l_.super))
            if (cls == base) return true;
        return false;
    }
    // UClass::Interfaces is an array of {class, offset, flag}. Its place is where many classes have one that holds only interfaces.
    static constexpr std::size_t kInterfaceStride = P == 8 ? 16 : 12;
    std::vector<const void*> interfaces_at(const std::uint8_t* array) const {
        std::vector<const void*> out;
        const auto data = load<const void*>(array);
        const auto count = load<std::int32_t>(array, P), most = load<std::int32_t>(array, P + 4);
        if (!data || count <= 0 || count > 64 || most < count || most > 1024) return out;
        for (std::int32_t i = 0; i < count; ++i) {
            const void* c = load<const void*>(data, static_cast<std::size_t>(i) * kInterfaceStride);
            if (!is_listed(c) || !derives(c, interface_class_)) return {};
            out.push_back(c);
        }
        return out;
    }
    std::vector<const void*> interfaces(const void* cls) const { return interfaces_ ? interfaces_at(static_cast<Bytes>(cls) + interfaces_) : std::vector<const void*>{}; }
    void find_interfaces() {
        const auto size = load<std::int32_t>(t_.class_class, l_.struct_size);
        if (!interface_class_ || size <= 0 || size > 4096) return;
        std::map<std::size_t, int> found;
        std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
        each_object([&](const void* o) {
            if (class_of(o) != t_.class_class || !unreal::copy(o, bytes.data(), bytes.size())) return;  // C++ classes are enough
            for (std::size_t at = unreal::Layout::object_size; at + P + 8 <= bytes.size(); at += P)
                if (!interfaces_at(bytes.data() + at).empty()) ++found[at];
        });
        int best = 2;  // fewer would be chance
        for (const auto& [at, times] : found)
            if (times > best) best = times, interfaces_ = at;
    }
    bool implements(const void* cls, const void* wanted) const {
        for (int depth = 0; cls && depth < 64; ++depth, cls = load<const void*>(cls, l_.super))
            for (const void* i : interfaces(cls))
                if (derives(i, wanted)) return true;
        return false;
    }
    bool is_class(const void* o) const { return o && !is_property(o) && derives(class_of(o), t_.class_class); }
    bool is_struct(const void* o) const { return o && !is_property(o) && derives(class_of(o), t_.struct_class); }

    // Of a class, struct or property.
    bool is_property(const void* o) const { return l_.fields ? !is_listed(o) : derives(class_of(o), t_.property_class); }
    std::string field_name(const void* property) const { return t_.text(load<Name>(property, l_.field_name)); }
    const void* field_class(const void* property) const { return load<const void*>(property, l_.field_class); }
    std::string field_class_name(const void* property) const { return t_.text(load<Name>(field_class(property), l_.fields ? 0 : unreal::Layout::name)); }

    // Some games leave the version out, but the layout tells roughly.
    std::string version() const { return !unreal::engine_version().empty() ? unreal::engine_version() : l_.large ? "5" : l_.fields ? "4.25+" : "4"; }

    template <class F> void each_object(F&& visit) const {
        for (std::size_t i = 0, n = t_.object_count(); i < n; ++i)
            if (const void* o = t_.object(i); o && !(load<std::uint32_t>(o, unreal::Layout::flags) & (kDefaultObject | kArchetype))) visit(o);
    }

    // Leaves out default objects and the templates that Blueprints make their components from.
    template <class F> void each_instance(const void* cls, F&& visit) const {
        std::unordered_map<const void*, bool> fits;
        each_object([&](const void* o) {
            const void* c = class_of(o);
            const auto [it, fresh] = fits.try_emplace(c);
            if (fresh) it->second = derives(c, cls);
            if (it->second) visit(o);
        });
    }

    // FCoreDelegates::MountPak is not among what Unreal describes, but the only way to have it read another pak. It takes the
    // place of a static function of a class. These are only told apart by their addresses.
    MethodInfo mount_pak() const {
        MethodInfo m;
        m.handle = mounting_, m.has_code = true, m.is_static = true, m.name = "MountPak", m.return_type = "bool";
        m.params = {{"InPakFilePath", "FString"}, {"InOrder", "int32"}};
        return m;
    }
    // The engine ends the game over some broken files.
    static std::string look_at_pak(const std::filesystem::path& file) {
        std::ifstream in(file, std::ios::binary | std::ios::ate);
        if (!in) return tr("cannot open the file", "打不开文件");
        const std::int64_t size = in.tellg();
        char end[256] = {};
        const auto n = static_cast<std::size_t>(std::min<std::int64_t>(size, sizeof(end)));
        in.seekg(size - static_cast<std::int64_t>(n));
        in.read(end, static_cast<std::streamsize>(n));
        for (std::size_t at = n < 44 ? 0 : n - 44 + 1; at-- > 0;) {
            if (load<std::uint32_t>(end + at) != 0x5A6F12E1) continue;
            const auto from = load<std::int64_t>(end + at, 8), bytes = load<std::int64_t>(end + at, 16);
            if (from >= 0 && bytes > 0 && from <= size && bytes <= size - from) return {};
        }
        return tr("not a pak, or not all of it", "不是 pak 文件，或文件不完整");
    }
    CallResult mount(const std::vector<Value>& args) {
        if (args.size() != 2) return {wrong_count(mount_pak()), {}, {}};
        std::error_code failed;
        const auto file = std::filesystem::absolute(std::filesystem::path(reinterpret_cast<const char8_t*>(args[0].text.c_str())), failed);
        if (std::string error = look_at_pak(file); !error.empty()) return {error, {}, {}};
        std::wstring path = file.lexically_normal().wstring(), known = path;
        for (wchar_t& c : known) c = static_cast<wchar_t>(std::towlower(c));
        if (mounted_.contains(known)) return {{}, Value::of(true), {}};  // twice would only take memory
        if (!mount_.function) mount_ = unreal::find_pak_mount();
        if (!mount_.function) return {tr("cannot find the function in this game", "在这个游戏里找不到这个函数"), {}, {}};
        struct { const wchar_t* data; std::int32_t count, most; } string{path.c_str(), static_cast<std::int32_t>(path.size() + 1), static_cast<std::int32_t>(path.size() + 1)};
        const Value& order = args[1];
        const auto rank = static_cast<std::int32_t>(order.kind == Value::Kind::Real ? order.real : order.kind == Value::Kind::Uint ? static_cast<double>(order.natural) : static_cast<double>(order.integer));
        // Newer versions return the pak, older ones a bool and take one more argument, which may be null.
        const auto result = reinterpret_cast<std::uintptr_t (*)(void*, const void*, std::int32_t, void*)>(mount_.function)(mount_.object, &string, rank, nullptr);
        const bool ok = l_.fields ? result != 0 : (result & 0xFF) != 0;
        if (ok) mounted_.insert(std::move(known));
        return {{}, Value::of(ok), {}};
    }

    bool is_listed(const void* o) const {
        const auto i = load<std::int32_t>(o, unreal::Layout::index);
        return o && i >= 0 && t_.object(static_cast<std::size_t>(i)) == o;
    }
    // Another object may have taken its place in memory.
    bool is_alive(const Ref& r) const {
        return r.held || is_listed(r.object) && class_of(r.object) == r.cls && load<Name>(r.object, unreal::Layout::name) == r.name && load<std::int32_t>(r.object, unreal::Layout::index) == r.index &&
                             (!r.serial || t_.serial(static_cast<std::size_t>(r.index)) == r.serial);
    }
    bool is_destroyed(const void* o) const { return t_.item_flags(static_cast<std::size_t>(load<std::int32_t>(o, unreal::Layout::index))) & (l_.large ? kPendingKill | kGarbage : kPendingKill); }

    std::shared_ptr<Ref> ref_to(const void* object) const {
        auto out = std::make_shared<Ref>();
        out->object = out->id = object;
        out->cls = class_of(object);
        out->name = load<Name>(object, unreal::Layout::name);
        out->index = load<std::int32_t>(object, unreal::Layout::index);
        out->serial = t_.serial(static_cast<std::size_t>(out->index));
        return out;
    }

    ObjectPtr part_of(const Ref& whole, Step step) {
        auto out = std::make_shared<Ref>(whole);
        out->steps.push_back(step);
        const std::lock_guard lock(caches_);
        // The address of the entry tells parts apart.
        out->id = &*parts_.emplace(out->object, out->steps).first;
        return out;
    }

    Value object_value(const void* o) const {
        Value v;
        v.kind = Value::Kind::Object;
        v.object = ref_to(o);
        v.cls = const_cast<void*>(class_of(o));
        return v;
    }

    Bytes member_at(const void* object, const void* property) const { return static_cast<Bytes>(object) + load<std::int32_t>(property, l_.offset); }

    // An actor that exists and is in a level.
    bool is_placed(const void* o) const {
        if (!o || !level_class_ || (load<std::uint32_t>(o, unreal::Layout::flags) & (kDefaultObject | kArchetype))) return false;
        const void* level = load<const void*>(o, unreal::Layout::outer);
        return level && class_of(level) == level_class_ && derives(class_of(o), t_.actor_class) && !is_destroyed(o);
    }
    const void* actor_of(const void* object) const {
        for (int depth = 0; object && depth < 16; ++depth, object = load<const void*>(object, unreal::Layout::outer))
            if (derives(class_of(object), t_.actor_class)) return object;
        return nullptr;
    }
    // Actors are attached by the component at their root to a component of the other one.
    const void* attached_to(const void* actor) const {
        const void* root = object_at(root_, member_at(actor, root_));
        const void* parent = root ? object_at(attached_, member_at(root, attached_)) : nullptr;
        const void* owner = parent ? actor_of(parent) : nullptr;
        return owner == actor ? nullptr : owner;
    }

    // "Player_C_0.Mesh": the owners up to the level or package.
    std::string path_of(const void* object) const {
        std::string out = name_of(object);
        for (int depth = 0; depth < 16; ++depth) {
            object = load<const void*>(object, unreal::Layout::outer);
            if (!object) break;
            const std::string kind = name_of(class_of(object));
            if (kind == "Level" || kind == "Package") break;
            out = name_of(object) + "." + out;
        }
        return out;
    }

    std::string describe_object(const void* o) const { return path_of(o) + " : " + describe(class_of(o)).full_name(); }

    // Native classes are grouped by module, Blueprints by folder: "Engine.Actor", "Game/Player.Player_C".
    ClassInfo describe(const void* cls) const {
        ClassInfo out;
        out.handle = const_cast<void*>(cls);
        out.name = name_of(cls);
        const void* package = cls;
        for (int depth = 0; depth < 16; ++depth)
            if (const void* outer = load<const void*>(package, unreal::Layout::outer)) package = outer;
            else break;
        ClassInfo place = in_package(package == cls ? "" : name_of(package), std::move(out.name));
        place.handle = out.handle;
        return place;
    }
    static ClassInfo in_package(std::string path, std::string name) {
        ClassInfo out;
        out.name = std::move(name);
        if (path.starts_with("/Script/")) {
            out.name_space = out.image = path.substr(8);
        } else if (path.starts_with('/')) {
            path.erase(0, 1);
            out.image = path.substr(0, path.find('/'));
            const auto folder = path.find_last_of('/');
            out.name_space = path.substr(0, folder);
        } else {
            out.name_space = out.image = path;
        }
        return out;
    }

    struct Assets {
        Bytes data{};
        std::size_t count{}, stride{}, package{}, name{};
    };
    // The assets of one kind. The array that the engine fills is never freed, so it can be read later.
    Assets ask_registry(const char* module, const char* kind_name) {
        const auto method = [this](const void* cls, const char* name) {
            for (MethodInfo& m : cls ? methods(describe(cls)) : std::vector<MethodInfo>{})
                if (m.name == name) return std::move(m);
            return MethodInfo{};
        };
        if (const Ref* known = as_ref(registry_); !known || !is_alive(*known)) {
            const MethodInfo get = method(find_class("AssetRegistry.AssetRegistryHelpers").handle, "GetAssetRegistry");
            if (get.handle) registry_ = call({}, get, {}).value.object;
        }
        const Ref* registry = as_ref(registry_);
        const MethodInfo find = method(registry ? registry->cls : nullptr, "GetAssetsByClass");
        Call call;
        if (!find.handle || !prepare(registry_, find, call).empty()) return {};
        const void* list = nullptr;
        for (const void* p : call.params) {
            std::string why;
            Value given = Value::of(true);  // also kinds that derive from it
            if (kind(p) == Kind::Array && pass_of(p) == ParamInfo::Out) {
                list = p;
                continue;
            }
            if (kind(p) == Kind::Name) given = Value::of(std::string(kind_name));
            if (kind(p) == Kind::Struct) {  // since Unreal 5.1
                given = {};
                given.kind = Value::Kind::Struct;
                given.fields = {{"PackageName", Value::of(std::string(module))}, {"AssetName", Value::of(std::string(kind_name))}};
            }
            if (!convert(p, call.at(p, l_), false, given, true, false, why)) return {};
        }
        if (!list || kind(item_type(list)) != Kind::Struct || !run(call).empty()) return {};
        const auto offset = [&](const char* name) {
            for (const void* m : properties(detail(item_type(list))))
                if (field_name(m) == name && this->kind(m) == Kind::Name) return load<std::int32_t>(m, l_.offset);
            return -1;
        };
        const std::int32_t package = offset("PackageName"), name = offset("AssetName");
        const Bytes at = call.at(list, l_), data = load<Bytes>(at);
        if (package < 0 || name < 0 || !data) return {};
        return {data, static_cast<std::size_t>(sane(load<std::int32_t>(at, P))), static_cast<std::size_t>(size_of(item_type(list))), static_cast<std::size_t>(package), static_cast<std::size_t>(name)};
    }

    std::vector<Component> components(const void* actor) const {
        std::vector<const void*> found;
        {  // Finding them takes a look at all objects, of which a level has more than 100000. New ones may appear a second late.
            const std::lock_guard lock(owned_mutex_);
            if (const ULONGLONG now = GetTickCount64(); !owned_until_ || now >= owned_until_) {
                owned_.clear();
                each_instance(t_.component_class, [&](const void* o) { owned_[load<const void*>(o, unreal::Layout::outer)].push_back(o); });
                owned_until_ = GetTickCount64() + 1000;
            }
            if (const auto it = owned_.find(actor); it != owned_.end()) found = it->second;
        }
        std::vector<Component> out;
        for (const void* o : found)
            if (is_listed(o) && load<const void*>(o, unreal::Layout::outer) == actor && derives(class_of(o), t_.component_class))
                out.push_back({describe(class_of(o)).full_name(), ref_to(o), name_of(o)});
        return out;
    }

    // ---- types ----
    template <class F> static void each_member(const void* f, std::size_t next, F&& visit) {
        for (int n = 0; f && n < 10000; ++n, f = load<const void*>(f, next)) visit(f);
    }

    std::vector<const void*> properties(const void* structure, bool inherited = true) const {
        std::vector<const void*> out;
        for (int depth = 0; structure && depth < 64; ++depth, structure = inherited ? load<const void*>(structure, l_.super) : nullptr)
            each_member(load<const void*>(structure, l_.properties), l_.field_next, [&](const void* f) {
                if (l_.fields || derives(class_of(f), t_.property_class)) out.push_back(f);
            });
        return out;
    }

    std::vector<const void*> functions(const void* cls) const {
        std::vector<const void*> out;
        if (is_class(cls))
            each_member(load<const void*>(cls, l_.children), l_.next, [&](const void* f) {
                if (class_of(f) == t_.function_class) out.push_back(f);  // not the signatures of delegates
            });
        return out;
    }

    std::uint64_t flags_of(const void* property) const { return load<std::uint64_t>(property, l_.property_flags); }

    Kind kind(const void* property) const {
        const void* cls = field_class(property);
        {
            const std::shared_lock lock(kinds_mutex_);
            if (const auto it = kinds_.find(cls); it != kinds_.end()) return it->second;
        }
        const std::string name = field_class_name(property);
        const std::unique_lock lock(kinds_mutex_);
        const auto [it, fresh] = kinds_.try_emplace(cls);
        if (fresh) {
            static const std::unordered_map<std::string_view, Kind> known{
                {"BoolProperty", Kind::Bool}, {"Int8Property", Kind::I8}, {"Int16Property", Kind::I16}, {"IntProperty", Kind::I32}, {"Int64Property", Kind::I64},
                {"ByteProperty", Kind::U8}, {"UInt16Property", Kind::U16}, {"UInt32Property", Kind::U32}, {"UInt64Property", Kind::U64}, {"FloatProperty", Kind::F32},
                {"DoubleProperty", Kind::F64}, {"NameProperty", Kind::Name}, {"StrProperty", Kind::Str}, {"TextProperty", Kind::Text}, {"ObjectProperty", Kind::Object},
                {"ClassProperty", Kind::Class}, {"WeakObjectProperty", Kind::Weak}, {"LazyObjectProperty", Kind::Lazy}, {"AssetObjectProperty", Kind::Asset},
                {"AssetClassProperty", Kind::Asset}, {"InterfaceProperty", Kind::Interface}, {"StructProperty", Kind::Struct}, {"ArrayProperty", Kind::Array},
                {"SetProperty", Kind::Set}, {"MapProperty", Kind::Map}, {"DelegateProperty", Kind::Delegate}, {"MulticastDelegateProperty", Kind::Multicast},
                {"MulticastInlineDelegateProperty", Kind::Multicast}, {"MulticastSparseDelegateProperty", Kind::Sparse}, {"EnumProperty", Kind::Enum},
                {"SoftObjectProperty", Kind::Soft}, {"SoftClassProperty", Kind::Soft}, {"ObjectPtrProperty", Kind::Object}, {"ClassPtrProperty", Kind::Class},
                {"LargeWorldCoordinatesRealProperty", Kind::F64},
            };
            const auto at = known.find(name);
            it->second = at == known.end() ? Kind::Unknown : at->second;
        }
        return it->second;
    }

    // What the kind of property adds: the class of an object, the element of an array and so on.
    const void* detail(const void* property, std::size_t index = 0) const { return load<const void*>(property, l_.data + index * P); }
    const void* item_type(const void* array) const { return load<const void*>(array, l_.inner); }
    std::int32_t dim(const void* property) const { return load<std::int32_t>(property, l_.dim); }

    std::string type_name(const void* p, bool single = false) const {
        const auto named = [&](const char* what, const void* of) { return std::string(what) + "<" + name_of(of) + ">"; };
        const std::string base = [&]() -> std::string {
            switch (kind(p)) {
                case Kind::Bool: return "bool";
                case Kind::I8: return "int8";
                case Kind::I16: return "int16";
                case Kind::I32: return "int32";
                case Kind::I64: return "int64";
                case Kind::U8: return detail(p) ? name_of(detail(p)) : "uint8";
                case Kind::U16: return "uint16";
                case Kind::U32: return "uint32";
                case Kind::U64: return "uint64";
                case Kind::F32: return "float";
                case Kind::F64: return "double";
                case Kind::Name: return "Name";
                case Kind::Str: return "String";
                case Kind::Text: return "Text";
                case Kind::Object: case Kind::Interface: case Kind::Struct: return name_of(detail(p));
                case Kind::Class: return named("Class", detail(p, 1));
                case Kind::Weak: return named("Weak", detail(p));
                case Kind::Lazy: return named("Lazy", detail(p));
                case Kind::Asset: return named("Asset", detail(p));
                case Kind::Soft: return named("Soft", detail(p));
                case Kind::Enum: return name_of(detail(p, 1));
                case Kind::Array: return "Array<" + type_name(item_type(p)) + ">";
                case Kind::Set: return "Set<" + type_name(detail(p)) + ">";
                case Kind::Map: return "Map<" + type_name(detail(p)) + ", " + type_name(detail(p, 1)) + ">";
                case Kind::Delegate: return "Delegate";
                case Kind::Multicast: case Kind::Sparse: return "MulticastDelegate";
                default: return field_class_name(p);
            }
        }();
        return !single && dim(p) > 1 ? base + "[" + number(dim(p)) + "]" : base;
    }

    FieldInfo field_info(const void* p) const {
        FieldInfo f;
        f.handle = const_cast<void*>(p);
        f.name = field_name(p);
        f.type = type_name(p);
        f.offset = static_cast<std::uint32_t>(load<std::int32_t>(p, l_.offset));
        return f;
    }

    MethodInfo describe_function(const void* f) const {
        MethodInfo m;
        const auto flags = load<std::uint32_t>(f, l_.function_flags);
        m.handle = const_cast<void*>(f);
        m.name = name_of(f);
        m.has_code = true;
        m.is_static = flags & kStatic;
        m.return_type = "void";
        if (flags & kNative) m.address = load<void*>(f, l_.code);  // Blueprints all share the address of the interpreter
        for (const void* p : properties(f, false)) {
            const auto how = flags_of(p);
            if (how & kReturn) m.return_type = type_name(p);
            else if (how & kParam) m.params.push_back({field_name(p), type_name(p), pass_of(p)});
        }
        return m;
    }

    // Blueprints and C++ tell apart what a function changes and what it only gives back.
    ParamInfo::Pass pass_of(const void* param) const {
        const auto how = flags_of(param);
        return !(how & kOut) ? ParamInfo::ByValue : how & kConst ? ParamInfo::In : how & kReference ? ParamInfo::Ref : ParamInfo::Out;
    }
    std::vector<const void*> params_of(const void* function) const {
        auto out = properties(function, false);
        std::erase_if(out, [&](const void* p) { return (flags_of(p) & (kParam | kReturn)) != kParam; });
        return out;
    }

    // ---- finding places ----
    Place resolve(const Ref* ref) const {
        if (!ref || !is_alive(*ref)) return {};
        Place place{Place::Struct, ref->cls, static_cast<Bytes>(ref->object)};
        for (const Step& s : ref->steps) {
            const void* property = s.property;
            Bytes at = nullptr;
            bool single = false;
            if (property && place.what == Place::Struct) {
                at = place.at + load<std::int32_t>(property, l_.offset);
            } else if (!property && place.what == Place::Items) {
                const Element e = element(place, s.index);
                property = e.property, at = e.at, single = e.single;
            }
            if (!at) return {};
            place = inside(property, at, single);
            if (place.what == Place::Nothing) return {};
        }
        return place;
    }

    // What there is to look into at a property; nothing for plain values.
    Place inside(const void* property, Bytes at, bool single) const {
        if (!single && dim(property) > 1) return {Place::Items, property, at, true};
        const Kind k = kind(property);
        if (k == Kind::Struct) return {Place::Struct, detail(property), at};
        if (is_container(k)) return {Place::Items, property, at};
        return {};
    }

    std::int32_t size_of(const void* property) const { return load<std::int32_t>(property, l_.element_size); }

    // Sets and maps: a sparse array of entries, and bits that tell which are in use.
    struct Sparse {
        Bytes data{}, bits{};
        std::int32_t count{}, stride{}, value_offset{};
        bool used(std::int32_t i) const { return i >= 0 && i < count && load<std::uint32_t>(bits, static_cast<std::size_t>(i / 32) * 4) >> (i % 32) & 1; }
    };
    Sparse sparse(const Place& place) const {
        Sparse out;
        const bool map = kind(place.type) == Kind::Map;
        // TScriptMapLayout { KeyOffset, ValueOffset, TScriptSetLayout }; the latter ends with the size of an entry.
        // It began with an offset, too. Those were always 0 and are gone in newer versions; what comes first now never is.
        const std::size_t layout = l_.data + (map ? 2 : 1) * P;
        const bool old = !load<std::int32_t>(place.type, layout);
        out.value_offset = map ? load<std::int32_t>(place.type, layout + (old ? 4 : 0)) : 0;
        out.stride = load<std::int32_t>(place.type, layout + (map ? old ? 8 : 4 : 0) + (old ? 24 : 16));
        const std::int32_t least = map ? out.value_offset + size_of(detail(place.type, 1)) : size_of(detail(place.type));
        if (out.value_offset < 0 || out.stride < least || out.stride > 1 << 20) return {};
        out.data = load<Bytes>(place.at);
        out.count = sane(load<std::int32_t>(place.at, P));
        const Bytes heap = load<Bytes>(place.at, P + 24);
        out.bits = heap ? heap : place.at + P + 8;  // few bits are kept in place
        return out;
    }

    static std::int32_t sane(std::int32_t count) { return count < 0 || count > 1 << 26 ? 0 : count; }

    // The indices of a container's items.
    std::vector<std::int32_t> items_of(const Place& place) const {
        std::vector<std::int32_t> out;
        const Kind k = kind(place.type);
        if (!place.fixed && (k == Kind::Set || k == Kind::Map)) {
            const Sparse s = sparse(place);
            for (std::int32_t i = 0; i < s.count; ++i)
                if (s.used(i)) out.push_back(i);
            return out;
        }
        out.resize(place.fixed ? dim(place.type) : sane(load<std::int32_t>(place.at, P)));
        for (std::size_t i = 0; i < out.size(); ++i) out[i] = static_cast<std::int32_t>(i);
        return out;
    }

    Element element(const Place& place, std::int32_t i) const {
        if (i < 0) return {};
        const auto n = static_cast<std::size_t>(i);
        if (place.fixed) {
            if (i >= dim(place.type)) return {};
            return {place.type, place.at + n * size_of(place.type), true};
        }
        const Kind k = kind(place.type);
        if (k == Kind::Array) {
            const Bytes data = load<Bytes>(place.at);
            const void* inner = item_type(place.type);
            if (!data || i >= sane(load<std::int32_t>(place.at, P))) return {};
            return {inner, data + n * size_of(inner)};
        }
        const Sparse s = sparse(place);
        if (!s.data || !s.used(i)) return {};
        const Bytes entry = s.data + n * s.stride;
        if (k == Kind::Set) return {detail(place.type), entry};
        return {detail(place.type, 1), entry + s.value_offset, false, detail(place.type), entry};
    }

    // ---- values ----
    const void* object_at(const void* property, Bytes at) const {
        const void* o = nullptr;
        switch (kind(property)) {
            case Kind::Object: case Kind::Class: case Kind::Interface: o = load<const void*>(at); break;
            case Kind::Weak: case Kind::Lazy: case Kind::Asset: case Kind::Soft: case Kind::Delegate: o = weak(at); break;
            default: return nullptr;
        }
        return is_listed(o) ? o : nullptr;  // members that are not in use may hold anything
    }

    // FWeakObjectPtr: the index of an object, and a serial number that the item must still have.
    const void* weak(Bytes at) const {
        const auto index = load<std::int32_t>(at), serial = load<std::int32_t>(at, 4);
        return index >= 0 && serial ? t_.object_with_serial(static_cast<std::size_t>(index), serial) : nullptr;
    }

    static std::string text_at(Bytes string) {
        const auto* data = load<const wchar_t*>(string);
        const auto count = static_cast<std::size_t>(sane(load<std::int32_t>(string, P)));  // includes the final zero
        std::wstring wide(std::min(count, kMaxText), L'\0');
        if (!data || wide.empty() || !unreal::copy(data, wide.data(), wide.size() * sizeof(wchar_t))) return {};
        wide.resize(wcsnlen(wide.data(), wide.size()));
        std::string out(WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr), '\0');
        WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), static_cast<int>(out.size()), nullptr, nullptr);
        return count > kMaxText ? out + "…" : out;
    }

    // Whether there is a string and not something else.
    static bool has_text(Bytes string) {
        const auto* data = load<Bytes>(string);
        const auto count = load<std::int32_t>(string, P), most = load<std::int32_t>(string, P + 4);
        wchar_t last = 1;
        return data && count > 0 && count <= most && most < 1 << 24 && unreal::copy(data + (static_cast<std::size_t>(count) - 1) * 2, &last, 2) && !last;
    }
    static bool is_empty(Bytes string) { return !load<const void*>(string) && !load<std::uint64_t>(string, P); }

    // ITextData begins with a pointer to the string that is displayed, or nothing if the text was not translated. What
    // follows tells where the text comes from and is different for each kind and version. Checked with 4.14, 4.26, 4.27 and 5.3.
    std::string localized(Bytes data) const {
        if (!data) return {};
        if (const Bytes shown = load<Bytes>(data, P); has_text(shown)) return text_at(shown);
        if constexpr (P == 4) {  // only seen in 4.14
            const Bytes source = data + 0x14, generated = data + 0x20;
            if (has_text(source)) return text_at(has_text(generated) ? generated : source);
            return is_empty(source) ? "" : "…";
        }
        const std::size_t table = l_.large ? 0x10 : 0x18;
        if (const Bytes entry = load<Bytes>(data, table); entry && load<Bytes>(entry) == entry) return table_text(entry);
        if (!l_.large && load<std::int32_t>(data, 0x64) == 324 && has_text(data + 0x88)) return text_at(data + 0x88);  // a number; 324 is the default limit of its digits
        const Bytes source = data + 0x28, generated = l_.large ? load<Bytes>(data, 0x38) : data + 0x38;
        if (has_text(source)) return text_at(has_text(generated) ? generated : source);
        return is_empty(source) ? "" : "…";
    }

    // FStringTableReferenceData: a pointer to itself, the table, the key, and the entry if it has been looked up.
    std::string table_text(Bytes reference) const {
        if (const Bytes entry = load<Bytes>(reference, l_.large ? 0x30 : 0x38)) {
            if (const Bytes shown = load<Bytes>(entry, 0x20); !l_.large && has_text(shown)) return text_at(shown);
            if (has_text(entry + 0x10)) return text_at(entry + 0x10);
        }
        std::string key;
        if (l_.large) {
            const auto* text = load<Bytes>(reference, 0x18);
            wchar_t c;
            std::wstring wide;
            while (wide.size() < 200 && (c = load<wchar_t>(text, wide.size() * 2)) != 0) wide += c;
            key.resize(WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr));
            WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), key.data(), static_cast<int>(key.size()), nullptr, nullptr);
        } else {
            key = text_at(reference + 0x20);
        }
        return "<" + t_.text(load<Name>(reference, l_.large ? 0x10 : 0x18)) + " " + key + ">";
    }

    bool bool_at(const void* property, Bytes at) const {  // may be one bit: { size, byte offset, byte mask, field mask }
        const auto part = [&](std::size_t i) { return load<std::uint8_t>(property, l_.data + i); };
        return load<std::uint8_t>(at, part(1)) & part(3);
    }

    std::int64_t whole(const void* p, Bytes at) const {
        Kind k = kind(p);
        if (k == Kind::Enum) k = kind(detail(p));
        switch (k) {
            case Kind::I8: return load<std::int8_t>(at);
            case Kind::I16: return load<std::int16_t>(at);
            case Kind::I32: return load<std::int32_t>(at);
            case Kind::I64: return load<std::int64_t>(at);
            case Kind::U8: return load<std::uint8_t>(at);
            case Kind::U16: return load<std::uint16_t>(at);
            case Kind::U32: return load<std::uint32_t>(at);
            default: return 0;
        }
    }

    std::string enum_text(const void* type, std::int64_t value) const {
        const auto count = std::min(load<std::int32_t>(type, l_.enum_names + P), 4096);
        const auto* names = load<Bytes>(type, l_.enum_names);
        for (std::int32_t i = 0; i < count; ++i) {
            const Bytes item = names + static_cast<std::size_t>(i) * l_.enum_stride;
            const std::int64_t v = l_.enum_stride == 12 ? load<std::uint8_t>(item, 8) : load<std::int64_t>(item, 8);
            if (v != value) continue;
            const std::string name = t_.text(load<Name>(item));
            const auto scope = name.rfind("::");
            return number(value) + " " + (scope == name.npos ? name : name.substr(scope + 2));
        }
        return number(value);
    }

    // The path is what follows the weak pointer: a name and what is inside of it. Since 5.1 the package has a name of its own.
    std::string soft_path(const void* p, Bytes at) const {
        const std::int32_t size = soft_path_ ? load<std::int32_t>(soft_path_, l_.struct_size) : 0;
        if (size <= 0 || size > size_of(p)) return {};
        std::string out;
        const auto add = [&](const void* structure, Bytes from, const auto& self) -> void {
            for (const void* m : properties(structure)) {
                const Bytes part = from + load<std::int32_t>(m, l_.offset);
                if (kind(m) == Kind::Struct) {
                    self(detail(m), part, self);
                    continue;
                }
                const std::string text = format(m, part, false);
                if (!text.empty() && text != "None") out += (out.empty() ? "" : kind(m) == Kind::Name ? "." : ":") + text;
            }
        };
        add(soft_path_, at + size_of(p) - size, add);
        return out;
    }

    std::string items_text(const Place& place) const {
        const Kind k = kind(place.type);
        const std::string type = place.fixed ? type_name(place.type, true) : type_name(place.type);
        if (!place.fixed && (k == Kind::Set || k == Kind::Map)) return type + " (" + number(items_of(place).size()) + ")";
        return type + " (" + number(place.fixed ? dim(place.type) : sane(load<std::int32_t>(place.at, P))) + ")";
    }

    std::string delegate_text(Bytes at) const {
        const void* o = weak(at);
        return is_listed(o) ? path_of(o) + "." + t_.text(load<Name>(at, 8)) : "null";
    }

    // Structs print as "(a, b, c)".
    std::string format(const void* p, Bytes at, bool single, int depth = 0) const {
        if (const Place items = inside(p, at, single); items.what == Place::Items) return items_text(items);
        const Kind k = kind(p);
        switch (k) {
            case Kind::Bool: return bool_at(p, at) ? "true" : "false";
            case Kind::U8: return detail(p) ? enum_text(detail(p), whole(p, at)) : number(whole(p, at));
            case Kind::Enum: return enum_text(detail(p, 1), whole(p, at));
            case Kind::Sparse: return load<std::uint8_t>(at) ? "…" : "null";  // the targets are in a table elsewhere
            case Kind::U64: return number(load<std::uint64_t>(at));
            case Kind::F32: return number(load<float>(at));
            case Kind::F64: return number(load<double>(at));
            case Kind::I8: case Kind::I16: case Kind::I32: case Kind::I64: case Kind::U16: case Kind::U32: return number(whole(p, at));
            case Kind::Name: return t_.text(load<Name>(at));
            case Kind::Str: return text_at(at);
            case Kind::Text: return localized(load<Bytes>(at));
            case Kind::Delegate: return delegate_text(at);
            case Kind::Multicast: {
                std::string out;
                const auto count = sane(load<std::int32_t>(at, P));
                for (std::int32_t i = 0; i < std::min(count, 8); ++i) out += (i ? ", " : "") + delegate_text(load<Bytes>(at) + static_cast<std::size_t>(i) * 16);
                return count > 8 ? out + ", …" : count ? out : "null";
            }
            case Kind::Object: case Kind::Class: case Kind::Interface: case Kind::Weak: case Kind::Lazy: case Kind::Asset: case Kind::Soft: {
                if (const void* o = object_at(p, at)) return depth ? path_of(o) : describe_object(o);
                // An asset that is not loaded: weak pointer, tag, path.
                const std::string path = k == Kind::Asset ? text_at(at + (12 + P - 1) / P * P) : k == Kind::Soft ? soft_path(p, at) : "";
                return path.empty() ? "null" : path;
            }
            case Kind::Struct: {
                const auto members = properties(detail(p));
                if (depth > 3 || members.empty()) return "…";  // some hold nothing that Unreal describes
                std::string out;
                for (const void* member : members) {
                    if (!out.empty()) out += ", ";
                    if (out.size() > kMaxStructText) {
                        out += "…";
                        break;
                    }
                    out += format(member, at + load<std::int32_t>(member, l_.offset), false, depth + 1);
                }
                return "(" + out + ")";
            }
            default: return "…";
        }
    }

    // Vectors, colours and the like, which are all there is to see.
    bool is_plain(const void* structure) const {
        const std::lock_guard lock(caches_);
        const auto [it, fresh] = plain_.try_emplace(structure);
        if (fresh) {
            const auto members = properties(structure);
            it->second = !members.empty() && members.size() <= 4 && std::all_of(members.begin(), members.end(), [&](const void* m) { return is_number(kind(m)) && dim(m) == 1; });
        }
        return it->second;
    }

    Row make_row(FieldInfo field, const void* p, Bytes at, bool single, const Ref& owner, Step step) {
        Row row;
        row.text = format(p, at, single);
        const Place place = inside(p, at, single);
        if (place.what == Place::Items || (place.what == Place::Struct && !is_plain(place.type) && !properties(place.type).empty())) row.ref = part_of(owner, step);
        else if (const void* o = kind(p) == Kind::Delegate ? nullptr : object_at(p, at)) row.ref = ref_to(o);
        row.field = std::move(field);
        if (!owner.held && (single || dim(p) == 1)) {
            const Kind k = kind(p);
            row.writable = !row.ref && (is_editable(p) || ((k == Kind::Str || k == Kind::Name || k == Kind::Text) && l_.process_event)) && row.text.find("…") == row.text.npos;
            if (k == Kind::Object) row.accepts = const_cast<void*>(detail(p));
        }
        return row;
    }

    // `field` needs just an offset.
    Row element_row(const Ref& owner, const Place& place, FieldInfo field) {
        const auto index = static_cast<std::int32_t>(field.offset);
        const Element e = element(place, index);
        if (!e.at) return {std::move(field), "?"};
        field.name = "[" + (e.key ? format(e.key, e.key_at, false, 1) : number(index)) + "]";
        field.type = type_name(e.property, e.single);
        Row row = make_row(std::move(field), e.property, e.at, e.single, owner, {nullptr, index});
        if (!place.fixed && kind(place.type) == Kind::Set) row.writable = false, row.accepts = nullptr;
        return row;
    }

    Value read_value(const void* p, Bytes at, bool single, const Ref& owner, Step step) {
        const Kind k = kind(p);
        if (inside(p, at, single).what == Place::Items) {
            Value v;
            v.kind = Value::Kind::Object;
            v.object = part_of(owner, step);
            v.cls = const_cast<void*>(p);
            return v;
        }
        switch (k) {
            case Kind::Bool: return Value::of(bool_at(p, at));
            case Kind::U64: return Value::of(load<std::uint64_t>(at));
            case Kind::F32: return Value::of(static_cast<double>(load<float>(at)), true);
            case Kind::F64: return Value::of(load<double>(at));
            case Kind::I8: case Kind::I16: case Kind::I32: case Kind::I64: case Kind::U8: case Kind::U16: case Kind::U32: case Kind::Enum: return Value::of(whole(p, at));
            case Kind::Name: case Kind::Str: case Kind::Text: case Kind::Delegate: case Kind::Multicast: case Kind::Sparse: return Value::of(format(p, at, single));
            case Kind::Object: case Kind::Class: case Kind::Interface: case Kind::Weak: case Kind::Lazy: case Kind::Asset: case Kind::Soft: {
                const void* o = object_at(p, at);
                return o ? object_value(o) : Value{};
            }
            case Kind::Struct: {
                Value v;
                v.kind = Value::Kind::Struct;
                auto inner = std::make_shared<Ref>(owner);
                inner->steps.push_back(step);
                for (const void* member : properties(detail(p)))
                    v.fields.emplace_back(field_name(member), read_value(member, at + load<std::int32_t>(member, l_.offset), false, *inner, {member, 0}));
                return v;
            }
            default: return {};
        }
    }

    // ---- changing values ----
    // Aligned for the vector types.
    class Memory {
    public:
        explicit Memory(std::size_t bytes = 0) : blocks_(std::make_shared<std::vector<Block>>(bytes / sizeof(Block) + 1)) {}
        std::uint8_t* data() const { return blocks_->data()->bytes; }
        std::shared_ptr<void> share() const { return blocks_; }

    private:
        struct alignas(16) Block {
            std::uint8_t bytes[16]{};
        };
        std::shared_ptr<std::vector<Block>> blocks_;
    };

    struct Target {
        const void* property{};
        Bytes at{};
        bool single{};
        std::string error;
    };

    Target target(const ObjectPtr& object, const FieldInfo& field) const {
        const Place place = resolve(as_ref(object));
        if (place.what == Place::Struct && field.handle) return {field.handle, place.at + load<std::int32_t>(field.handle, l_.offset), false, {}};
        if (place.what != Place::Items || field.handle) return {nullptr, nullptr, false, gone()};
        // The place of an item in a set depends on its value.
        if (!place.fixed && kind(place.type) == Kind::Set) return {nullptr, nullptr, false, tr("Items of a set cannot be changed", "Set 里的元素不能修改")};
        const Element e = element(place, static_cast<std::int32_t>(field.offset));
        if (!e.at) return {nullptr, nullptr, false, tr("Index out of range", "下标越界")};
        return {e.property, e.at, e.single, {}};
    }

    // `make` works on a copy, so that a value that does not fit changes nothing.
    template <class F> std::string change(const Target& to, F&& make) {
        if (!to.single && dim(to.property) > 1) return cannot_convert(to.property);
        const auto size = static_cast<std::size_t>(size_of(to.property));
        if (!size || size > 1 << 20) return cannot_convert(to.property);
        Memory scratch(size);
        if (!unreal::copy(to.at, scratch.data(), size)) return gone();
        if (const std::string error = make(scratch.data()); !error.empty()) return error;
        return unreal::copy(scratch.data(), const_cast<std::uint8_t*>(to.at), size) ? "" : gone();
    }

    std::string assign(const Target& to, const Value& value) {
        if (!to.at) return to.error;
        return change(to, [&](std::uint8_t* out) {
            std::string error;
            return convert(to.property, out, to.single, value, false, false, error) ? std::string() : error;
        });
    }

    std::string cannot_convert(const void* p) const { return tr("Cannot convert to ", "无法转换为 ") + type_name(p); }

    // Numbers, enums, and structs of nothing else, which can be given as text.
    bool is_editable(const void* p, int depth = 0) const {
        const Kind k = kind(p);
        if (is_number(k) || k == Kind::Bool || k == Kind::Enum) return true;
        if (k != Kind::Struct || depth > 3) return false;
        const std::lock_guard lock(caches_);
        const auto [it, fresh] = editable_.try_emplace(detail(p));
        if (fresh) {
            const auto members = properties(detail(p));
            const bool all = !members.empty() && std::all_of(members.begin(), members.end(), [&](const void* m) { return dim(m) == 1 && is_editable(m, depth + 1); });
            return editable_[detail(p)] = all;
        }
        return it->second;
    }

    Kind number_kind(const void* p) const { return kind(p) == Kind::Enum ? kind(detail(p)) : kind(p); }
    const void* enum_of(const void* p) const { return kind(p) == Kind::Enum ? detail(p, 1) : kind(p) == Kind::U8 ? detail(p) : nullptr; }

    std::optional<std::int64_t> enum_value(const void* type, std::string_view wanted) const {
        const auto count = std::min(load<std::int32_t>(type, l_.enum_names + P), 4096);
        const auto* names = load<Bytes>(type, l_.enum_names);
        for (std::int32_t i = 0; i < count; ++i) {
            const Bytes item = names + static_cast<std::size_t>(i) * l_.enum_stride;
            const std::string name = t_.text(load<Name>(item));
            const auto scope = name.rfind("::");
            if (name == wanted || (scope != name.npos && std::string_view(name).substr(scope + 2) == wanted))
                return l_.enum_stride == 12 ? load<std::uint8_t>(item, 8) : load<std::int64_t>(item, 8);
        }
        return std::nullopt;
    }

    void put_bool(const void* p, std::uint8_t* at, bool value) const {  // see bool_at()
        const auto part = [&](std::size_t i) { return load<std::uint8_t>(p, l_.data + i); };
        at[part(1)] = static_cast<std::uint8_t>((at[part(1)] & ~part(3)) | (value ? part(2) : 0));
    }

    template <class T> static bool put_text(std::string_view text, std::uint8_t* at) {
        T v{};
        if (text.starts_with('+')) text.remove_prefix(1);
        const auto r = std::from_chars(text.data(), text.data() + text.size(), v);
        if (r.ec != std::errc() || r.ptr != text.data() + text.size()) return false;
        std::memcpy(at, &v, sizeof(v));
        return true;
    }

    // Takes one of the parts between commas for each number, so nested structs flatten naturally.
    bool parse_parts(const void* p, std::uint8_t* at, std::vector<std::string_view>& parts) const {
        if (kind(p) == Kind::Struct) {
            for (const void* m : properties(detail(p)))
                if (dim(m) != 1 || !parse_parts(m, at + load<std::int32_t>(m, l_.offset), parts)) return false;
            return true;
        }
        if (parts.empty()) return false;
        std::string_view part = parts.front();
        parts.erase(parts.begin());
        while (part.starts_with(' ')) part.remove_prefix(1);
        while (part.ends_with(' ')) part.remove_suffix(1);
        std::string text(part);
        if (const void* type = enum_of(p)) {  // "2", "ROLE_Authority" and our own "2 ROLE_Authority"
            if (const auto value = enum_value(type, text)) text = number(*value);
            else text = text.substr(0, text.find(' '));
        }
        switch (number_kind(p)) {
            case Kind::Bool:
                if (text != "true" && text != "false" && text != "1" && text != "0") return false;
                put_bool(p, at, text == "true" || text == "1");
                return true;
            case Kind::I8: return put_text<std::int8_t>(text, at);
            case Kind::I16: return put_text<std::int16_t>(text, at);
            case Kind::I32: return put_text<std::int32_t>(text, at);
            case Kind::I64: return put_text<std::int64_t>(text, at);
            case Kind::U8: return put_text<std::uint8_t>(text, at);
            case Kind::U16: return put_text<std::uint16_t>(text, at);
            case Kind::U32: return put_text<std::uint32_t>(text, at);
            case Kind::U64: return put_text<std::uint64_t>(text, at);
            case Kind::F32: return put_text<float>(text, at);
            case Kind::F64: return put_text<double>(text, at);
            default: return false;
        }
    }

    // `argument`: for a call, where `at` is all zero, and not for a value that is in use.
    std::string parse(const void* p, std::uint8_t* at, bool single, const Argument& from, bool argument) {
        const Kind k = kind(p);
        const std::string& text = from.text;
        if (!single && dim(p) > 1) return cannot_convert(p);
        if (from.object) {
            if (k != Kind::Object) return cannot_convert(p);
            if (resolve(as_ref(from.object)).what == Place::Nothing) return tr("The chosen object no longer exists", "选中的对象已被回收");
            if (!accepts(const_cast<void*>(detail(p)), from.object)) return cannot_convert(p);
            put_pointer(at, as_ref(from.object)->object);
            return {};
        }
        switch (k) {
            case Kind::Str: case Kind::Name: case Kind::Text: return put_string(p, at, text);
            case Kind::Object:
                if (text != "null") return tr("Choose an object, or null", "请选择一个对象，或填 null");
                put_pointer(at, nullptr);
                return {};
            case Kind::Class: {
                if (text == "null") return put_pointer(at, nullptr), "";
                const ClassInfo cls = find_class(text);
                if (!cls.handle) return tr("There is no class ", "找不到类 ") + text;
                if (!derives(cls.handle, detail(p, 1))) return cannot_convert(p);
                put_pointer(at, cls.handle);
                return {};
            }
            default: break;
        }
        if (!is_editable(p)) {
            if (argument && (text.empty() || text == "null" || text == "()")) return {};  // an empty array, for example
            return argument ? cannot_convert(p) + tr("; only an empty one can be given, as ()", "；只能给空的，填 ()") : cannot_convert(p);
        }
        std::string flat;
        for (const char c : text)
            if (c != '(' && c != ')') flat += c;
        std::vector<std::string_view> parts;
        for (std::size_t start = 0;;) {
            const std::size_t comma = flat.find(',', start);
            parts.push_back(std::string_view(flat).substr(start, comma - start));
            if (comma == flat.npos) break;
            start = comma + 1;
        }
        return parse_parts(p, at, parts) && parts.empty() ? "" : cannot_convert(p);
    }

    static void put_pointer(std::uint8_t* at, const void* o) { std::memcpy(at, &o, sizeof(o)); }

    template <class T> static int put_integer(const Value& v, std::uint8_t* at, int score) {
        T n{};
        if (v.kind == Value::Kind::Int && std::in_range<T>(v.integer)) n = static_cast<T>(v.integer);
        else if (v.kind == Value::Kind::Uint && std::in_range<T>(v.natural)) n = static_cast<T>(v.natural);
        // In Lua 10 / 2 is 5.0.
        else if (v.kind == Value::Kind::Real && std::abs(v.real) < 9e18 && v.real == std::trunc(v.real) && std::in_range<T>(static_cast<std::int64_t>(v.real))) {
            n = static_cast<T>(static_cast<std::int64_t>(v.real));
            score = 1;
        } else return 0;
        std::memcpy(at, &n, sizeof(n));
        return score;
    }

    template <class T> static int put_real(const Value& v, std::uint8_t* at) {
        T n{};
        if (v.kind == Value::Kind::Real) n = static_cast<T>(v.real);
        else if (v.kind == Value::Kind::Int) n = static_cast<T>(v.integer);
        else if (v.kind == Value::Kind::Uint) n = static_cast<T>(v.natural);
        else return 0;
        std::memcpy(at, &n, sizeof(n));
        return v.kind == Value::Kind::Real ? 4 : 2;
    }

    // Returns how well the value suits the property, or 0 and an error. `dry`: only to find out, so no strings are made.
    int convert(const void* p, std::uint8_t* at, bool single, const Value& v, bool argument, bool dry, std::string& error) {
        const auto refuse = [&] {
            if (error.empty()) error = cannot_convert(p);
            return 0;
        };
        if (!single && dim(p) > 1) return refuse();
        const auto scored = [&](int score) { return score ? score : refuse(); };
        const Kind k = kind(p);
        if (const void* type = enum_of(p); type && v.kind == Value::Kind::Text) {
            const auto value = enum_value(type, v.text);
            if (!value) {
                error = "'" + v.text + "'" + tr(" is not a member of ", " 不是这个枚举的成员：") + type_name(p);
                return 0;
            }
            const int score = put_number(number_kind(p), Value::of(*value), at);
            return score ? 4 : refuse();
        }
        switch (k) {
            case Kind::Bool:
                if (v.kind != Value::Kind::Bool) return refuse();
                put_bool(p, at, v.truth);
                return 4;
            case Kind::Str: case Kind::Name: case Kind::Text:
                if (v.kind != Value::Kind::Text) return refuse();
                if (!dry && !(error = put_string(p, at, v.text)).empty()) return 0;
                return k == Kind::Str ? 4 : 3;
            case Kind::Object: case Kind::Class: {
                if (v.kind == Value::Kind::Null) return put_pointer(at, nullptr), 2;
                if (v.kind != Value::Kind::Object || !accepts(const_cast<void*>(detail(p)), v.object)) return refuse();
                const void* o = as_ref(v.object)->object;
                if (k == Kind::Class && !derives(o, detail(p, 1))) return refuse();
                put_pointer(at, o);
                return detail(p) == class_of(o) ? 4 : 3;
            }
            case Kind::Struct: return v.kind == Value::Kind::Struct ? put_struct(p, at, v, argument, dry, error) : refuse();
            case Kind::Soft:  // the path, as one types it in the editor
                if (!argument || v.kind != Value::Kind::Text) break;
                if (!dry && !(error = put_soft_path(p, at, v.text)).empty()) return 0;
                return 3;
            default: break;
        }
        if (is_number(k) || k == Kind::Enum) return scored(put_number(number_kind(p), v, at));
        if (argument && v.kind == Value::Kind::Null) return 1;  // an empty array, for example
        if (argument && k == Kind::Array && v.kind == Value::Kind::Object) {  // one that the game has; it is only lent
            const Place from = resolve(as_ref(v.object));
            const auto pass = pass_of(p);
            if (from.what != Place::Items || from.fixed || (pass != ParamInfo::ByValue && pass != ParamInfo::In) || type_name(from.type) != type_name(p)) return refuse();
            return unreal::copy(from.at, at, P + 8) ? 4 : refuse();
        }
        return refuse();
    }

    // A list, or the bytes of numbers or of structs that have nothing else.
    bool is_new_array(const void* p, const Value& v) const { return kind(p) == Kind::Array && (v.is_list() || v.kind == Value::Kind::Text); }

    bool only_numbers(const void* p) const {
        const Kind k = kind(p);
        if (dim(p) != 1) return false;
        if (is_number(k) || k == Kind::Enum) return true;
        if (k != Kind::Struct) return false;
        const auto members = properties(detail(p));
        return !members.empty() && std::all_of(members.begin(), members.end(), [&](const void* m) { return only_numbers(m); });
    }

    bool fits_bytes(const void* item, const std::string& bytes, std::string& error) const {
        const auto size = static_cast<std::size_t>(size_of(item));
        if (!only_numbers(item)) return error = tr("Bytes can only be given for an array of numbers or of structs of numbers", "只有数字或数字结构体的数组才能用字节来传"), false;
        if (bytes.size() > Value::kMostBytes || bytes.size() % size) return error = tr("The number of bytes must be a multiple of ", "字节数必须是这个数的倍数：") + std::to_string(size), false;
        return true;
    }

    bool takes_list(const void* p, const Value& v) const {
        const auto pass = pass_of(p);
        const auto size = size_of(item_type(p));
        return (pass == ParamInfo::ByValue || pass == ParamInfo::In) && size > 0 && size <= 1 << 16 && v.fields.size() <= Value::kLongestList;
    }

    // Like convert() with `dry`. The first few items tell which overload is meant; lend_list() looks at the others.
    int fit_list(const void* p, const Value& v, std::string& error) {
        if (!takes_list(p, v)) return error = cannot_convert(p), 0;
        const void* item = item_type(p);
        if (v.kind == Value::Kind::Text) return fits_bytes(item, v.text, error) ? 2 : 0;
        Memory scratch(static_cast<std::size_t>(size_of(item)));
        for (std::size_t i = 0; i < std::min<std::size_t>(v.fields.size(), 8); ++i)
            if (!convert(item, scratch.data(), true, v.fields[i].second, true, true, error)) return 0;
        return 2;
    }

    // A new array for an argument, given as a list. It lives as long as the call.
    bool lend_list(const void* p, auto& call, const Value& v, std::string& error) {
        const void* item = item_type(p);
        const auto size = static_cast<std::size_t>(size_of(item));
        if (!takes_list(p, v)) return error = cannot_convert(p), false;
        const bool bytes = v.kind == Value::Kind::Text;
        if (bytes && !fits_bytes(item, v.text, error)) return false;
        const std::size_t count = bytes ? v.text.size() / size : v.fields.size();
        Memory list(size * count);
        if (bytes) std::memcpy(list.data(), v.text.data(), v.text.size());
        for (std::size_t i = 0; i < v.fields.size(); ++i)
            if (!convert(item, list.data() + i * size, true, v.fields[i].second, true, false, error)) return error = "[" + std::to_string(i) + "] " + error, false;
        struct { const void* data; std::int32_t count, most; } array{count ? list.data() : nullptr, static_cast<std::int32_t>(count), static_cast<std::int32_t>(count)};
        std::memcpy(call.at(p, l_), &array, P + 8);
        call.lists.push_back(std::move(list));
        return true;
    }

    static int put_number(Kind k, const Value& v, std::uint8_t* at) {
        switch (k) {
            case Kind::I8: return put_integer<std::int8_t>(v, at, 3);
            case Kind::I16: return put_integer<std::int16_t>(v, at, 3);
            case Kind::I32: return put_integer<std::int32_t>(v, at, 4);
            case Kind::I64: return put_integer<std::int64_t>(v, at, 3);
            case Kind::U8: return put_integer<std::uint8_t>(v, at, 3);
            case Kind::U16: return put_integer<std::uint16_t>(v, at, 3);
            case Kind::U32: return put_integer<std::uint32_t>(v, at, 3);
            case Kind::U64: return put_integer<std::uint64_t>(v, at, 3);
            case Kind::F32: return put_real<float>(v, at);
            case Kind::F64: return put_real<double>(v, at);
            default: return 0;
        }
    }

    int put_struct(const void* p, std::uint8_t* at, const Value& v, bool argument, bool dry, std::string& error) {
        const auto members = properties(detail(p));
        // A field already has a value: what is not named keeps it. Some structs have dozens of members, and some that cannot be written.
        const bool part = !argument && !v.fields.empty() && std::all_of(v.fields.begin(), v.fields.end(), [](const auto& f) { return !f.first.empty(); });
        if (part) {
            for (const auto& [name, x] : v.fields) {
                const auto m = std::find_if(members.begin(), members.end(), [&](const void* one) { return field_name(one) == name; });
                std::string why;
                if (m == members.end()) return error = type_name(p) + tr(" has no field ", " 没有字段 ") + name, 0;
                if (!convert(*m, at + load<std::int32_t>(*m, l_.offset), false, x, argument, dry, why)) return error = name + ": " + why, 0;
            }
            return 3;
        }
        // Tables in Lua cannot hold nil, so an empty reference is missing from those that scripts were given.
        const auto given = [&](std::size_t i) -> const Value* {
            const std::string name = field_name(members[i]);
            for (const auto& [n, x] : v.fields)
                if (n == name) return &x;
            return v.is_list() && i < v.fields.size() ? &v.fields[i].second : nullptr;
        };
        const auto may_miss = [&](const void* m) { const Kind k = kind(m); return !v.is_list() && (k == Kind::Object || k == Kind::Class || k == Kind::Weak || k == Kind::Lazy || k == Kind::Interface); };
        std::size_t found = 0;
        for (std::size_t i = 0; i < members.size(); ++i) found += given(i) != nullptr;
        if (found != v.fields.size() || (v.is_list() && members.size() != found)) {
            error = type_name(p) + tr(" needs exactly these fields:", " 需要且只需要这些字段：");
            for (const void* m : members) error += " " + field_name(m);
            return 0;
        }
        for (std::size_t i = 0; i < members.size(); ++i) {
            const Value* member = given(i);
            if (!member) {
                if (may_miss(members[i])) continue;  // `at` is all zero
                error = tr("Missing field ", "缺少字段 ") + field_name(members[i]);
                return 0;
            }
            std::string why;
            if (!convert(members[i], at + load<std::int32_t>(members[i], l_.offset), false, *member, argument, dry, why)) {
                error = field_name(members[i]) + ": " + why;
                return 0;
            }
        }
        return 3;
    }

    // "/Game/Enemies/BP_Enemy.BP_Enemy_C", for an argument, where `at` is all zero: nothing is looked up yet.
    std::string put_soft_path(const void* p, std::uint8_t* at, const std::string& text) {
        const std::int32_t size = soft_path_ ? load<std::int32_t>(soft_path_, l_.struct_size) : 0;
        if (size <= 0 || size > size_of(p)) return cannot_convert(p);
        std::vector<std::pair<const void*, std::uint8_t*>> names;
        const auto collect = [&](const void* structure, std::uint8_t* from, const auto& self) -> void {
            for (const void* m : properties(structure)) {
                std::uint8_t* part = from + load<std::int32_t>(m, l_.offset);
                if (kind(m) == Kind::Struct) self(detail(m), part, self);
                else if (kind(m) == Kind::Name) names.emplace_back(m, part);
            }
        };
        collect(soft_path_, at + size_of(p) - size, collect);
        const auto dot = text.find('.');
        if (!text.starts_with('/') || dot == text.npos || dot + 1 == text.size() || text.find(':') != text.npos)
            return tr("Give the whole path, such as /Game/Folder/BP_Name.BP_Name_C", "请写完整路径，例如 /Game/Folder/BP_Name.BP_Name_C");
        if (names.size() == 1) return put_string(names[0].first, names[0].second, text);
        if (names.size() != 2) return cannot_convert(p);
        if (std::string error = put_string(names[0].first, names[0].second, text.substr(0, dot)); !error.empty()) return error;
        return put_string(names[1].first, names[1].second, text.substr(dot + 1));
    }

    // Strings, names and translated texts are made by the engine. What was there before is not freed: that would be
    // wrong if anything else still used it, and these are few and small.
    std::string put_string(const void* p, std::uint8_t* at, const std::string& text) {
        const Kind k = kind(p);
        const auto size = static_cast<std::size_t>(size_of(p));
        if (k == Kind::Str && text.empty()) return std::memset(at, 0, size), "";
        std::wstring wide(MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), static_cast<int>(wide.size()));
        const auto& [object, function] = k == Kind::Str ? maker("KismetStringLibrary", "Concat_StrStr")
                                         : k == Kind::Name ? maker("KismetStringLibrary", "Conv_StringToName") : maker("KismetTextLibrary", "Conv_StringToText");
        const std::string failed = tr("The engine cannot make this text", "引擎无法创建这段文字");
        if (!object || !function) return failed;
        Call call = frame(object, function);
        if (call.params.empty() || !call.result || kind(call.params[0]) != Kind::Str || kind(call.result) != k || size_of(call.result) != size_of(p)) return failed;
        struct { const wchar_t* data; std::int32_t count, most; } string{wide.c_str(), static_cast<std::int32_t>(wide.size() + 1), static_cast<std::int32_t>(wide.size() + 1)};
        std::memcpy(call.at(call.params[0], l_), &string, P + 8);
        const hook::Hub::Quiet guard;  // this is not a call of the game
        if (const std::string error = run(call); !error.empty()) return error;
        const std::uint8_t* made = call.at(call.result, l_);
        if (k == Kind::Str && (!has_text(made) || load<const void*>(made) == wide.c_str())) return failed;
        std::memcpy(at, made, size);
        return {};
    }

    const std::pair<const void*, const void*>& maker(const char* cls, const char* function) {
        const std::lock_guard lock(caches_);
        auto [it, fresh] = makers_.try_emplace(function);
        if (fresh) {
            const ClassInfo info = find_class(std::string("Engine.") + cls);
            for (const void* f : functions(info.handle))
                if (name_of(f) == function) it->second = {default_of(info.handle), f};
        }
        return it->second;
    }

    // ---- calls ----
    struct Call {
        const void* object{};
        const void* function{};
        Memory memory;
        std::vector<const void*> params;
        const void* result{};
        std::vector<Memory> lists{};  // arrays among the arguments
        std::uint8_t* at(const void* p, const unreal::Layout& l) const { return memory.data() + load<std::int32_t>(p, l.offset); }
    };

    std::size_t size_of_frame(const void* function) const { return static_cast<std::size_t>(std::clamp(load<std::int32_t>(function, l_.struct_size), 0, 1 << 20)); }

    Call frame(const void* object, const void* function) const {
        Call call{object, function, Memory(size_of_frame(function)), params_of(function), nullptr};
        for (const void* p : properties(function, false))
            if (flags_of(p) & kReturn) call.result = p;
        return call;
    }

    // Each class has an object with the values that new ones start with. Static functions are run on it.
    const void* default_of(const void* cls) {
        const std::lock_guard lock(caches_);
        const auto it = defaults_.try_emplace(cls).first;
        // Blueprint classes come and go, and others may take their place.
        if (it->second && !(is_listed(it->second) && class_of(it->second) == cls)) it->second = nullptr;
            for (std::size_t i = 0, n = t_.object_count(); i < n && !it->second; ++i)
                if (const void* o = t_.object(i); o && class_of(o) == cls && load<std::uint32_t>(o, unreal::Layout::flags) & kDefaultObject) it->second = o;
        return it->second;
    }

    std::string prepare(const ObjectPtr& object, const MethodInfo& method, Call& call) {
        const void* function = method.handle;
        const void* on = nullptr;
        if (!l_.process_event) return unsupported();
        if (!is_function(function) || name_of(function) != method.name) return tr("The game has unloaded this function", "这个函数已被游戏卸载");
        if (method.is_static) {
            const void* owner = load<const void*>(function, unreal::Layout::outer);
            on = default_of(owner);
        } else if (const Ref* ref = as_ref(object); ref && ref->steps.empty() && !ref->held && is_alive(*ref) && !is_destroyed(ref->object)) {
            on = ref->object;
            const auto name = load<Name>(function, unreal::Layout::name);
            const void* owner = load<const void*>(function, unreal::Layout::outer);
            if (!derives(ref->cls, owner) && !implements(ref->cls, owner)) return tr("The object is not of this class", "对象不属于这个类");
            const void* found = nullptr;  // what the object's own class has in its place
            for (const void* c = ref->cls; c && !found; c = load<const void*>(c, l_.super))
                for (const void* f : functions(c))
                    if (load<Name>(f, unreal::Layout::name) == name) found = f;
            if (found && params_of(found).size() == method.params.size()) function = found;
        }
        if (!on) return tr("A live instance is required", "需要一个存活的实例");
        call = frame(on, function);
        return {};
    }

    std::string run(const Call& call) const {
        return process_event(call.object, l_.process_event, call.function, call.memory.data()) ? "" : tr("The function failed with an access violation. The game may be unstable now", "函数执行时发生访问冲突，游戏可能已不稳定");
    }

    static bool process_event(const void* object, std::size_t place, const void* function, void* params) {
#if defined(_M_IX86)
        using Function = void(__thiscall*)(const void*, const void*, void*);
#else
        using Function = void (*)(const void*, const void*, void*);
#endif
        __try {
            (*static_cast<Function* const*>(object))[place](object, function, params);
            return true;
        } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
            return false;
        }
    }

    // What a call gave back stays for as long as anything refers to it. Arrays and strings in it are never freed.
    static Ref leave(const Call& call) {
        Ref out;
        out.object = out.id = call.memory.data();
        out.cls = call.function;
        out.held = call.memory.share();
        return out;
    }

    // ---- monitored calls ----
    // Functions behind those of C++ are caught by replacing the pointer that each UFunction has to its own. All others are
    // byte code, run by one interpreter, and told apart by the function its frame belongs to. Events that C++ code announces and
    // only Blueprints may answer are empty in the class that has them, and the interpreter never sees them. They are caught where
    // C++ code runs any function, ProcessEvent(UFunction*, void* params), together with the answers of all Blueprints. That is
    // a virtual function, and the one of Actor drops empty events itself, so the one of the class that has the event is hooked.
    struct Plan {
        const void* function{};
        const void* owner{};  // class
        std::vector<const void*> params;
        const void* result{};
        bool native{}, instance{};
        bool event{};  // the hook is that of ProcessEvent, whose arguments take the places of Stack and Result
        hook::Point point;
        // To find it again after it was unloaded:
        ClassInfo cls;
        std::string method, condition;
        Name name;
    };
    struct Known {
        Name name;
        const void* outer{};
        ClassInfo info;
    };
    struct Look {
        std::size_t at = 0;
        std::unordered_map<const void*, bool> kinds;  // whether objects of this class are classes
        std::vector<const void*> found;
    };
    struct Catalog {
        std::size_t asked = 0, at = 0;
        std::vector<Assets> lists;
        std::map<std::string, ClassInfo> found;  // by path
    };

    // The value of an argument: a place in memory, which `keep` owns if it was made for this, or a text that is only known as such.
    struct Source {
        Bytes at{};
        std::shared_ptr<void> keep;
        std::optional<std::string> text;
        const void* type{};  // the property it comes from, if any
        explicit operator bool() const { return at || text; }
    };

    static const void* running(const hook::Frame& f) { return *reinterpret_cast<const void* const*>(stack_of(f) + unreal::kNode); }
    static Bytes stack_of(const hook::Frame& f) { return *static_cast<const Bytes*>(f.argument(unreal::Stack)); }
    static const void* context_of(const hook::Frame& f) { return *static_cast<const void* const*>(f.argument(unreal::Context)); }
    static Bytes result_of(const hook::Frame& f) { return *static_cast<const Bytes*>(f.argument(unreal::Result)); }
    Bytes result_of(const Plan& plan, const hook::Frame& f) const {  // the parameters and the result of an event lie together
        const Bytes at = result_of(f);
        return plan.event && plan.result && at ? at + load<std::int32_t>(plan.result, l_.offset) : at;
    }
    // The event that a call of ProcessEvent is about: the function of a Blueprint has the one it replaces as its base.
    static const void* event_of(const hook::Frame& f) { return first_of(stack_of(f)); }
    static const void* first_of(const void* function) {
        for (int depth = 0; function && depth < 64; ++depth) {
            const void* base = load<const void*>(function, g_super);
            if (!base) break;
            function = base;
        }
        return function;
    }

    std::string make_plan(const MethodInfo& method, Plan& p) {
        if (!is_listed(method.handle) || class_of(method.handle) != t_.function_class) return gone();
        p.function = method.handle;
        p.owner = load<const void*>(p.function, unreal::Layout::outer);
        p.native = load<std::uint32_t>(p.function, l_.function_flags) & kNative;
        p.instance = !method.is_static;
        p.params = params_of(p.function);
        for (const void* q : properties(p.function, false))
            if (flags_of(q) & kReturn) p.result = q;
        if (!l_.interpreter) return tr("Functions cannot be monitored in this game", "这个游戏里无法监听函数");
        if (p.native) {
            p.point = const_cast<std::uint8_t*>(static_cast<Bytes>(p.function)) + l_.code;
            p.point.pointer = true;
        } else if (load<std::int32_t>(p.function, l_.struct_size + 8 + P) <= 0) {  // UStruct::Script
            const void* first = first_of(p.function);
            const void* object = l_.process_event ? default_of(load<const void*>(first, unreal::Layout::outer)) : nullptr;
            if (!object || !(load<std::uint32_t>(first, l_.function_flags) & kBlueprintEvent) || load<std::int32_t>(first, l_.struct_size + 8 + P) > 0)
                return tr("This function is empty here; monitor the one of the class that implements it", "这个函数在这个类里是空的，请监听实现了它的那个类里的同名函数");
            p.event = true;
            p.point = load<void* const*>(object)[l_.process_event];
            p.point.key_of = event_of;
            p.point.key = first;
        } else {
            p.point = l_.interpreter;
            p.point.key_of = running;
            p.point.key = p.function;
        }
        return {};
    }
    static hook::Signature relay_signature() { return {std::vector<hook::Shape>(unreal::Slots), false, {}}; }

    // Where FFrame has PreviousFrame, which FOutParmRec* OutParms follows. A member was added before them in 5.x.
    std::size_t previous_offset(Bytes stack) const {
        if (const std::size_t known = previous_) return known;
        for (const std::size_t at : {unreal::kLocals + 3 * P + (P == 8 ? 48 : 44), unreal::kLocals + 4 * P + (P == 8 ? 48 : 44)}) {
            const auto frame = load<const void*>(stack, at);
            const auto out = load<const void*>(stack, at + P);
            if (frame && !is_function(load<const void*>(frame, unreal::kNode))) continue;
            if (out && !is_param(load<const void*>(out))) continue;
            if (frame || out) previous_ = at;  // two nulls prove nothing
            return at;
        }
        return 0;
    }
    bool is_function(const void* o) const { return is_listed(o) && derives(class_of(o), t_.function_class); }
    bool is_param(const void* p) const { return is_property_at(p) && (flags_of(p) & kParam); }
    // Byte code is decoded without asking the engine, so what should be a property may be anything.
    bool is_property_at(const void* p) const {
        return p && (l_.fields ? kind(p) != Kind::Unknown : is_listed(p) && derives(class_of(p), t_.property_class));
    }

    // Parameters that a function may write to are references to variables elsewhere.
    Bytes out_place(Bytes stack, const void* param) const {
        const std::size_t previous = previous_offset(stack);
        if (!previous) return nullptr;
        const void* record = load<const void*>(stack, previous + P);  // { property, address, next }
        for (int n = 0; record && n < 64; ++n, record = load<const void*>(record, 2 * P))
            if (load<const void*>(record) == param) return load<Bytes>(record, P);
        return nullptr;
    }

    // The arguments, up to the one with the index `last`.
    std::vector<Source> arguments(const Plan& plan, const hook::Frame& f, std::size_t last = SIZE_MAX) const {
        std::vector<Source> out(plan.params.size());
        const Bytes stack = stack_of(f);
        const std::size_t count = last < out.size() ? last + 1 : out.size();
        if (plan.event) {
            const Bytes given = result_of(f);
            for (std::size_t i = 0; given && i < count; ++i) out[i].at = given + load<std::int32_t>(plan.params[i], l_.offset);
            return out;
        }
        Bytes code = *static_cast<const Bytes*>(f.argument(unreal::Code));
        if (plan.native && code) {  // called by a Blueprint: the function itself evaluates its arguments, as it goes
            for (std::size_t i = 0; i < count; ++i)
                if (!evaluate(code, stack, load<const void*>(stack, unreal::kObject), plan.params[i], out[i])) {
                    out[i] = {};
                    break;  // where the next one begins is not known
                }
            return out;
        }
        const Bytes locals = load<Bytes>(stack, unreal::kLocals);
        for (std::size_t i = 0; i < count; ++i) {
            const void* p = plan.params[i];
            if (flags_of(p) & kOut) out[i].at = out_place(stack, p);
            else if (locals) out[i].at = locals + load<std::int32_t>(p, l_.offset);
        }
        return out;
    }

    // Finds the value of an expression without running anything: variables, constants and members of them, which is what most
    // arguments are. False for others, and then `code` is of no use. An `out` that stays empty has a value that cannot be told.
    bool evaluate(Bytes& code, Bytes stack, const void* self, const void* wanted, Source& out, int depth = 0) const {
        if (depth > 8) return false;
        const auto take = [&]<class T>(T) {
            const T v = load<T>(code);
            code += sizeof(T);
            return v;
        };
        const auto pointer = [&] { return reinterpret_cast<const void*>(static_cast<std::uintptr_t>(take(std::uint64_t{}))); };  // of this size on x86 as well
        const auto constant = [&](const void* data, std::size_t size) {
            Memory memory(std::max<std::size_t>(size, wanted ? size_of(wanted) : 0));
            std::memcpy(memory.data(), data, size);
            out.at = memory.data();
            out.keep = memory.share();
            return true;
        };
        const auto inlined = [&](std::size_t size) {  // written into the code
            std::uint8_t bytes[64]{};
            if (!unreal::copy(code, bytes, size)) return false;
            code += size;
            return constant(bytes, size);
        };
        const auto variable = [&](auto&& place) {
            const void* p = pointer();
            if (!is_property_at(p)) return false;
            out.at = place(p);
            out.type = p;
            return true;
        };
        const auto member_of = [&](const void* base) {
            return [this, base](const void* p) { return base ? static_cast<Bytes>(base) + load<std::int32_t>(p, l_.offset) : nullptr; };
        };
        const auto boolean = [&](bool value) {
            Memory memory(16);
            if (wanted && kind(wanted) == Kind::Bool) put_bool(wanted, memory.data(), value);
            else memory.data()[0] = value;
            out.at = memory.data();
            out.keep = memory.share();
            return true;
        };
        const auto object = [&](const void* o) { return constant(&o, sizeof(o)); };
        const auto string = [&](bool wide) {
            struct Text { struct { const wchar_t* data; std::int32_t count, most; } string; std::wstring text; };
            auto made = std::make_shared<Text>();
            for (std::size_t n = 0; n < 100000; ++n) {
                const wchar_t c = wide ? take(wchar_t{}) : static_cast<wchar_t>(take(std::uint8_t{}));
                if (!c) break;
                made->text += c;
            }
            const auto count = static_cast<std::int32_t>(made->text.size() + 1);
            made->string = {made->text.c_str(), count, count};
            out.at = reinterpret_cast<Bytes>(&made->string);
            out.keep = made;
            return true;
        };
        const std::size_t real = l_.large ? 8 : 4;
        switch (take(std::uint8_t{})) {  // EExprToken
            case 0x00: return variable(member_of(load<const void*>(stack, unreal::kLocals)));
            case 0x01: return variable(member_of(self));
            case 0x48: return variable([&](const void* p) { return out_place(stack, p); });  // a parameter of the caller
            case 0x17: return object(self);
            case 0x19: case 0x1A: {  // a member of another object
                Source of;
                if (!evaluate(code, stack, self, nullptr, of, depth + 1)) return false;
                code += 4 + 8;  // how much to skip if that is null, and what then to clear
                return evaluate(code, stack, of.at ? load<const void*>(of.at) : nullptr, wanted, out, depth + 1);
            }
            case 0x1D: return inlined(4);
            case 0x1E: return inlined(4);
            case 0x1F: return string(false);
            case 0x34: return string(true);
            case 0x20: return object(pointer());
            case 0x21: {  // FScriptName: index, index for display, number
                const Name name{take(std::int32_t{}), (take(std::int32_t{}), take(std::int32_t{}))};
                return constant(&name, sizeof(name));
            }
            case 0x22: case 0x23: return inlined(3 * real);
            case 0x24: case 0x2C: return inlined(1);
            case 0x25: case 0x26: {
                const std::int32_t v = code[-1] - 0x25;
                return constant(&v, sizeof(v));
            }
            case 0x27: return boolean(true);
            case 0x28: return boolean(false);
            case 0x29: {  // a text: how it was written, and strings
                const int form = take(std::uint8_t{});
                const int strings = form == 1 ? 3 : form == 2 || form == 3 ? 1 : form == 4 ? 2 : 0;
                if (form > 4 && form != 255) return false;
                if (form == 4) code += 8;
                out.text.emplace();
                for (int i = 0; i < strings; ++i) {
                    Source part;
                    const int op = load<std::uint8_t>(code);
                    if ((op != 0x1F && op != 0x34) || !evaluate(code, stack, self, nullptr, part, depth + 1)) return false;
                    if (i == (form == 4 ? 1 : 0)) out.text = text_at(part.at);
                }
                if (form == 4) out.text = "<" + *out.text + ">";
                return true;
            }
            case 0x2A: case 0x2D: {
                const void* none[2]{};
                return constant(none, sizeof(none));
            }
            case 0x2F: {
                const void* structure = pointer();
                const auto size = take(std::int32_t{});
                if (!is_struct(structure) || load<const void*>(structure, l_.super) || size <= 0 || size > 4096) return false;
                Memory memory(static_cast<std::size_t>(size));
                for (const void* m : properties(structure)) {
                    if (load<std::uint8_t>(code) == 0x30) break;
                    const auto offset = load<std::int32_t>(m, l_.offset), bytes = size_of(m);
                    Source part;
                    if (dim(m) != 1 || offset < 0 || bytes < 0 || offset + bytes > size || !evaluate(code, stack, self, m, part, depth + 1)) return false;
                    if (kind(m) == Kind::Bool) put_bool(m, memory.data() + offset, part.at && bool_at(m, part.at));
                    else if (part.at && part.keep && kind(m) == Kind::Str) return false;  // it would outlive its text
                    else if (part.at) unreal::copy(part.at, memory.data() + offset, static_cast<std::size_t>(bytes));
                }
                if (take(std::uint8_t{}) != 0x30) return false;
                out.at = memory.data();
                out.keep = memory.share();
                return true;
            }
            case 0x35: case 0x36: return inlined(8);
            case 0x37: return l_.large && inlined(8);
            case 0x38: {  // between float and double, since 5.0
                const int how = take(std::uint8_t{});
                Source from;
                if (!l_.large || (how != 3 && how != 4) || !evaluate(code, stack, self, nullptr, from, depth + 1)) return false;
                if (!from.at) return true;
                const auto narrow = static_cast<float>(load<double>(from.at));
                const double broad = load<float>(from.at);
                return how == 3 ? constant(&narrow, sizeof(narrow)) : constant(&broad, sizeof(broad));
            }
            case 0x42: {  // of a struct
                const void* p = pointer();
                Source of;
                if (!is_property_at(p) || !evaluate(code, stack, self, nullptr, of, depth + 1)) return false;
                out.at = of.at ? of.at + load<std::int32_t>(p, l_.offset) : nullptr;
                out.keep = of.keep;
                out.type = p;
                return true;
            }
            case 0x51: return evaluate(code, stack, self, wanted, out, depth + 1);  // the object behind an interface
            case 0x6B: {  // an element of an array
                Source array, index;
                if (!evaluate(code, stack, self, nullptr, array, depth + 1) || !evaluate(code, stack, self, nullptr, index, depth + 1)) return false;
                if (!array.at || !array.type || kind(array.type) != Kind::Array || !index.at) return true;
                const Element e = element({Place::Items, array.type, array.at}, load<std::int32_t>(index.at));
                out.at = e.at, out.type = e.property;
                return true;
            }
            default: return false;
        }
    }

    // Blueprints tell who called them. C++ does not.
    Monitor::Target message_target() const {
        Monitor::Target t;
        t.key = l_.message;
        t.address = l_.message;
        t.signature.args.assign(4, hook::Shape{});  // the last one is a name, which takes two places on x86
        t.enter = [](const hook::Frame& f, LogEntry& e) {
            const auto verbosity = *static_cast<const std::uint8_t*>(f.argument(1));  // fatal, error, warning
            e.kind = verbosity <= 2 ? LogKind::Error : verbosity == 3 ? LogKind::Warning : LogKind::Info;
            std::string text = plain_text(*static_cast<const wchar_t* const*>(f.argument(0)));
            e.text = text.empty() ? "…" : std::move(text);
        };
        return t;
    }
    Monitor::Target exception_target() const {
        Monitor::Target t;
        t.key = l_.exception;
        t.address = l_.exception;
        t.signature.args.assign(3, hook::Shape{});
        if (l_.exception_list) {
            t.signature.args.emplace_back();
            t.detour = unreal::member_relay();
            t.hidden = [list = l_.exception_list](const hook::Frame& f) { return *static_cast<const void* const*>(f.argument(3)) != list; };
        }
        t.enter = [this](const hook::Frame& f, LogEntry& e) {
            const auto* self = *static_cast<const void* const*>(f.argument(0));
            const Bytes frame = *static_cast<const Bytes*>(f.argument(1)), info = *static_cast<const Bytes*>(f.argument(2));
            const auto type = load<std::uint8_t>(info);  // none before 3 is an error, but a place to stop at
            e.kind = type >= 3 ? LogKind::Error : LogKind::Info;
            std::string text = localized(load<Bytes>(info, P));
            if (type == 3 && (text.empty() || text == "…"))  // it names what was to be read, which the frame remembers
                if (const auto* p = load<const void*>(frame, unreal::kLocals + P); p && field_class_name(p).ends_with("Property")) text = "Accessed None trying to read property " + field_name(p);
            if (text.empty() || text == "…") text = type == 3 ? "Accessed None" : type == 4 ? "Infinite loop" : tr("Error in a Blueprint", "蓝图运行错误");
            e.stack = functions_from(frame, previous_offset(frame));
            e.caller = e.stack->front();
            e.text = std::move(text);
            if (!is_listed(self)) return;
            e.values.push_back({"this", cut(describe_object(self)), ref_to(self)});
            e.self = self;
            e.self_class = const_cast<void*>(class_of(self));
        };
        return t;
    }
    static std::string plain_text(const wchar_t* from) {
        std::wstring wide;
        for (wchar_t c; wide.size() < kMaxText && unreal::copy(from + wide.size(), &c, sizeof(c)) && c;) wide += c;
        std::string out(WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr), '\0');
        WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), static_cast<int>(out.size()), nullptr, nullptr);
        return out;
    }

    std::shared_ptr<const std::vector<std::string>> callers(const Plan& plan, const hook::Frame& f) const {
        if (plan.event) return functions_from(nullptr, 0);
        Bytes frame = stack_of(f);
        const std::size_t previous = previous_offset(frame);
        const bool own = !plan.native || !*static_cast<const Bytes*>(f.argument(unreal::Code));  // the frame is that of the call itself
        if (own) frame = previous ? load<Bytes>(frame, previous) : nullptr;
        return functions_from(frame, previous);
    }
    // The function of a stack frame, its caller and so on.
    std::shared_ptr<const std::vector<std::string>> functions_from(Bytes frame, std::size_t previous) const {
        auto out = std::make_shared<std::vector<std::string>>();
        for (int depth = 0; frame && depth < 32; ++depth, frame = previous ? load<Bytes>(frame, previous) : nullptr) {
            const void* function = load<const void*>(frame, unreal::kNode);
            if (!is_function(function)) break;
            out->push_back(name_of(load<const void*>(function, unreal::Layout::outer)) + "." + name_of(function));
        }
        out->push_back(tr("C++ code of the game", "游戏的 C++ 代码"));
        return out;
    }

    static std::string cut(std::string text) {
        if (text.size() <= kMaxCallText) return text;
        std::size_t end = kMaxCallText;
        while (end && (text[end] & 0xC0) == 0x80) --end;  // not inside a character
        return text.substr(0, end) + "…";
    }

    LogEntry::Value shown(const void* p, const Source& from) const {
        LogEntry::Value v;
        v.name = field_name(p);
        v.text = from.text ? cut(*from.text) : from.at ? cut(format(p, from.at, false)) : "…";
        if (const void* o = from.at && kind(p) != Kind::Delegate ? object_at(p, from.at) : nullptr) v.ref = ref_to(o);
        return v;
    }

    void describe_call(const Plan& plan, const hook::Frame& f, LogEntry& e) const {
        if (const void* self = context_of(f); plan.instance && is_listed(self)) {
            e.values.push_back({"this", cut(describe_object(self)), ref_to(self)});
            e.self = self;
            e.self_class = const_cast<void*>(class_of(self));
        }
        const auto from = arguments(plan, f);
        std::string list;
        for (std::size_t i = 0; i < from.size(); ++i) {
            if (pass_of(plan.params[i]) == ParamInfo::Out) continue;  // nothing yet
            e.values.push_back(shown(plan.params[i], from[i]));
            list += (list.empty() ? "" : ", ") + e.values.back().text;
        }
        e.text += "(" + list + ")";
        e.stack = callers(plan, f);
        e.caller = e.stack->front();
    }

    void describe_return(const Plan& plan, const hook::Frame& f, LogEntry& e) const {
        if (plan.result) {
            Source from;
            from.at = result_of(plan, f);
            e.values.push_back(shown(plan.result, from));
            e.values.back().name = tr("returned", "返回值");
            e.text += " = " + e.values.back().text;
        }
        const auto from = arguments(plan, f);
        bool first = !plan.result;
        for (std::size_t i = 0; i < from.size(); ++i) {
            const auto pass = pass_of(plan.params[i]);
            if (pass != ParamInfo::Out && pass != ParamInfo::Ref) continue;
            e.values.push_back(shown(plan.params[i], from[i]));
            auto& v = e.values.back();
            e.text += (std::exchange(first, false) ? " = " : ", ") + v.name + " " + v.text;
            v.name += tr(", afterwards", "（调用后）");
        }
    }

    // What a name in a condition stands for: a parameter, `this` or `return`, and members of these.
    bool resolve_name(const Plan& plan, const std::string& path, Condition::Variable& out, std::string& error) const {
        std::vector<std::string> parts(1);
        for (const char c : path)
            if (c == '.') parts.emplace_back();
            else parts.back() += c;
        enum { Self, Argument, Result } root = Argument;
        std::size_t index = 0;
        const void* p = nullptr;     // the property that the path has come to
        const void* cls = nullptr;   // or, for `this`, a class
        for (std::size_t i = 0; i < plan.params.size() && !p; ++i)
            if (field_name(plan.params[i]) == parts[0]) index = i, p = plan.params[i];
        if (!p && parts[0] == "this" && plan.instance) root = Self, cls = plan.owner;
        if (!p && parts[0] == "return" && plan.result) root = Result, p = plan.result;
        if (!p && !cls) {
            error = tr("No such parameter: ", "没有这个参数：") + parts[0];
            return false;
        }
        const bool changes = root == Argument && pass_of(p) == ParamInfo::Out;
        struct Member { bool object; std::int32_t offset; };
        std::vector<Member> way;
        for (std::size_t i = 1; i < parts.size(); ++i) {
            const Kind k = p ? kind(p) : Kind::Object;
            const void* of = cls ? cls : k == Kind::Object || k == Kind::Struct ? detail(p) : nullptr;
            const void* found = nullptr;
            for (const void* m : of ? properties(of) : std::vector<const void*>())
                if (!found && field_name(m) == parts[i]) found = m;
            if (!found) {
                error = (cls ? name_of(cls) : type_name(p)) + tr(" has no field ", " 没有字段 ") + parts[i];
                return false;
            }
            way.push_back({!cls && k == Kind::Object, load<std::int32_t>(found, l_.offset)});  // `this` is the object already
            p = found, cls = nullptr;
        }
        using Type = Condition::Type;
        const Kind k = p ? kind(p) : Kind::Object;
        if (k == Kind::Bool) out.type = Type::Bool;
        else if (const void* names = p ? enum_of(p) : nullptr) {
            out.type = Type::Enum;
            out.member = [this, names](const std::string& name) { return enum_value(names, name); };
        } else if (is_number(k)) out.type = Type::Number;
        else if (k == Kind::Str || k == Kind::Name || k == Kind::Text) out.type = Type::Text;
        else if (k == Kind::Object || k == Kind::Class || k == Kind::Interface || k == Kind::Weak) out.type = Type::Object;
        else if (k == Kind::Struct) {
            std::string fields;
            for (const void* m : properties(detail(p))) fields += (fields.empty() ? "" : ", ") + path + "." + field_name(m);
            error = path + tr(" has several values; choose one: ", " 包含多个值，请选其中一个：") + fields;
            return false;
        } else {
            error = path + tr(" cannot be compared", " 不能用来比较");
            return false;
        }
        out.late = root == Result || changes;
        out.read = [this, plan, root, index, way, p, k](const hook::Frame& f) -> Scalar {
            Source from;
            if (root == Self) from.at = static_cast<Bytes>(context_of(f));
            else if (root == Result) from.at = result_of(plan, f);
            else from = arguments(plan, f, index)[index];
            if (from.text) return Scalar::of(*from.text);
            Bytes at = from.at;
            for (const Member& m : way) {
                if (at && m.object) at = load<Bytes>(at);
                if (!at) return {};
                at += m.offset;
            }
            if (!at) return {};
            if (!p) return Scalar::of(static_cast<const void*>(at));
            switch (k) {
                case Kind::Bool: return Scalar::of(bool_at(p, at));
                case Kind::F64: return Scalar::of(load<double>(at));
                case Kind::F32: {  // as the panel shows it: a float of 0.1 is equal to 0.1, not to 0.10000000149
                    const std::string text = number(load<float>(at));
                    double v = 0;
                    std::from_chars(text.data(), text.data() + text.size(), v);
                    return Scalar::of(v);
                }
                case Kind::U64: {
                    const auto v = load<std::uint64_t>(at);
                    return std::in_range<std::int64_t>(v) ? Scalar::of(static_cast<std::int64_t>(v)) : Scalar::of(static_cast<double>(v));
                }
                case Kind::Str: case Kind::Name: case Kind::Text: return Scalar::of(format(p, at, true));
                case Kind::Object: case Kind::Class: case Kind::Interface: case Kind::Weak: return Scalar::of(object_at(p, at));
                default: return Scalar::of(whole(p, at));
            }
        };
        return true;
    }

    // Passes the calls of one function to a script.
    struct End final : hook::Hub::Listener {
        UnrealRuntime* runtime{};
        const Observed* of{};
        void enter(const hook::Frame&) override { runtime->ended(of); }
        void leave(const hook::Frame&) override {}
    };
    struct Observed final : hook::Hub::Listener {
        UnrealRuntime* runtime{};
        Plan plan;
        std::shared_ptr<CallObserver> observer;
        std::shared_ptr<End> end;
        void enter(const hook::Frame& f) override { ObservedCall call(*runtime, plan, f); observer->enter(call); }
        void leave(const hook::Frame& f) override { ObservedCall call(*runtime, plan, f); observer->leave(call); }
    };

    class ObservedCall final : public lens::Call {
    public:
        ObservedCall(UnrealRuntime& rt, const Plan& plan, const hook::Frame& frame) : rt_(rt), p_(plan), f_(frame), args_(rt.arguments(plan, frame)) {}
        // Containers are only lent, for as long as the call runs.
        ~ObservedCall() override {
            if (lent_) std::memset(lent_->data(), 0, rt_.size_of_frame(p_.function));
        }
        const void* id() const override { return f_.slots; }
        bool has_self() const override { return p_.instance; }
        std::size_t argument_count() const override { return p_.params.size(); }
        bool returns() const override { return p_.result != nullptr; }
        Value self() override {
            const void* o = context_of(f_);
            return rt_.is_listed(o) ? rt_.object_value(o) : Value{};
        }
        Value argument(std::size_t i) override { return args_[i].text ? Value::of(*args_[i].text) : value(p_.params[i], args_[i].at); }
        Value result() override { return value(p_.result, rt_.result_of(p_, f_)); }
        std::string set_self(const Value&) override { return tr("The object of a call cannot be replaced", "不能替换调用所在的对象"); }
        std::string set_argument(std::size_t i, const Value& v) override {
            if (p_.native && *static_cast<const Bytes*>(f_.argument(unreal::Code)))
                return tr("The arguments a Blueprint gives to a C++ function cannot be changed", "蓝图调用 C++ 函数时传的参数不能修改");
            if (!args_[i].at) return tr("This reference points nowhere", "这个引用没有指向任何变量");
            return rt_.assign({p_.params[i], args_[i].at, false, {}}, v);
        }
        std::string set_result(const Value& v) override {
            const Bytes at = rt_.result_of(p_, f_);
            return at ? rt_.assign({p_.result, at, false, {}}, v) : tr("Nobody uses the result of this call", "这次调用的返回值没有人使用");
        }

    private:
        Value value(const void* p, Bytes at) {
            if (!at) return {};
            const auto offset = load<std::int32_t>(p, rt_.l_.offset);
            const auto size = static_cast<std::size_t>(rt_.size_of(p)) * static_cast<std::size_t>(std::max(rt_.dim(p), 1));
            if (!lent_) lent_.emplace(rt_.size_of_frame(p_.function));
            if (offset < 0 || offset + size > rt_.size_of_frame(p_.function) || !unreal::copy(at, lent_->data() + offset, size)) return {};
            Ref owner;
            owner.object = owner.id = lent_->data();
            owner.cls = p_.function;
            owner.held = lent_->share();
            return rt_.read_value(p, lent_->data() + offset, false, owner, {p, 0});
        }
        UnrealRuntime& rt_;
        const Plan& p_;
        const hook::Frame& f_;
        std::vector<Source> args_;
        std::optional<Memory> lent_;
    };

    // Passes an event to a script.
    struct Heard final : hook::Hub::Listener {
        UnrealRuntime* runtime{};
        Plan plan;  // `function` is the signature of the event
        std::shared_ptr<CallObserver> observer;
        Ref object;
        const void *property{}, *ear{};
        void enter(const hook::Frame& f) override {
            if (context_of(f) != ear) return;
            ObservedCall call(*runtime, plan, f);
            observer->enter(call);
        }
        void leave(const hook::Frame&) override {}
    };

    std::string find_ears() {
        if (!ears_.empty()) return {};
        for (const void* f : functions(t_.object_class))
            if (name_of(f) == "ExecuteUbergraph") nothing_ = f;
        const void* plain = default_of(t_.object_class);
        const std::string failed = tr("Events cannot be used in this game", "这个游戏里无法使用事件");
        if (!nothing_ || !plain || load<std::uint32_t>(nothing_, l_.function_flags) & kNative || load<std::int32_t>(nothing_, l_.struct_size + 8 + P)) return failed;
        const void* runs = load<void* const*>(plain)[l_.process_event];
        // The default objects of classes in C++. Those of Blueprints can be unloaded, and have an ExecuteUbergraph of their own.
        for (std::size_t i = 0, n = t_.object_count(); i < n; ++i) {
            const void* o = t_.object(i);
            if (!o || !(load<std::uint32_t>(o, unreal::Layout::flags) & kDefaultObject) || is_destroyed(o) || load<void* const*>(o)[l_.process_event] != runs) continue;
            const void* package = load<const void*>(class_of(o), unreal::Layout::outer);
            if (package && name_of(package).starts_with("/Script/")) ears_.push_back(o);
        }
        return ears_.empty() ? failed : "";
    }

    // There are several kinds of events, and only the engine can change their lists. Blueprints do it with an instruction, so
    // the empty function gets one for a moment.
    std::string change_event(const Heard& h, bool add) {
        std::vector<std::uint8_t> code;
        const auto put = [&](const auto& v) {
            const auto* from = reinterpret_cast<const std::uint8_t*>(&v);
            code.insert(code.end(), from, from + sizeof(v));
        };
        const auto op = [&](int token) { code.push_back(static_cast<std::uint8_t>(token)); };
        const auto pointer = [&](const void* p) { put(static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(p))); };  // on x86 as well
        const auto name = load<Name>(nothing_, unreal::Layout::name);
        op(add ? 0x5C : 0x62);                             // add to, or remove from
        op(0x19), op(0x20), pointer(h.object.object);      // of this object
        put(std::uint32_t{9}), pointer(h.property);        // (what to skip if it were null)
        op(0x01), pointer(h.property);                     // this variable
        op(0x4B), put(name.index), put(name.index), put(name.number);  // the function of this name, of the object that runs this
        op(0x04), op(0x0B), op(0x53);                      // return nothing
        struct Script { const void* data; std::int32_t count, most; } before{}, ours{code.data(), static_cast<std::int32_t>(code.size()), static_cast<std::int32_t>(code.size())};
        std::uint8_t* place = const_cast<std::uint8_t*>(static_cast<Bytes>(nothing_)) + l_.struct_size + 8;
        const std::string failed = tr("The engine did not change the event", "引擎没有修改这个事件");
        if (!unreal::copy(place, &before, P + 8) || before.count) return failed;
        const hook::Hub::Quiet guard;  // this is not a call of the game
        if (!unreal::copy(&ours, place, P + 8)) return failed;
        std::string error = run(frame(h.ear, nothing_));
        unreal::copy(&before, place, P + 8);
        if (!error.empty() || !add) return error;
        const Bytes at = member_at(h.object.object, h.property);
        if (kind(h.property) == Kind::Sparse) return load<std::uint8_t>(at) ? "" : failed;
        for (std::int32_t i = 0, n = sane(load<std::int32_t>(at, P)); i < n; ++i)
            if (weak(load<Bytes>(at) + static_cast<std::size_t>(i) * 16) == h.ear) return {};
        return failed;
    }

    unreal::Tables t_;
    const void *soft_path_{}, *interface_class_{};
    std::size_t interfaces_{};  // UClass: what it implements; 0 if not found
    const void *level_class_{}, *root_{}, *attached_{}, *hidden_{}, *owning_world_{};  // Level, and members of Actor, SceneComponent and Level
    // Monitored calls may come from any thread.
    mutable std::recursive_mutex caches_;
    mutable std::shared_mutex kinds_mutex_;
    mutable std::atomic<std::size_t> previous_{0};
    std::unordered_map<const void*, const void*> defaults_;            // the default object of a class
    std::map<std::string, std::pair<const void*, const void*>> makers_;  // engine functions and the objects to call them on
    mutable std::unordered_map<const void*, bool> editable_;
    const unreal::Layout l_;
    const std::string name_;
    mutable std::unordered_map<const void*, Kind> kinds_;
    mutable std::unordered_map<const void*, bool> plain_;
    std::set<std::pair<const void*, std::vector<Step>>> parts_;
    std::unordered_map<Handle, Plan> plans_;
    std::vector<Plan> away_;                         // monitored until they were unloaded
    std::unordered_map<const void*, Known> known_;  // classes
    Look look_;
    Catalog catalog_;
    ObjectPtr registry_;
    std::map<std::string, Assets> files_;  // what the registry gave for each kind
    void* blank_[2][128]{};  // as described there: neither has a class, a base or members
    const Handle delegates_ = blank_[0], mounting_ = blank_[1];  // stand for FCoreDelegates and its MountPak
    unreal::PakMount mount_;
    std::set<std::wstring> mounted_;
    mutable std::mutex owned_mutex_;
    mutable std::unordered_map<const void*, std::vector<const void*>> owned_;  // components by actor
    mutable ULONGLONG owned_until_ = 0;
    std::atomic<std::shared_ptr<const InstanceFilter>> filter_;
    std::atomic<bool> filtering_{false};
    std::mutex observed_mutex_;
    std::vector<std::shared_ptr<Observed>> observed_;
    std::vector<std::shared_ptr<Heard>> heard_, unheard_;  // the latter are still in the lists of the game
    const void* nothing_{};                                // the empty function that events call, of these objects
    std::vector<const void*> ears_;
    hook::Hub hub_;
    Monitor monitor_{hub_};
};

}  // namespace

std::unique_ptr<IRuntime> create_unreal_runtime(std::string& error) {
    if (!unreal::is_unreal()) return nullptr;
    unreal::Tables tables;
    error = tables.find();
    return error.empty() ? std::make_unique<UnrealRuntime>(std::move(tables)) : nullptr;
}

}  // namespace lens
