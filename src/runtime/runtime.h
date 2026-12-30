#pragma once
#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "runtime/instance_filter.h"
#include "runtime/value.h"

// Engine-neutral view of a game's objects. The UI and scripting layers only talk to this interface.
// The backends for Unity, IL2CPP and Mono, share most of their code; see runtime/managed_runtime.h.
// The one for Unreal is runtime/unreal_runtime.cpp.
//
// Threading: every IRuntime call must run on the game's main thread (see agent/main_thread.h).
// Returned structs are plain snapshots and may be used from any thread.
namespace lens {

using Handle = void*;

// Weak reference to a managed object: it never keeps the object alive and turns
// null once the object is collected. Only those inside a Value are strong.
// Safe to copy and destroy on any thread.
class ObjectRef {
public:
    virtual ~ObjectRef() = default;
    // Tells objects apart. Stays the same after the object is collected, when a new object may get it.
    virtual const void* identity() const = 0;
    // Of two with the same identity, whether they stand for the same object.
    virtual bool is_same(const ObjectRef& other) const { return identity() == other.identity(); }
};
using ObjectPtr = std::shared_ptr<ObjectRef>;

struct ClassInfo {
    Handle handle{};
    std::string name_space;
    std::string name;
    std::string image;
    std::string path{};  // only of a class that is not loaded, which has no handle: what the engine loads it by
    std::string full_name() const { return name_space.empty() ? name : name_space + "." + name; }
};

struct FieldInfo {
    Handle handle{};
    std::string name;
    std::string type;
    std::uint32_t offset{};  // of an array element, which has no handle: its index
    bool is_static{};
    bool is_literal{};
};

struct ParamInfo {
    enum Pass { ByValue, In, Ref, Out };  // In is a reference the method only reads
    std::string name;
    std::string type;
    Pass pass = ByValue;
};

struct MethodInfo {
    Handle handle{};
    bool has_code{};  // false when the method has no body, or cannot be run as it is
    void* address{};  // native entry point; null if there is none, or none yet: Mono compiles a method on its first call
    std::string name;
    std::string return_type;
    std::vector<ParamInfo> params;
    bool is_static{};
    // How many arguments a caller gives, and how many parameters give something back.
    std::size_t given() const {
        std::size_t n = 0;
        for (const auto& p : params) n += p.pass != ParamInfo::Out;
        return n;
    }
    std::size_t returned() const {
        std::size_t n = 0;
        for (const auto& p : params) n += p.pass == ParamInfo::Ref || p.pass == ParamInfo::Out;
        return n;
    }
};

struct MethodHit {
    ClassInfo cls;
    MethodInfo method;
};

struct FieldHit {
    ClassInfo cls;  // the one that declares the field
    FieldInfo field;
};

struct MemberSearch {
    std::string text;          // part of the name, any case
    std::string image;         // empty: all assemblies
    bool generated = false;    // include compiler-generated classes
    std::size_t limit = 1000;  // most hits to return
};

// How well a name matches a search: 0 exactly, 1 at its start, 2 further in, -1 not at all.
inline int match_rank(std::string_view name, std::string_view text) {
    const auto at = std::search(name.begin(), name.end(), text.begin(), text.end(),
                                [](unsigned char a, unsigned char b) { return std::tolower(a) == std::tolower(b); });
    if (at == name.end()) return -1;
    return at != name.begin() ? 2 : name.size() != text.size() ? 1 : 0;
}

struct MethodHits {
    std::vector<MethodHit> hits;  // exact names, then names that start with the text, then the rest; each by class name
    std::size_t total{};          // matches before the limit
};

struct FieldHits {
    std::vector<FieldHit> hits;  // in the same order
    std::size_t total{};
};

// What the user gives for an argument or a new value: text, or an object where the type is a class.
struct Argument {
    std::string text;
    ObjectPtr object;  // if set, `text` does not matter
    Argument() = default;
    Argument(std::string t) : text(std::move(t)) {}
    Argument(const char* t) : text(t) {}
    Argument(ObjectPtr o) : object(std::move(o)) {}
};

// One field, or one array element, of an inspected object.
struct Row {
    FieldInfo field;
    std::string text;
    ObjectPtr ref;  // set when the value is a non-null reference
    bool writable{};   // from text
    Handle accepts{};  // the class an object must have to be written here; null if none can be
};

// Reading one runs the game's code, so that is only done unasked for properties known to be harmless.
struct Property {
    Row row;  // `field` has just a name and a type; the rest is set once it was read
    Handle getter{}, setter{};
    bool automatic{};  // inspect() reads it
    bool read{};
    bool failed{};  // the text is the error
};

struct Component {
    std::string type;
    ObjectPtr object;
    std::string name{};  // empty where components have none of their own
};

struct ObjectView {
    bool alive{};
    bool destroyed{};  // the engine's half of a Unity object is gone, so only fields can be read
    ClassInfo cls;
    std::string label;
    std::vector<Row> rows;
    static constexpr std::size_t kPage = 200;  // most elements of an array in `rows`
    bool array{};
    std::size_t first{}, elements{};  // of an array: the index of the first row, and how many there are
    std::vector<Property> properties;  // automatic ones first
    std::vector<Component> components;  // of a GameObject or an actor
    bool placed{};  // can be found in the hierarchy
    std::string components_error;
};

struct Instance {
    ObjectPtr object;
    Handle cls{};  // may derive from the class that was asked for
    std::string label;
};

struct InvokeResult {
    bool ok{};
    std::string text;  // the return value, or the error
    ObjectPtr ref;
    std::vector<Row> outs;  // what the ref and out parameters hold afterwards
};

// Objects of the engine live on for a while after it has destroyed them. `Unity` stands for a live one in any engine.
enum class Life { Gone, Plain, Unity, Destroyed };

enum class LogKind { Call, Info, Warning, Error };
enum class LogSource { Call, Game, Script };

// One monitored call, or one message from the game or a script.
struct LogEntry {
    struct Value {
        std::string name, text;
        ObjectPtr ref;
    };
    std::uint64_t id{};    // in order of entry; entries arrive in order of completion
    std::uint64_t time{};  // FILETIME, UTC
    LogKind kind = LogKind::Call;
    LogSource source = LogSource::Call;
    int depth{};  // number of monitored calls around this one
    std::string text;
    const void* self{};         // identity of the object the method was called on, if any
    Handle self_class{};
    std::vector<Value> values;  // `this`, the arguments and the return value
    std::string caller;
    std::shared_ptr<const std::vector<std::string>> stack;  // the caller, its caller and so on; shared by calls from the same place
    std::uint32_t thread{};
    double milliseconds{};
};

struct WatchInfo {
    Handle method{};
    std::string label;
    std::uint64_t calls{};
    std::uint64_t skipped{};  // counted but not logged, because the method is called too often
    std::uint64_t unmatched{};  // calls that did not meet the condition
    std::string condition;      // see runtime/condition.h; empty if there is none
    std::string names;          // what a condition can refer to, for display
    int shared{};             // other methods with the same machine code, whose calls show up as well
};

// What a backend offers besides looking at objects.
struct Features {
    bool statics = true;  // classes have fields of their own
    bool calls = true;    // methods can be run
    bool monitor = true;  // and monitored
    bool frame = true;    // agent/scene.h can have the game draw a frame around an object
    bool actors = false;  // the hierarchy consists of placed()
    bool events = false;  // listen() works; elsewhere events are ordinary objects that scripts can use themselves
};

// One step of looking whether classes were loaded or unloaded.
struct ClassLook {
    bool done = false;     // has seen everything; the next step starts again
    bool changed = false;  // since the last time, and only then `classes` are all there are now
    std::vector<ClassInfo> classes;
};

// An actor in a level of an Unreal game.
struct Placed {
    ObjectPtr object;
    const void* parent{};  // the identity of the actor it is attached to
    std::string name;
    const void* level{};
    std::string level_name;
    bool main_level{};  // rather than one that was loaded into another
    bool hidden{};
};

// Something that an Unreal game has loaded from its files.
struct LoadedAsset {
    ObjectPtr object;
    Handle cls{};
    std::string path;  // "/Game/Props/Chair.Chair"
};

class IRuntime {
public:
    virtual ~IRuntime() = default;
    virtual const char* backend() const = 0;
    virtual Features features() const { return {}; }

