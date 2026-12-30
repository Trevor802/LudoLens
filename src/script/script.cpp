#include "script/script.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <stdexcept>
#include <utility>

#include "agent/drawings.h"
#include "agent/main_thread.h"
#include "agent/requests.h"
#include "agent/sounds.h"
#include "common/language.h"
#include "script/files.h"

namespace lens::script {
namespace {

constexpr int kMaxLinesPerSecond = 200;

thread_local int t_gates = 0;             // script code this thread is inside of
thread_local std::vector<int> t_running;  // hooks whose handler is running

// Calls whose `leave` a script is waiting for.
struct Pending {
    const Script* script;
    int hook;
    const void* call;
    std::int64_t token;
};
thread_local std::vector<Pending> t_pending;
std::atomic<int> g_next_hook{1};
std::atomic<std::int64_t> g_next_token{1};

struct Failure : std::runtime_error { using std::runtime_error::runtime_error; };

std::string signature(const MethodHit& hit) {
    std::string out = hit.method.name + "(";
    for (std::size_t i = 0; i < hit.method.params.size(); ++i) out += (i ? "," : "") + hit.method.params[i].type;
    return out + ")";
}

// "Vector3" stands for "UnityEngine.Vector3".
bool same_type(const std::string& given, const std::string& full) {
    return given == full || (full.size() > given.size() && full.ends_with(given) && full[full.size() - given.size() - 1] == '.');
}

void check_error(const std::string& error) {
    if (!error.empty()) throw Failure(error);
}
Value check_result(CallResult r) {
    check_error(r.error);
    return std::move(r.value);
}

bool is_length(const std::string& name) { return name == "length" || name == "Length"; }

// Whether a property's getter or setter exists and can be used.
bool accessor(const std::unordered_map<std::string, std::vector<MethodHit>>& methods, const std::string& name, std::size_t params, bool object) {
    const auto it = methods.find(name);
    return it != methods.end() && std::any_of(it->second.begin(), it->second.end(), [&](const MethodHit& h) {
        return h.method.params.size() == params && (object || h.method.is_static);
    });
}

}  // namespace

Script::Gate::Gate(Script& s) : s_(s) {
    ++s_.inside_;
    open_ = !s_.closing_;
    if (open_) ++t_gates;
}
Script::Gate::~Gate() {
    if (open_) --t_gates;
    --s_.inside_;
}
bool Script::inside_gate() { return t_gates > 0; }

// Passes the calls of one hooked method to the script.
class Script::Observer final : public CallObserver {
public:
    Observer(std::shared_ptr<Script> script, int id, std::string method, bool leave) : script_(std::move(script)), id_(id), method_(std::move(method)), leave_(leave) {}

    void enter(Call& call) override {
        const Gate gate(*script_);
        // A handler may call the method it hooks without ending up in itself again.
        if (!gate || std::find(t_running.begin(), t_running.end(), id_) != t_running.end()) return;
        // Calls that ended with an exception. Their frames lie below this one, or in its place.
        for (auto p = t_pending.begin(); p != t_pending.end();) {
            // At the same place it may also be another hook of this script on this very call.
            const auto theirs = reinterpret_cast<std::uintptr_t>(p->call), ours = reinterpret_cast<std::uintptr_t>(call.id());
            if (p->script != script_.get() || theirs > ours || (theirs == ours && p->hook != id_)) {
                ++p;
                continue;
            }
            script_->on_dropped(p->token);
            p = t_pending.erase(p);
        }
        const std::int64_t token = g_next_token++;
        if (leave_) t_pending.push_back({script_.get(), id_, call.id(), token});
        t_running.push_back(id_);
        script_->on_enter(id_, token, method_, call, leave_);
        t_running.pop_back();
    }

    void leave(Call& call) override {
        if (!leave_) return;
        const auto p = std::find_if(t_pending.rbegin(), t_pending.rend(), [&](const Pending& x) { return x.hook == id_ && x.call == call.id(); });
        if (p == t_pending.rend()) return;
        const std::int64_t token = p->token;
        t_pending.erase(std::next(p).base());
        const Gate gate(*script_);
        if (!gate) return;
        t_running.push_back(id_);
        script_->on_leave(id_, token, method_, call);
        t_running.pop_back();
    }

    void lost() override {
        {
            const std::lock_guard lock(script_->mutex_);
            if (!script_->observers_.erase(id_)) return;  // removed in the meantime
        }
        script_->log(LogKind::Info, tr("This hook has ended, because the game has unloaded the class: ", "游戏卸载了这个类，挂钩已失效：") + method_);
    }

private:
    const std::shared_ptr<Script> script_;
    const int id_;
    const std::string method_;
    const bool leave_;
};

std::string Script::error() const {
    std::lock_guard lock(mutex_);
    return error_;
}

std::size_t Script::hooks() const {
    std::lock_guard lock(mutex_);
    return observers_.size();
}

std::vector<Input> Script::inputs() const {
    std::vector<Input> all;
    std::lock_guard lock(mutex_);
    for (const auto& [id, input] : inputs_) {
        Input shown{{}, input.second};
        for (const int key : input.first) {
            if (!shown.keys.empty()) shown.keys += "+";
            shown.keys += key == VK_LBUTTON ? tr("left click", "左键") : key == VK_RBUTTON ? tr("right click", "右键") : key == VK_MBUTTON ? tr("middle click", "中键")
                        : key == main_thread::kWheelUp ? tr("wheel up", "滚轮向上") : key == main_thread::kWheelDown ? tr("wheel down", "滚轮向下") : key_name(key);
        }
        if (std::find(all.begin(), all.end(), shown) == all.end()) all.push_back(std::move(shown));
    }
    return all;
}

int Script::add_input(std::vector<int> keys, Input::When when) {
    std::lock_guard lock(mutex_);
    inputs_[next_input_] = {std::move(keys), when};
    return next_input_++;
}
void Script::remove_input(int id) {
    std::lock_guard lock(mutex_);
    inputs_.erase(id);
}

// Waits for the main thread, but not forever: the game may be stuck, perhaps in this very script.
void Script::disable() {
    struct Job { std::atomic<bool> started{false}, done{false}; };
    const auto job = std::make_shared<Job>();
    main_thread::post([job, s = shared_from_this()] {
        if (s->closing_) return;
        job->started = true;
        s->on_disable();
        s->closing_ = true;  // at once, or a timer could make the changes again
        job->done = true;
    });
    for (int i = 0; i < 100 && !job->done; ++i) Sleep(20);
    if (job->done) return;
    log(LogKind::Warning, job->started ? tr("onDisable takes too long and is stopped", "onDisable 运行太久，已被停下") : tr("onDisable was left out, because the game does not respond", "游戏没有响应，onDisable 没有执行"));
}

bool Script::unload() {
    if ((state_ == State::Running && has_disable_.exchange(false)) | cleans_up_.exchange(false)) disable();
    closing_ = true;
    std::map<int, std::shared_ptr<Observer>> observers;
    std::map<int, int> held_back;
    {
        std::lock_guard lock(mutex_);
        observers.swap(observers_);
        held_back.swap(held_back_);
    }
    for (const auto& [id, observer] : observers) rt_.unobserve(observer.get());
    if (!observers.empty()) main_thread::post([&rt = rt_] { rt.collect(); });  // what events of the game still have of ours
    for (const auto& [key, times] : held_back)
        for (int i = 0; i < times; ++i) main_thread::hold_back(key, false);
    // Handlers normally end within a frame. Code that does not is stopped from outside.
    for (int i = 0; inside_ > 0; ++i) {
        if (i >= 300) return false;
        if (i >= 50) interrupt();
        Sleep(20);
    }
    close();
    if (shows_.exchange(false)) requests::post({nullptr, false, this});
    if (draws_.exchange(false)) drawings::remove_if([&](int, const auto& d) { return d.owner == this; });
    if (plays_.exchange(false)) sounds::stop_all(this);
    std::lock_guard lock(mutex_);
    members_.clear();
    return true;
}

void Script::log(LogKind kind, const std::string& text) {
    {
        std::lock_guard lock(mutex_);
        const std::uint64_t now = GetTickCount64() / 1000;
        if (now != log_second_) {
            log_second_ = now;
            log_count_ = 0;
        }
        if (++log_count_ > kMaxLinesPerSecond + 1) return;
        if (log_count_ == kMaxLinesPerSecond + 1) {
            rt_.write_log(LogKind::Warning, LogSource::Script, "[" + name_ + "] " + tr("too many messages; the rest of this second is left out", "消息太多，这一秒内其余的已省略"));
            return;
        }
    }
    rt_.write_log(kind, LogSource::Script, "[" + name_ + "] " + text);
}

void Script::complain(const std::string& method, const std::string& error) {
    if (!error.empty()) log(LogKind::Error, method + ": " + error);
}

void Script::finish(const std::string& error) {
    if (error.empty()) {
        state_ = State::Running;
        return;
    }
    log(LogKind::Error, error);
    {
        std::lock_guard lock(mutex_);
        error_ = error;
    }
    state_ = State::Failed;
}

Value Script::pick(std::optional<std::pair<double, double>> at) {
    if (!main_thread::is_current()) throw Failure(tr("Lens.pick only works on the main thread; use Lens.main", "Lens.pick 只能在主线程使用，请用 Lens.main"));
    if (!picker_) picker_ = std::make_unique<Picker>(rt_);
    std::string error;
    std::optional<Hit> hit;
    if (!at) hit = picker_->under_cursor(error);
    else if (main_thread::Cursor c; main_thread::cursor(c)) hit = picker_->at(at->first / c.width, at->second / c.height, error);
    check_error(error);
    if (!hit) return {};
    Value v;
    v.kind = Value::Kind::Struct;
    v.fields = {{"object", hit->object}, {"component", hit->component}, {"point", hit->point}, {"normal", hit->normal}, {"distance", Value::of(hit->distance, true)}};
    return v;
}

Value Script::selected() {
    Value v;
    if (const ObjectPtr object = requests::selected())
        if ((v.cls = rt_.class_of(object))) v.kind = Value::Kind::Object, v.object = object;
    return v;
}

void Script::show(const Value& object, bool open) {
    if (object.kind != Value::Kind::Object && (open || object.kind != Value::Kind::Null)) throw Failure(tr("An object of the game is needed", "需要一个游戏对象"));
    shows_ = true;
    requests::post({object.kind == Value::Kind::Object ? object.object : nullptr, open, this});
}

static void check_lines(const std::vector<double>& lines) {
    if (lines.size() % 6) throw Failure(tr("Each line needs six numbers: from x, y, z, to x, y, z", "每条线需要六个数字：起点 x、y、z，终点 x、y、z"));
    if (!std::all_of(lines.begin(), lines.end(), [](double v) { return std::isfinite(v); })) throw Failure(tr("The lines contain something that is not a number", "线条里有不是数字的内容"));
}
int Script::draw(std::vector<double> lines, const Value& on, std::uint32_t color) {
    check_lines(lines);
    if (on.kind != Value::Kind::Object && on.kind != Value::Kind::Null) throw Failure(tr("An object of the game is needed", "需要一个游戏对象"));
    draws_ = true;
    return drawings::add({std::make_shared<const std::vector<double>>(std::move(lines)), on.kind == Value::Kind::Object ? on.object : nullptr, color, this});
}
bool Script::redraw(int id, std::vector<double> lines) {
    check_lines(lines);
    return drawings::change(id, this, std::move(lines));
}
void Script::undraw(int id) {
    drawings::remove_if([&](int other, const auto& d) { return other == id && d.owner == this; });
}

static double number_of(const Value& v, const std::string& name) {
    const double n = v.kind == Value::Kind::Int ? static_cast<double>(v.integer) : v.kind == Value::Kind::Real ? v.real : std::nan("");
    if (!std::isfinite(n)) throw Failure(name + ": " + tr("a number is needed", "需要一个数字"));
    return n;
}
static double between(const Value& v, const std::string& name, double low, double high) {
    const double n = number_of(v, name);
    if (n >= low && n <= high) return n;
    char text[96];
    std::snprintf(text, sizeof(text), tr("a number from %g to %g is needed", "需要 %g 到 %g 之间的数字"), low, high);
    throw Failure(name + ": " + text);
}
static bool truth_of(const Value& v, const std::string& name) {
    if (v.kind != Value::Kind::Bool) throw Failure(name + ": " + tr("true or false is needed", "需要 true 或 false"));
    return v.truth;
}
static sounds::Point point_of(const Value& v, const std::string& name) {
    sounds::Point out{};
    bool found[3]{};
    if (v.kind == Value::Kind::Struct)
        for (std::size_t i = 0; i < v.fields.size(); ++i) {
            const std::string& field = v.fields[i].first;  // empty in a list
            const std::size_t k = field.empty() ? i : field.size() == 1 ? static_cast<std::size_t>((field[0] | 32) - 'x') : 3;
            if (k < 3) out[k] = number_of(v.fields[i].second, name), found[k] = true;
        }
    if (!found[0] || !found[1] || !found[2]) throw Failure(name + ": " + tr("a place with x, y and z is needed", "需要带 x、y、z 的位置"));
    return out;
}
static const std::vector<std::pair<std::string, Value>>& options_of(const Value& options) {
    static const std::vector<std::pair<std::string, Value>> none;
    if (options.kind == Value::Kind::Null) return none;
    if (options.kind != Value::Kind::Struct) throw Failure(tr("The options are written as a table, such as { volume = 0.5 }", "选项要写成表，例如 { volume = 0.5 }"));
    return options.fields;
}
// What can be changed while a sound plays, too.
static bool take_option(sounds::Change& c, const std::string& name, const Value& v) {
    if (name == "volume") c.volume = between(v, name, 0, 10);
    else if (name == "pitch") c.pitch = between(v, name, 0.05, 4);
    else if (name == "paused") c.paused = truth_of(v, name);
    else if (name == "at") c.at = point_of(v, name);
    else return false;
    return true;
}
int Script::play(const std::string& file, const Value& options) {
    sounds::Sound s;
    s.file = from_utf8(file);
    std::error_code failed;
    if (!std::filesystem::is_regular_file(s.file, failed)) throw Failure(tr("There is no such file: ", "没有这个文件：") + file);
    const double metre = rt_.features().actors ? 100 : 1;  // Unreal counts in centimetres
    sounds::Change c;
    std::optional<double> close, reach;
    for (const auto& [name, v] : options_of(options)) {
        if (v.kind == Value::Kind::Null || take_option(c, name, v)) continue;
        if (name == "loop") s.loop = truth_of(v, name);
        else if (name == "near") close = between(v, name, 0, 1e9);
        else if (name == "far") reach = between(v, name, 0, 1e9);
        else if (name == "on" || name == "ear") {
            if (v.kind != Value::Kind::Object) throw Failure(name + ": " + tr("An object of the game is needed", "需要一个游戏对象"));
            (name == "on" ? s.on : s.ear) = v.object;
        } else throw Failure(tr("There is no such option: ", "没有这个选项：") + name);
    }
    if (c.at && s.on) throw Failure(tr("Give either `at` or `on`, not both", "at 和 on 只能写一个"));
    s.volume = c.volume.value_or(1), s.pitch = c.pitch.value_or(1), s.paused = c.paused.value_or(false), s.at = c.at;
    s.close = close.value_or(reach ? std::min(2 * metre, *reach / 2) : 2 * metre);
    s.reach = reach.value_or(std::max(50 * metre, s.close * 25));
    if (s.reach <= s.close) throw Failure(tr("`far` must be larger than `near`", "far 必须大于 near"));
    s.owner = this;
    s.script = name_;
    plays_ = true;
    return sounds::add(std::move(s));
}
bool Script::change_sound(int id, const Value& options) {
    sounds::Change c;
    for (const auto& [name, v] : options_of(options))
        if (v.kind != Value::Kind::Null && !take_option(c, name, v)) throw Failure(tr("This cannot be changed while it plays: ", "播放时不能改这一项：") + name);
    return sounds::change(id, this, c);
}
bool Script::sound_playing(int id) const { return sounds::playing(id, this); }
void Script::stop_sound(int id) { sounds::stop(id, this); }

namespace {
constexpr std::pair<const char*, int> kKeys[] = {  // of several names for one key, the first is shown
    {"LButton", VK_LBUTTON}, {"RButton", VK_RBUTTON}, {"MButton", VK_MBUTTON}, {"XButton1", VK_XBUTTON1}, {"XButton2", VK_XBUTTON2},
    {"WheelUp", main_thread::kWheelUp}, {"WheelDown", main_thread::kWheelDown},
    // LS and RS are the sticks, pressed down or pushed to one side.
    {"PadA", VK_GAMEPAD_A}, {"PadB", VK_GAMEPAD_B}, {"PadX", VK_GAMEPAD_X}, {"PadY", VK_GAMEPAD_Y}, {"PadLB", VK_GAMEPAD_LEFT_SHOULDER},
    {"PadRB", VK_GAMEPAD_RIGHT_SHOULDER}, {"PadLT", VK_GAMEPAD_LEFT_TRIGGER}, {"PadRT", VK_GAMEPAD_RIGHT_TRIGGER}, {"PadUp", VK_GAMEPAD_DPAD_UP},
    {"PadDown", VK_GAMEPAD_DPAD_DOWN}, {"PadLeft", VK_GAMEPAD_DPAD_LEFT}, {"PadRight", VK_GAMEPAD_DPAD_RIGHT}, {"PadStart", VK_GAMEPAD_MENU},
    {"PadBack", VK_GAMEPAD_VIEW}, {"PadLS", VK_GAMEPAD_LEFT_THUMBSTICK_BUTTON}, {"PadRS", VK_GAMEPAD_RIGHT_THUMBSTICK_BUTTON},
    {"PadLSUp", VK_GAMEPAD_LEFT_THUMBSTICK_UP}, {"PadLSDown", VK_GAMEPAD_LEFT_THUMBSTICK_DOWN}, {"PadLSLeft", VK_GAMEPAD_LEFT_THUMBSTICK_LEFT},
    {"PadLSRight", VK_GAMEPAD_LEFT_THUMBSTICK_RIGHT}, {"PadRSUp", VK_GAMEPAD_RIGHT_THUMBSTICK_UP}, {"PadRSDown", VK_GAMEPAD_RIGHT_THUMBSTICK_DOWN},
    {"PadRSLeft", VK_GAMEPAD_RIGHT_THUMBSTICK_LEFT}, {"PadRSRight", VK_GAMEPAD_RIGHT_THUMBSTICK_RIGHT},
    {"Backspace", VK_BACK}, {"Tab", VK_TAB}, {"Enter", VK_RETURN}, {"Shift", VK_SHIFT}, {"Ctrl", VK_CONTROL}, {"Control", VK_CONTROL}, {"Alt", VK_MENU},
    {"Pause", VK_PAUSE}, {"CapsLock", VK_CAPITAL}, {"Escape", VK_ESCAPE}, {"Esc", VK_ESCAPE}, {"Space", VK_SPACE}, {"PageUp", VK_PRIOR}, {"PageDown", VK_NEXT},
    {"End", VK_END}, {"Home", VK_HOME}, {"Left", VK_LEFT}, {"Up", VK_UP}, {"Right", VK_RIGHT}, {"Down", VK_DOWN}, {"Insert", VK_INSERT}, {"Delete", VK_DELETE},
    {"Numpad0", VK_NUMPAD0}, {"Numpad1", VK_NUMPAD1}, {"Numpad2", VK_NUMPAD2}, {"Numpad3", VK_NUMPAD3}, {"Numpad4", VK_NUMPAD4}, {"Numpad5", VK_NUMPAD5},
    {"Numpad6", VK_NUMPAD6}, {"Numpad7", VK_NUMPAD7}, {"Numpad8", VK_NUMPAD8}, {"Numpad9", VK_NUMPAD9}};
}  // namespace

int Script::key_of(const std::string& name) {
    std::string upper;
    for (const char c : name) upper += static_cast<char>(c >= 'a' && c <= 'z' ? c - 32 : c);
    if (upper.size() == 1 && ((upper[0] >= 'A' && upper[0] <= 'Z') || (upper[0] >= '0' && upper[0] <= '9'))) return upper[0];
    if (upper.size() >= 2 && upper.size() <= 3 && upper[0] == 'F' && upper.find_first_not_of("0123456789", 1) == upper.npos)
        if (const int n = std::atoi(upper.c_str() + 1); n >= 1 && n <= 24) return VK_F1 + n - 1;
    for (const auto& [known, key] : kKeys)
        if (_stricmp(name.c_str(), known) == 0) return key;
    // The key that types this character with the user's keyboard, with or without Shift.
    if (name.size() == 1 && name[0] > ' ' && name[0] < 127)
        if (const int key = VkKeyScanA(name[0]) & 0xFF; key != 0xFF) return key;
    throw Failure(tr("Unknown key: ", "没有这个按键：") + name);
}
std::string Script::key_name(int key) {
    if (key <= 0) return "-";
    if ((key >= 'A' && key <= 'Z') || (key >= '0' && key <= '9')) return std::string(1, static_cast<char>(key));
    if (key >= VK_F1 && key <= VK_F24) return "F" + std::to_string(key - VK_F1 + 1);
    for (const auto& [known, k] : kKeys)
        if (k == key) return known;
    const UINT sign = MapVirtualKeyW(static_cast<UINT>(key), MAPVK_VK_TO_CHAR) & 0x7FFF;
    if (key >= VK_MULTIPLY && key <= VK_DIVIDE && sign > ' ') return "Numpad " + std::string(1, static_cast<char>(sign));
    if (sign > ' ' && sign < 127) return std::string(1, static_cast<char>(sign));
    return "#" + std::to_string(key);
}

void Script::hold_back(int key, bool on) {
    {
        std::lock_guard lock(mutex_);
        int& times = held_back_[key];
        if (!on && !times) return;
        times += on ? 1 : -1;
    }
    main_thread::hold_back(key, on);
}

std::string Script::attempt(const std::function<void()>& work) {
    struct Guard {
        static void run(const std::function<void()>& work, std::string& error) {
            try {
                work();
                return;
            } catch (const std::exception& e) {
                error = e.what();
            } catch (...) {
                error = tr("The game raised an exception", "游戏抛出了异常");
            }
            if (error.empty()) error = "?";
        }
        // A bad pointer in the game's data must not take the game down.
        static bool safely(const std::function<void()>& work, std::string& error) {
            __try {
                run(work, error);
                return true;
            } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
                return false;
            }
        }
    };
    std::string error;
    if (!Guard::safely(work, error)) error = "access violation in the game";
    return error;
}