    virtual std::vector<ClassInfo> classes() = 0;
    // Unreal games load and unload Blueprint classes along with levels. Takes about a millisecond.
    virtual ClassLook look_for_classes() { return {true, false, {}}; }
    // The Blueprint classes among the files of an Unreal game, loaded or not, without loading any. In small steps, too.
    // Each time it is done, a few megabytes stay behind, so once is enough.
    virtual ClassLook list_blueprints() { return {true, false, {}}; }
    virtual std::vector<MethodInfo> methods(const ClassInfo& cls) = 0;
    virtual MethodHits find_methods(const MemberSearch& search) = 0;
    virtual FieldHits find_fields(const MemberSearch& search) = 0;  // without constants
    virtual void* entry_point(const MethodInfo& method) { return method.address; }  // compiles the method if need be

    // Runs the class's static constructor if it has not run yet.
    virtual std::vector<Row> statics(const ClassInfo& cls) = 0;
    // Of an array, the page that starts at `first`, or the last one if there are fewer elements.
    virtual ObjectView inspect(const ObjectPtr& object, std::size_t first = 0) = 0;
    virtual Life life_of(const ObjectPtr& object) = 0;
    // Live Unity objects of this class. Other classes are reached through references.
    virtual std::vector<Instance> instances(const ClassInfo& cls, std::string& error) = 0;