std::shared_ptr<const Script::Members> Script::members(Handle cls) {
    const std::uint64_t stamp = rt_.class_stamp(cls);  // Blueprint classes go with their level, and others take their place
    {
        std::lock_guard lock(mutex_);
        if (const auto it = members_.find(cls); it != members_.end() && it->second->stamp == stamp) return it->second;
    }
    auto all = std::make_shared<Members>();
    all->stamp = stamp;
    const auto parent = rt_.parent_of();
    for (Handle c = cls; c; c = rt_.left_out(c) ? nullptr : parent(c)) {
        const ClassInfo info = rt_.class_info(c);
        for (auto& f : rt_.fields(info)) all->fields.try_emplace(f.name, f);
        auto methods = rt_.methods(info);
        for (auto& m : rt_.left_out_methods(info)) methods.push_back(std::move(m));
        for (auto& m : methods) {
            auto& list = all->methods[m.name];
            MethodHit hit{info, std::move(m)};
            // An override hides the method it replaces. Constructors are not inherited.
            if (c != cls && (hit.method.name == ".ctor" || hit.method.name == ".cctor")) continue;
            if (std::none_of(list.begin(), list.end(), [&](const MethodHit& x) { return signature(x) == signature(hit); })) list.push_back(std::move(hit));
        }
    }
    std::lock_guard lock(mutex_);
    return members_[cls] = std::move(all);
}

// `name` may include parameter types to pick an overload: "Move(Vector3,System.Single)".
std::vector<MethodHit> Script::named(const Members& all, const std::string& name) const {
    const std::size_t open = name.find('(');
    const auto it = all.methods.find(name.substr(0, open));
    if (it == all.methods.end()) return {};
    if (open == name.npos) return it->second;
    std::vector<std::string> types;
    int depth = 0;
    for (const char c : name.substr(open + 1)) {
        if (c == ' ') continue;
        if (c == ')' && !depth) break;
        if (types.empty()) types.emplace_back();
        depth += c == '<' || c == '[' || c == '(' ? 1 : c == '>' || c == ']' || c == ')' ? -1 : 0;
        if (c == ',' && !depth) types.emplace_back();
        else types.back() += c;
    }
    std::vector<MethodHit> out;
    for (const auto& hit : it->second)
        if (std::equal(types.begin(), types.end(), hit.method.params.begin(), hit.method.params.end(),
                       [](const std::string& given, const ParamInfo& p) { return same_type(given, p.type); })) out.push_back(hit);
    return out;
}

Script::Results Script::call_method(const Target& on, const std::string& name, const std::vector<Value>& args) {
    const auto all = members(on.cls);
    const MethodHit* best = nullptr;
    int best_score = 0;
    std::string error;
    const auto candidates = named(*all, name);
    for (const auto& hit : candidates) {
        if (!on.object && !hit.method.is_static) {
            if (error.empty()) error = tr("This is not a static method; call it on an object", "这不是静态方法，要在对象上调用");
            continue;
        }
        if (hit.method.given() != args.size() && candidates.size() > 1) continue;
        std::string why;
        const int score = rt_.fit(hit.method, args, why);
        if (score > best_score) {
            best = &hit;
            best_score = score;
        } else if (!score) error = why;
    }
    if (!best) {
        if (error.empty()) error = tr("no method takes these arguments", "没有接受这些参数的方法");
        error = name + ": " + error;
        bool outs = false;
        for (const auto& hit : candidates) {
            error += "\n  " + signature(hit);
            outs |= hit.method.given() != hit.method.params.size();
        }
        if (outs && candidates.size() > 1) error += tr("\nout parameters, marked with &, are not passed; they are returned", "\n带 & 的 out 参数不用传，会作为返回值给出");
        throw Failure(error);
    }
    CallResult made = rt_.call(best->method.is_static ? nullptr : on.object, best->method, args);
    check_error(made.error);
    Results out;
    out.several = best->method.returned() > 0;
    if (!out.several || (best->method.return_type != "System.Void" && best->method.return_type != "void")) out.values.push_back(std::move(made.value));
    for (auto& v : made.outs) out.values.push_back(std::move(v));
    return out;
}