    // `object` is null for static fields. Returns an empty string on success.
    virtual std::string write(const ObjectPtr& object, const FieldInfo& field, const Argument& value) = 0;
    // One row of statics() or inspect(). `object` is null for static fields.
    virtual Row read_field(const ObjectPtr& object, const FieldInfo& field, std::string& error) = 0;
    virtual Property read_property(const ObjectPtr& object, const Property& property) = 0;
    virtual std::string write_property(const ObjectPtr& object, const Property& property, const Argument& value) = 0;
    // One argument for each parameter; those for out parameters are ignored.
    virtual InvokeResult invoke(const ObjectPtr& object, const MethodInfo& method, const std::vector<Argument>& args) = 0;
    // For each parameter the class an object for it must have; null if it takes text.
    virtual std::vector<Handle> object_params(const MethodInfo& method) = 0;
    virtual bool accepts(Handle cls, const ObjectPtr& object) = 0;

    // Logs every call of a method. Returns an empty string on success.
    virtual std::string watch(const ClassInfo& cls, const MethodInfo& method) = 0;
    virtual void unwatch(Handle method) = 0;
    // Logs only the calls of a monitored method that meet a condition; an empty one is always met. Returns an error,
    // which leaves the previous condition in place, or an empty string.
    virtual std::string set_condition(Handle method, const std::string& condition) = 0;
    // Adds the game's own Debug.Log messages to the log.
    virtual std::string capture_game_log() = 0;
    // The rest may be called from any thread. Calls that the filter hides are still logged, but have
    // a limit of their own, so that they cannot crowd out the others.
    virtual void set_filter(const InstanceFilter& filter) = 0;
    virtual InstanceFilter::Parent parent_of() const = 0;  // the base class of a class
    // take_log moves out what arrived since the last call.
    virtual std::vector<WatchInfo> watches() = 0;
    virtual void take_log(std::vector<LogEntry>& out) = 0;
    // Hears of each entry at once, on any thread, and must not use the runtime.
    virtual void set_log_sink(std::function<void(const LogEntry&)>) {}
    virtual void write_log(LogKind kind, LogSource source, std::string text) = 0;