int Script::hook(Handle cls, const std::string& name, bool leave) {
    const auto all = members(cls);
    const auto found = named(*all, name);
    const ClassInfo info = rt_.class_info(cls);
    if (found.empty()) throw Failure(info.full_name() + tr(" has no method ", " 没有方法 ") + name);
    if (found.size() > 1) {
        std::string error = tr("Several methods have this name; choose one of:", "有多个同名方法，请写明其中一个：");
        for (const auto& hit : found) error += "\n  " + signature(hit);
        throw Failure(error);
    }
    const auto& [owner, method] = found.front();
    return attach(owner.name + "." + method.name, leave, [&](auto observer) { return rt_.observe(owner, method, std::move(observer)); });
}

int Script::listen(const Target& on, const std::string& name) {
    if (!main_thread::is_current()) throw Failure(tr("Lens.on only works on the main thread; use Lens.main", "Lens.on 只能在主线程使用，请用 Lens.main"));
    const auto all = members(on.cls);
    const auto f = all->fields.find(name);
    const std::string cls = rt_.class_info(on.cls).name;
    if (f == all->fields.end()) throw Failure(cls + tr(" has no event ", " 没有事件 ") + name);
    return attach(cls + "." + name, false, [&](auto observer) { return rt_.listen(on.object, f->second, std::move(observer)); });
}

int Script::attach(const std::string& what, bool leave, const std::function<std::string(std::shared_ptr<CallObserver>)>& start) {
    const int id = g_next_hook++;
    const auto observer = std::make_shared<Observer>(shared_from_this(), id, what, leave);
    {
        std::lock_guard lock(mutex_);
        observers_.emplace(id, observer);
    }
    const std::string error = start(observer);
    // unload() may have taken the list before the hook existed.
    if (!error.empty() || closing_) {
        rt_.unobserve(observer.get());
        std::lock_guard lock(mutex_);
        observers_.erase(id);
        check_error(error);
    }
    return id;
}

void Script::unhook(int id) {
    std::shared_ptr<Observer> observer;
    {
        std::lock_guard lock(mutex_);
        const auto it = observers_.find(id);
        if (it == observers_.end()) return;
        observer = it->second;
        observers_.erase(it);
    }
    rt_.unobserve(observer.get());
    if (main_thread::is_current()) rt_.collect();
}

ClassInfo Script::find_class(const std::string& name) {
    ClassInfo cls = rt_.find_class(name);
    if (!cls.handle) throw Failure(tr("There is no class ", "找不到类 ") + name + tr(". Give the full name, with its namespace", "。请写全名，包括命名空间"));
    return cls;
}

bool Script::has(const Target& on, const std::string& name) {
    const auto all = members(on.cls);
    return (on.object && is_length(name) && rt_.is_array(on.cls)) || all->fields.contains(name) || !named(*all, name).empty() ||
           accessor(all->methods, "get_" + name, 0, on.object != nullptr);
}