    // ---- scripting ----
    // Besides the main thread, these may be called on a thread that is inside a hooked call.
    virtual ClassInfo find_class(const std::string& full_name) = 0;  // the handle is null if there is none
    // What find_class() takes. Unlike the full name, it tells nested classes of the same name apart.
    virtual std::string script_name(const ClassInfo& cls) { return cls.full_name(); }
    virtual ClassInfo class_info(Handle cls) = 0;
    // Differs if the game has unloaded a class and has put another one, or the same one anew, at its address.
    virtual std::uint64_t class_stamp(Handle /*cls*/) { return 0; }
    virtual std::vector<FieldInfo> fields(const ClassInfo& cls) = 0;  // without inherited ones
    // Methods of the class that the game was built without, but whose work is done inside the engine, which still can.
    // They can be called, but not hooked. find_class() finds a class that is missing altogether if it has such methods;
    // then it is `left_out`, and there is nothing else to it.
    virtual std::vector<MethodInfo> left_out_methods(const ClassInfo&) { return {}; }
    virtual bool left_out(Handle /*cls*/) { return false; }
    // `object` is null for static members. Errors come back as text; an empty string means success.
    virtual CallResult get(const ObjectPtr& object, const FieldInfo& field) = 0;
    virtual std::string set(const ObjectPtr& object, const FieldInfo& field, const Value& value) = 0;
    // How well the arguments suit the method, to choose between overloads. 0: they cannot be passed, see `error`.
    virtual int fit(const MethodInfo& method, const std::vector<Value>& args, std::string& error) = 0;
    virtual CallResult call(const ObjectPtr& object, const MethodInfo& method, const std::vector<Value>& args) = 0;
    virtual CallResult allocate(const ClassInfo& cls) = 0;     // a new object whose constructor has not run
    virtual CallResult type_object(const ClassInfo& cls) = 0;  // System.Type
    virtual CallResult objects(const ClassInfo& cls, std::vector<Value>& out) = 0;  // like instances()
    virtual Handle class_of(const ObjectPtr& object) = 0;  // null once it is collected
    virtual CallResult make_array(const ClassInfo& element, std::size_t count) = 0;
    // Overwrites the start of an array of plain numbers or of structs made of them.
    virtual std::string fill_array(const ObjectPtr& array, const void* data, std::size_t bytes) = 0;
    // Calls a function inside the engine that takes an object and fills `out`. These stay when the C# method that
    // wraps them is stripped. `native`: newer versions of Unity pass their own pointer in place of the C# object.
    // False if there is no such function.
    virtual bool call_engine(const char* name, const ObjectPtr& object, bool native, void* out) = 0;
    // The other way round, all at once. Only for arrays of plain numbers or of structs made of them.
    virtual std::string read_array(const ObjectPtr& array, std::string& out) { return (void)array, (void)out, "not supported"; }
    virtual bool is_array(Handle cls) = 0;
    virtual std::size_t array_length(const ObjectPtr& array) = 0;
    virtual CallResult get_element(const ObjectPtr& array, std::size_t index) = 0;
    virtual std::string set_element(const ObjectPtr& array, std::size_t index, const Value& value) = 0;
    virtual std::string text_of(const ObjectPtr& object) = 0;
    // Only with Features::actors. Looks at `count` objects from number `at` on, and adds the actors among them. False at the end.
    virtual bool placed(std::size_t& at, std::size_t count, std::vector<Placed>& out) { return (void)at, (void)count, (void)out, false; }
    virtual ObjectPtr placed_as(const ObjectPtr& object) { return (void)object, nullptr; }    // the actor that an object is or belongs to
    virtual ObjectPtr placed_under(const ObjectPtr& actor) { return (void)actor, nullptr; }  // the one it is attached to
    // What was loaded from files, of a class or one derived from it. In steps like placed().
    virtual bool loaded_assets(Handle cls, std::size_t& at, std::size_t count, std::vector<LoadedAsset>& out) { return (void)cls, (void)at, (void)count, (void)out, false; }
    // The paths of all files with such assets, loaded or not, without loading any: "/Script/Engine", "Texture". In steps, too.
    // The first one takes the engine a moment.
    virtual bool asset_files(const std::string& module, const std::string& kind, std::size_t& at, std::size_t count, std::vector<std::string>& paths) { return (void)module, (void)kind, (void)at, (void)count, (void)paths, false; }
    // Reports every call of a method until unobserve(), which any thread may call.
    virtual std::string observe(const ClassInfo& cls, const MethodInfo& method, std::shared_ptr<CallObserver> observer) = 0;
    virtual void unobserve(const CallObserver* observer) = 0;
    // Only with Features::events. Adds a listener to an event of an object, a field, and reports each time it happens until
    // unobserve(). The entry in the object's own list is removed by the next collect().
    virtual std::string listen(const ObjectPtr& object, const FieldInfo& field, std::shared_ptr<CallObserver> observer) { return (void)object, (void)field, (void)observer, "not supported"; }

    // Ends monitoring. False while a hooked call is still running; the DLL must not be unloaded then.
    virtual bool stop_watching() = 0;

    // Releases references whose ObjectRef has been destroyed.
    virtual void collect() = 0;
};

// Returns null and fills `error` if the module is absent or lacks a required export.
std::unique_ptr<IRuntime> create_il2cpp_runtime(std::string& error);
std::unique_ptr<IRuntime> create_mono_runtime(std::string& error);
std::unique_ptr<IRuntime> create_unreal_runtime(std::string& error);  // null without an error: not an Unreal game
std::unique_ptr<IRuntime> create_runtime(std::string& error);  // whichever the game uses

}  // namespace lens