Script::Member Script::get(const Target& on, const std::string& name) {
    if (on.object && is_length(name) && rt_.is_array(on.cls)) return {false, Value::of(static_cast<std::int64_t>(rt_.array_length(on.object)))};
    const auto all = members(on.cls);
    if (const auto f = all->fields.find(name); f != all->fields.end())
        return {false, check_result(rt_.get(f->second.is_static ? nullptr : on.object, f->second))};
    if (accessor(all->methods, "get_" + name, 0, on.object != nullptr)) return {false, call(on, "get_" + name, {})};
    if (!named(*all, name).empty()) return {true, {}};
    throw Failure(rt_.class_info(on.cls).full_name() + tr(" has no member ", " 没有成员 ") + name);
}

void Script::set(const Target& on, const std::string& name, const Value& value) {
    const auto all = members(on.cls);
    if (const auto f = all->fields.find(name); f != all->fields.end()) {
        const std::string error = rt_.set(f->second.is_static ? nullptr : on.object, f->second, value);
        if (!error.empty()) throw Failure(name + ": " + error);
    } else if (accessor(all->methods, "set_" + name, 1, on.object != nullptr)) call(on, "set_" + name, {value});
    else if (accessor(all->methods, "get_" + name, 0, on.object != nullptr)) throw Failure(name + tr(" cannot be changed: it has no setter", " 是只读的，不能修改"));
    else throw Failure(rt_.class_info(on.cls).full_name() + tr(" has no member ", " 没有成员 ") + name);
}

Value Script::create(Handle cls, const std::vector<Value>& args) {
    Value object = check_result(rt_.allocate(rt_.class_info(cls)));
    call({object.object, cls}, ".ctor", args);
    return object;
}

Value Script::type_of(Handle cls) { return check_result(rt_.type_object(rt_.class_info(cls))); }

std::vector<Value> Script::instances(Handle cls) {
    std::vector<Value> found;
    check_result(rt_.objects(rt_.class_info(cls), found));
    return found;
}

Value Script::item(const Target& on, std::size_t index) {
    if (!rt_.is_array(on.cls)) throw Failure(tr("Only arrays can be indexed; use get_Item(i)", "只有数组能用下标，其他集合请用 get_Item(i)"));
    return check_result(rt_.get_element(on.object, index));
}

void Script::set_item(const Target& on, std::size_t index, const Value& value) {
    if (!rt_.is_array(on.cls)) throw Failure(tr("Only arrays can be indexed; use get_Item(i)", "只有数组能用下标，其他集合请用 get_Item(i)"));
    check_error(rt_.set_element(on.object, index, value));
}

}  // namespace lens::script
