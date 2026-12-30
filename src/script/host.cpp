#include "script/host.h"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <fstream>

#include "agent/main_thread.h"
#include "common/language.h"
#include "common/settings.h"
#include "script/files.h"
#include "script/folders.h"
#include "script/script.h"

namespace lens::script {
namespace {

namespace fs = std::filesystem;
constexpr auto kScanInterval = std::chrono::milliseconds(200);
constexpr auto kTrial = std::chrono::seconds(10);  // a game that ends within this time after its mods started was perhaps broken by them

const char kTemplate[] = R"(-- What this script does.
-- The interface is described in docs/scripting.md of LudoLens. Save the file and it is loaded again.

local GameObject = Lens.class('UnityEngine.GameObject')

-- Runs when the script is ticked. Timers and hooks made here end by themselves.
function onEnable()
  print('Objects in the scene:', #Lens.instances(GameObject))
  -- Lens.hook(Lens.class('Player'), 'TakeDamage', {
  --   enter = function(call) call.args[1] = 0 end,
  --   leave = function(call) print(call.self, call.args, call.result) end,
  -- })
end

-- Runs when it is unticked, and before a saved change is loaded: put back what you have changed.
function onDisable()
end
)";

// Tells mods and scripts apart in one set: the names of mods have no slash.
constexpr std::string_view kScript = "scripts/";
std::string key_of(const ScriptInfo& info) { return info.mod ? info.mod->id : std::string(kScript) + info.file; }

bool is_lua(const std::string& file) { return file.size() > 4 && _stricmp(file.c_str() + file.size() - 4, ".lua") == 0; }

}  // namespace

ScriptHost::ScriptHost(IRuntime& rt, fs::path folder, Discard discard, fs::path memory)
    : rt_(rt), folder_(std::move(folder)), mods_(mods_beside(folder_)), memory_(std::move(memory)), discard_(std::move(discard)), games_(game_names()), worker_([this] { work(); }) {}
ScriptHost::~ScriptHost() { shutdown(); }

std::vector<ScriptInfo> ScriptHost::list() const {
    std::lock_guard lock(mutex_);
    return shown_;
}

ScriptInfo ScriptHost::console() const {
    std::lock_guard lock(mutex_);
    return shown_console_;
}

// Scripts are known by their path within the folder: "General/pick-object.lua".
std::string ScriptHost::name_of(const fs::path& path) const {
    const auto text = path.lexically_relative(folder_).generic_u8string();
    return {text.begin(), text.end()};
}

// The command line may give the bare file name.
std::map<std::string, ScriptHost::Entry>::iterator ScriptHost::find(std::string name) {
    std::replace(name.begin(), name.end(), '\\', '/');
    if (const auto exact = entries_.find(name); exact != entries_.end()) return exact;
    return std::find_if(entries_.begin(), entries_.end(), [&](const auto& e) { return e.first.ends_with("/" + name); });
}

bool ScriptHost::is_script(const std::string& file) { return is_lua(file); }

void ScriptHost::command(Command c) {
    {
        std::lock_guard lock(mutex_);
        commands_.push_back(std::move(c));
    }
    wake_.notify_all();
}

std::string ScriptHost::create() {
    std::error_code error;
    const fs::path folder = folder_ / from_utf8(game_folder(folder_, games_));
    fs::create_directories(folder, error);
    for (int i = 1; i < 1000; ++i) {
        const fs::path path = folder / ("script" + std::to_string(i) + ".lua");
        if (fs::exists(path, error)) continue;
        std::ofstream out(path, std::ios::binary);
        out << kTemplate;
        out.close();
        return out ? name_of(path) : "";
    }
    return {};
}

bool ScriptHost::shutdown() {
    std::unique_lock lock(mutex_);
    ending_ = true;
    wake_.notify_all();
    const bool ended = wake_.wait_for(lock, std::chrono::seconds(20), [this] { return ended_; });
    const bool clean = clean_ && ended;
    lock.unlock();
    if (worker_.joinable()) {
        if (ended) worker_.join();
        else worker_.detach();
    }
    return clean;
}

void ScriptHost::work() {
    bool waiting = false;  // a mod for another one
    for (auto collected = std::chrono::steady_clock::now();;) {
        std::deque<Command> commands;
        {
            std::unique_lock lock(mutex_);
            wake_.wait_for(lock, waiting ? kScanInterval / 4 : kScanInterval, [this] { return ending_ || !commands_.empty(); });
            if (ending_) break;
            commands.swap(commands_);
        }
        scan();
        for (const Command& c : commands) {
            if (c.kind == Command::Evaluate || c.kind == Command::Reset) {
                run_console(c);
                continue;
            }
            if (c.kind == Command::Ask || c.kind == Command::ResetHelper) {
                run_helper(c);
                continue;
            }
            if (c.kind == Command::Run) {
                c.done();
                continue;
            }
            if (c.kind == Command::StartRemembered) {
                started_ = true;
                restore();
                continue;
            }
            if (c.kind == Command::RetryFailed) {
                for (auto& [file, e] : entries_)
                    if (e.info.wanted && e.info.state == ScriptInfo::State::Failed) e.info.state = ScriptInfo::State::Stopped;
                continue;
            }
            if (c.kind == Command::Remove) {  // only by its full name, so that it is never another one
                if (const auto it = entries_.find(c.text); it != entries_.end()) remove(it->second);
                continue;
            }
            const auto it = find(c.text);
            if (it == entries_.end()) continue;
            Entry& e = it->second;
            const bool start = c.kind == Command::Start;
            if (start && e.info.mod && !e.info.mod->is_for(games_)) continue;
            if (start) turn_on(e);
            else e.info.wanted = false;
            if (e.info.mod || started_) {
                if (start) trying_ = std::chrono::steady_clock::now() + kTrial;
                else on_.erase(key_of(e.info));
                remember(trying_ != decltype(trying_){});
            }
            if (start) continue;
            release(e);
            unload(e);
        }
        if (trying_ != decltype(trying_){} && std::chrono::steady_clock::now() > trying_) {
            trying_ = {};
            remember(false);
        }
        refresh(console_);
        refresh(helper_);
        bool running = console_.script || helper_.script;
        waiting = false;
        for (auto it = entries_.begin(); it != entries_.end();) {
            Entry& e = it->second;
            const bool changed = e.present && e.seen != e.loaded;
            if (!e.present) release(e);
            if (!e.present && !unload(e)) {
                ++it;
                continue;
            }
            if (!e.present) {
                it = entries_.erase(it);
                continue;
            }
            bool waits = false;
            if (e.info.mod) {
                e.info.blocked = obstacle(e, waits);
                if (e.info.wanted && e.info.blocked != e.told && !e.info.blocked.empty()) rt_.write_log(LogKind::Error, LogSource::Script, "[" + shown(e.info.file) + "] " + e.info.blocked);
                e.told = e.info.wanted ? e.info.blocked : "";
                if (e.script && !e.info.blocked.empty()) {
                    release(e);
                    unload(e);
                }
                waiting |= waits && e.info.wanted && e.info.blocked.empty();
            }
            if (e.info.wanted && !waits && e.info.blocked.empty() && e.info.state != ScriptInfo::State::Stuck && (changed || (!e.script && e.info.state == ScriptInfo::State::Stopped)))
                load(e);
            refresh(e);
            running |= e.script != nullptr;
            ++it;
        }
        for (auto& [file, e] : entries_)
            if (e.script) e.script->keep_data();
        // Scripts drop references all the time, and only the main thread may free them.
        if (running && std::chrono::steady_clock::now() - collected > std::chrono::seconds(1)) {
            collected = std::chrono::steady_clock::now();
            for (auto& [file, e] : entries_)
                if (e.script) e.script->tick();
            for (Entry* e : {&console_, &helper_})
                if (e->script) e->script->tick();
            main_thread::post([&rt = rt_] { rt.collect(); });
        }
        std::lock_guard lock(mutex_);
        shown_.clear();
        drawers_.clear();
        for (const auto& [file, e] : entries_) {
            shown_.push_back(e.info);
            if (shown_.back().draws = e.script && e.script->draws(); shown_.back().draws) drawers_[file] = e.script;
        }
        shown_console_ = console_.info;
        settled_ = started_ && !waiting && std::none_of(shown_.begin(), shown_.end(), [](const ScriptInfo& s) { return s.state == ScriptInfo::State::Starting; });
    }
    if (trying_ != decltype(trying_){}) remember(false);
    bool clean = unload(console_);
    clean &= unload(helper_);
    for (auto& [file, e] : entries_) {
        release(e);
        clean &= unload(e);
    }
    if (!clean) {  // the game may still run their code, so they are deliberately kept
        for (auto& [file, e] : entries_)
            if (e.script) new std::shared_ptr<Script>(e.script);
        for (Entry* e : {&console_, &helper_})
            if (e->script) new std::shared_ptr<Script>(e->script);
    }
    std::lock_guard lock(mutex_);
    drawers_.clear();
    clean_ = clean;
    ended_ = true;
    wake_.notify_all();
}

void ScriptHost::run_console(const Command& c) {
    if (console_.info.state == ScriptInfo::State::Stuck) return;
    if (c.kind == Command::Reset) {
        unload(console_);
        return;
    }
    rt_.write_log(LogKind::Info, LogSource::Script, "> " + c.text);
    if (wake(console_, "console")) console_.script->evaluate(c.text, c.done);
    else if (c.done) c.done();
}

void ScriptHost::run_helper(const Command& c) {
    if (helper_.info.state == ScriptInfo::State::Stuck) return;
    if (c.kind == Command::ResetHelper) unload(helper_);
    else if (wake(helper_, "panel", [to = answers_](Json json) {
                 std::lock_guard lock(to->mutex);
                 to->list.push_back(std::move(json));
             })) helper_.script->evaluate(c.text, {});
}

std::vector<Json> ScriptHost::answers() {
    std::lock_guard lock(answers_->mutex);
    return std::exchange(answers_->list, {});
}

bool ScriptHost::wake(Entry& e, const char* name, std::function<void(Json)> tell) {
    if (e.script) return true;
    e.info.file = name;
    e.info.state = ScriptInfo::State::Starting;
    Surroundings where = around(e.info);
    where.tell = std::move(tell);
    e.script = make_lua(rt_, name, "", std::move(where));
    const std::string error = e.script->load();
    if (error.empty()) return true;
    report(e, error);
    unload(e);
    return false;
}

void ScriptHost::scan() {
    for (auto& [file, e] : entries_) e.present = false;
    std::error_code error;
    for (fs::recursive_directory_iterator it(folder_, error), end; !error && it != end; it.increment(error)) {
        std::error_code ignored;
        // `lib` holds modules for require(), which do not run by themselves.
        if (it->is_directory(ignored)) {
            if (it->path().filename() == L"lib") it.disable_recursion_pending();
            continue;
        }
        if (!is_script(utf8(it->path().filename())) || !it->is_regular_file(ignored)) continue;
        Stamp stamp;
        stamp.time = it->last_write_time(ignored);
        if (ignored) continue;
        stamp.size = it->file_size(ignored);
        if (ignored) continue;
        const std::string name = name_of(it->path());
        const auto [at, fresh] = entries_.try_emplace(name);
        Entry& e = at->second;
        e.info.file = name;
        if (fresh) e.info.wanted = on_.contains(key_of(e.info));  // some editors replace the file, so that it is gone for a moment
        e.present = true;
        e.seen = stamp;
    }
    if (error)  // the folder could not be read this time: that does not mean the files are gone
        for (auto& [file, e] : entries_) e.present = fs::exists(folder_ / from_utf8(file), error);
    scan_mods();
}

void ScriptHost::scan_mods() {
    std::error_code error;
    for (fs::directory_iterator folder(mods_, error), end; !error && folder != end; folder.increment(error)) {
        std::error_code failed;
        if (!folder->is_directory(failed)) continue;
        // A change to any of its code counts. `size` also tells when a file has gone.
        Stamp stamp;
        std::vector<std::string> files;
        for (fs::recursive_directory_iterator it(folder->path(), failed), last; !failed && it != last; it.increment(failed)) {
            std::error_code ignored;
            if (it.depth() == 0 && it->path().filename() == L"assets") it.disable_recursion_pending();
            const std::string name = slashed(it->path().lexically_relative(folder->path()));
            if ((!is_script(name) && name != "mod.json") || !it->is_regular_file(ignored)) continue;
            const auto time = it->last_write_time(ignored);
            const auto size = ignored ? 0 : it->file_size(ignored);
            if (ignored) continue;
            stamp.time = std::max(stamp.time, time);
            stamp.size = stamp.size * 31 + size + std::hash<std::string>{}(name);
            if (name != "mod.json") files.push_back(name);
        }
        if (failed) {  // perhaps only for now
            const std::string start = name_of(folder->path()) + "/";
            for (auto& [file, e] : entries_) e.present |= file.starts_with(start);
            continue;
        }
        std::sort(files.begin(), files.end());
        const std::string start = name_of(folder->path()) + "/";
        auto it = std::find_if(entries_.begin(), entries_.end(), [&](const auto& e) { return e.second.info.mod && e.first.starts_with(start); });
        if (it == entries_.end() || it->second.seen != stamp) {
            const auto mod = std::make_shared<Mod>(read_mod(folder->path(), std::move(files)));
            if (it != entries_.end()) {
                const Mod& before = *it->second.info.mod;
                if (!mod->error.empty()) mod->id = before.id, mod->version = before.version, mod->needs = before.needs;  // the old one goes on for now
                adopt(before.id, mod->id);
            }
            adopt(mod->folder, mod->id);
            if (it == entries_.end() || it->first != start + mod->main) {  // the entry of another main script goes
                if (it != entries_.end()) {
                    it->second.info.wanted = false;
                    unload(it->second);
                }
                it = entries_.try_emplace(start + mod->main).first;
                it->second.info.file = it->first;
                it->second.info.wanted = on_.contains(mod->id) && mod->is_for(games_);
            }
            it->second.info.mod = mod;
        }
        it->second.present = true;
        it->second.seen = stamp;
    }
    if (error && fs::exists(mods_, error))  // only for now: that does not mean the mods are gone
        for (auto& [file, e] : entries_) e.present |= e.info.mod != nullptr;
}

bool ScriptHost::settled() const {
    std::lock_guard lock(mutex_);
    return settled_;
}

void ScriptHost::restore() {
    if (memory_.empty()) return;
    int mistake = 0;
    const Json json = settings::read(memory_, &mistake);
    if (mistake) rt_.write_log(LogKind::Error, LogSource::Script, utf8(memory_.filename()) + tr(" has a mistake, so nothing was restored. Line: ", " 有错误，所以没有恢复任何设置。行号：") + std::to_string(mistake));
    for (const std::string& id : json.texts_of("mods")) on_.insert(id);
    for (const std::string& file : json.texts_of("scripts")) on_.insert(std::string(kScript) + file);
    for (const auto& [file, e] : entries_)
        if (e.info.mod) adopt(e.info.mod->folder, e.info.mod->id);
    const bool broke = settings::on_trial(json, "scripts");
    std::string names, mods, scripts;
    for (auto& [file, e] : entries_) {
        if (!on_.contains(key_of(e.info)) || (e.info.mod && !e.info.mod->is_for(games_))) continue;
        const std::string name = e.info.mod ? e.info.mod->name : file;
        std::string& some = e.info.mod ? mods : scripts;
        some += (some.empty() ? "" : ", ") + name;
        names += (names.empty() ? "" : ", ") + name;
        e.info.wanted = !broke;
    }
    if (names.empty() && !broke) return;
    if (broke) {
        on_.clear();
        remember(false);
        rt_.write_log(LogKind::Error, LogSource::Script, tr("The last time the game ended right after these mods and scripts had started, so they are off now: ", "上次这些 mod 和脚本启动后游戏很快就结束了，所以这次没有启动：") + names);
        return;
    }
    if (!mods.empty()) rt_.write_log(LogKind::Info, LogSource::Script, tr("Mods that are on: ", "已启用的 mod：") + mods);
    if (!scripts.empty()) rt_.write_log(LogKind::Info, LogSource::Script, tr("Scripts that are on: ", "已启用的脚本：") + scripts);
    trying_ = std::chrono::steady_clock::now() + kTrial;
    remember(true);
}

void ScriptHost::remember(bool trying) {
    if (memory_.empty()) return;
    std::vector<std::string> mods, scripts;
    for (const std::string& key : on_) key.starts_with(kScript) ? scripts.push_back(key.substr(kScript.size())) : mods.push_back(key);
    settings::update(memory_, [&](Json& json) {
        json.put("mods", Json::of(mods));
        json.put("scripts", Json::of(scripts));
        settings::set_trial(json, "scripts", trying);
    });
}

Surroundings ScriptHost::around(const ScriptInfo& info) {
    const std::string beside = info.file.substr(0, info.file.rfind('/') + 1);  // empty for one that is in no folder
    const bool own = entries_.contains(info.file);  // not the console
    const fs::path memory = own ? memory_ : fs::path();
    if (info.mod) {
        const std::string home = name_of(mods_ / from_utf8(info.mod->folder)) + "/";
        std::vector<std::string> modules{home, home + "lib/", "lib/"};
        for (const Mod* other : needed_by(*info.mod)) modules.insert(modules.end() - 1, name_of(mods_ / from_utf8(other->folder)) + "/lib/");
        if (beside != home) modules.insert(modules.begin(), beside);
        return {folder_, std::move(modules), slashed(mods_ / from_utf8(info.mod->folder) / "assets"), {}, memory, key_of(info)};
    }
    std::vector<std::string> modules{"", "lib/"};
    if (!beside.empty()) modules.insert(modules.begin(), beside);
    return {folder_, std::move(modules), slashed(assets_beside(folder_)), {}, memory, key_of(info)};
}

std::string ScriptHost::create_mod(const std::string& name, std::string& file) {
    std::string error = script::create_mod(mods_, name, games_.front());
    if (error.empty()) file = name_of(mods_ / from_utf8(name) / "main.lua");
    return error;
}

void ScriptHost::report(Entry& e, const std::string& error) {
    e.info.error = error;
    rt_.write_log(LogKind::Error, LogSource::Script, "[" + shown(e.info.file) + "] " + error);
}

ScriptHost::Entry* ScriptHost::mod_with(const std::string& id) {
    for (auto& [file, e] : entries_)
        if (e.present && e.info.mod && e.info.mod->id == id && e.info.mod->is_for(games_)) return &e;
    return nullptr;
}

std::vector<const Mod*> ScriptHost::needed_by(const Mod& mod) {
    std::vector<const Mod*> out;
    const auto add = [&](const auto& self, const Mod& m) -> void {
        for (const Need& need : m.needs) {
            const Entry* other = mod_with(need.id);
            if (!other || other->info.mod.get() == &mod || std::find(out.begin(), out.end(), other->info.mod.get()) != out.end()) continue;
            out.push_back(other->info.mod.get());
            self(self, *other->info.mod);
        }
    };
    add(add, mod);
    return out;
}

bool ScriptHost::needs_itself(const Mod& mod) {
    const auto direct = [&](const Mod& m) { return std::any_of(m.needs.begin(), m.needs.end(), [&](const Need& n) { return n.id == mod.id; }); };
    const auto others = needed_by(mod);
    return direct(mod) || std::any_of(others.begin(), others.end(), [&](const Mod* m) { return direct(*m); });
}

std::string ScriptHost::obstacle(const Entry& e, bool& waits) {
    const Mod& mod = *e.info.mod;
    if (!mod.is_for(games_)) return {};
    for (const auto& [file, other] : entries_)
        if (&other != &e && other.present && other.info.mod && other.info.mod->id == mod.id && other.info.mod->is_for(games_))
            return tr("Two folders have a mod with the same id, so neither runs. Remove one: ", "两个文件夹里的 mod 有相同的 id，所以都不运行，请删掉一个：") +
                   std::min(mod.folder, other.info.mod->folder) + ", " + std::max(mod.folder, other.info.mod->folder);
    if (needs_itself(mod)) return tr("The mods it needs also need this one, so none can be the first", "它需要的 mod 又需要它，没有哪个能先启动");
    for (const Need& need : mod.needs) {
        const std::string wanted = need.id + (need.versions == "*" ? "" : " " + need.versions);
        const Entry* other = mod_with(need.id);
        if (!other) return tr("It needs a mod that is not there: ", "缺少它需要的 mod：") + wanted;
        const Mod& m = *other->info.mod;
        if (!need.allows(m.version)) return tr("It needs another version of a mod: ", "它需要的 mod 版本不对：") + wanted + tr("; there is ", "；现在是 ") + (m.version.empty() ? "?" : m.version);
        if (!e.info.wanted) continue;  // turning it on turns the others on
        if (!other->info.wanted) return tr("It needs a mod that is off: ", "它需要的 mod 没有启用：") + m.name;
        if (other->info.state == ScriptInfo::State::Failed || other->info.state == ScriptInfo::State::Stuck || !other->info.blocked.empty())
            return tr("It needs a mod that does not run: ", "它需要的 mod 没能运行：") + m.name;
        waits |= other->info.state != ScriptInfo::State::Running;
    }
    for (const Mod* m : needed_by(mod))  // one that is about to be loaded again would stop this one at once
        if (const Entry* other = mod_with(m->id); other && other->info.wanted && other->seen != other->loaded) waits = true;
    return {};
}

void ScriptHost::turn_on(Entry& e) {
    e.info.wanted = true;
    if (!e.info.mod && !started_) return;
    on_.insert(key_of(e.info));
    if (!e.info.mod) return;
    for (const Need& need : e.info.mod->needs)
        if (Entry* other = mod_with(need.id); other && !other->info.wanted) {
            rt_.write_log(LogKind::Info, LogSource::Script, "[" + shown(e.info.file) + "] " + tr("also turns on what it needs: ", "同时启用它需要的 mod：") + other->info.mod->name);
            turn_on(*other);
        }
}

// Removes what was unpacked and the empty folders around it, but not a former version that could not go to the recycle bin.
static void discard_package(const fs::path& unpacked) {
    std::error_code ignored;
    if (fs::exists(unpacked / "old", ignored) && !fs::is_empty(unpacked / "old", ignored)) return;
    fs::remove_all(unpacked, ignored);
    fs::remove(unpacked.parent_path(), ignored);  // these only work if they are empty
    fs::remove(unpacked.parent_path().parent_path(), ignored);
}

Offer ScriptHost::offer(const fs::path& unpacked, fs::path& from) {
    Offer out;
    const Json result = settings::read(unpacked / "result.json");
    const auto text = [&](const char* name) { const Json* j = result.find(name); return j ? j->text : std::string(); };
    if (out.error = text("error"); !out.error.empty()) return out;
    const fs::path files = unpacked / "files";
    from = find_mod(files);
    if (from.empty()) {
        out.error = tr("There is no mod in this zip, or more than one. A mod is a folder with a main.lua", "这个 zip 里没有 mod，或不止一个。mod 是带有 main.lua 的文件夹");
        return out;
    }
    std::error_code error;
    std::vector<std::string> code;
    for (fs::recursive_directory_iterator it(from, error), end; !error && it != end; it.increment(error)) {
        if (it.depth() == 0 && it->path().filename() == L"assets") it.disable_recursion_pending();
        if (const std::string name = slashed(it->path().lexically_relative(from)); is_script(name)) code.push_back(name);
    }
    std::sort(code.begin(), code.end());
    Mod mod = read_mod(from, std::move(code));
    if (!mod.error.empty()) {
        out.error = mod.error;
        return out;
    }
    const std::string inside = mod.folder;
    const bool has_id = mod.id != inside, has_name = mod.name != inside;
    mod.folder = folder_name(from == files ? text("name") : inside);
    if (!has_id) mod.id = mod.folder;
    if (!has_name) mod.name = mod.folder;

    // The same one is there already if it has this id, or if it has none and the name of its folder is the same.
    const auto same_name = [](const std::string& a, const std::string& b) { return _wcsicmp(from_utf8(a).c_str(), from_utf8(b).c_str()) == 0; };
    for (const auto& [file, e] : entries_) {
        const Mod* m = e.info.mod.get();
        if (!m || (m->id != mod.id && !(m->id == m->folder && same_name(m->folder, mod.folder)))) continue;
        out.replaces = file;
        out.version = m->version;
        mod.folder = m->folder;
        if (m->id == mod.id) break;
    }
    if (out.replaces.empty()) {
        const std::string name = mod.folder;
        for (int n = 2; fs::exists(mods_ / from_utf8(mod.folder), error); ++n) mod.folder = name + " " + std::to_string(n);
        if (!has_id) mod.id = mod.folder;
    }
    for (const Need& need : mod.needs) {
        const auto it = std::find_if(entries_.begin(), entries_.end(), [&](const auto& e) { return e.second.info.mod && e.second.info.mod->id == need.id; });
        const std::string what = need.id + (need.versions == "*" ? "" : " " + need.versions);
        if (it == entries_.end()) out.misses.push_back(what);
        else if (const std::string& there = it->second.info.mod->version; !need.allows(there)) out.misses.push_back(what + tr("; there is ", "，现在是 ") + (there.empty() ? tr("one without a version", "没有写版本的") : there));
    }
    out.fits = mod.is_for(games_);
    out.mod = std::make_shared<Mod>(std::move(mod));
    return out;
}

std::string ScriptHost::put(const fs::path& unpacked) {
    fs::path from;
    const Offer o = offer(unpacked, from);  // anew: things may have changed since the user has seen it
    if (!o.error.empty()) return o.error;
    const fs::path to = mods_ / from_utf8(o.mod->folder), old = unpacked / "old" / to.filename();
    std::error_code error;
    fs::create_directories(mods_, error);
    if (!o.replaces.empty()) {
        Entry& e = entries_.at(o.replaces);
        release(e);
        if (!unload(e)) return e.info.error;
        fs::create_directories(old.parent_path(), error);
        // Whatever has just read a file may still have it open.
        for (int i = 0; fs::rename(to, old, error), error; ++i, Sleep(50))
            if (i == 20) return tr("A file of the installed mod is in use. Try again, or do it before the game has loaded the mod", "已安装的 mod 有文件正被占用。请再试一次，或在游戏还没加载它时安装");
    }
    for (int i = 0; fs::rename(from, to, error), error; ++i, Sleep(50)) {
        if (i < 20) continue;
        if (!o.replaces.empty()) fs::rename(old, to, error);
        return tr("Cannot write to the mods folder", "无法写入 mods 文件夹");
    }
    if (!o.replaces.empty() && !discard_(old)) rt_.write_log(LogKind::Error, LogSource::Script, tr("The former version could not be moved to the recycle bin; it is in ", "旧版本无法移到回收站，留在了 ") + slashed(old));
    rt_.write_log(LogKind::Info, LogSource::Script, tr("Installed: ", "已安装：") + o.mod->name + (o.mod->version.empty() ? "" : " " + o.mod->version));
    scan();  // or it would start as the former version, and then once more
    return {};
}

void ScriptHost::examine(const fs::path& unpacked, std::function<void(Offer)> done) {
    run([this, unpacked, done = std::move(done)] {
        fs::path from;
        done(offer(unpacked, from));
    });
}
void ScriptHost::install(const fs::path& unpacked, std::function<void(std::string)> done) {
    run([this, unpacked, done = std::move(done)] {
        const std::string error = put(unpacked);
        if (!error.empty()) return done(error);  // perhaps the user tries again
        discard_package(unpacked);
        done(error);
    });
}
void ScriptHost::drop(const fs::path& unpacked) {
    run([unpacked] { discard_package(unpacked); });
}

void ScriptHost::release(const Entry& e) {
    if (!e.info.mod || !e.script || !releasing_.insert(&e).second) return;
    for (auto& [file, other] : entries_) {
        if (releasing_.contains(&other) || !other.script || !other.info.mod) continue;
        const auto& needs = other.info.mod->needs;
        if (std::none_of(needs.begin(), needs.end(), [&](const Need& n) { return n.id == e.info.mod->id; })) continue;
        release(other);
        unload(other);
    }
    releasing_.erase(&e);
}

void ScriptHost::adopt(const std::string& before, const std::string& id) {
    if (before == id || !on_.erase(before)) return;
    on_.insert(id);
    remember(trying_ != decltype(trying_){});
}

bool ScriptHost::draw(const std::string& file) {
    std::shared_ptr<Script> script;
    {
        std::lock_guard lock(mutex_);
        if (const auto it = drawers_.find(file); it != drawers_.end()) script = it->second;
    }
    return !script || script->draw_panel() != Script::Drawn::Busy;
}

// A new version replaces the running one only if it can be parsed.
void ScriptHost::load(Entry& e) {
    std::string source;
    const Stamp stamp = e.seen;
    if (e.info.mod && !e.info.mod->error.empty()) {
        e.loaded = stamp;
        report(e, e.info.mod->error);
        if (!e.script) e.info.state = ScriptInfo::State::Failed;
        return;
    }
    const std::string name = shown(e.info.file);
    if (!read_file(folder_ / from_utf8(e.info.file), source)) return;  // the editor is still writing; the next scan tries again
    if (source.empty() && e.script) return;                           // some editors empty the file first
    const bool again = e.loaded != Stamp{};
    e.loaded = stamp;
    if (const std::string error = check_lua(name, source); !error.empty()) {
        report(e, error);
        if (!e.script) e.info.state = ScriptInfo::State::Failed;
        return;
    }
    release(e);
    if (!unload(e)) return;
    e.info.error.clear();
    e.info.state = ScriptInfo::State::Starting;
    if (e.info.mod && e.info.mod->id != e.info.mod->folder && !memory_.empty())  // settings from before it had an id
        settings::update(memory_, [&](Json& json) {
            Json* all = json.find("options");
            if (!all || !all->find(e.info.mod->folder)) return;
            const Json old = *all->find(e.info.mod->folder);
            if (!all->find(e.info.mod->id)) all->at(e.info.mod->id) = old;
            all->erase(e.info.mod->folder);
        });
    e.script = make_lua(rt_, name, std::move(source), around(e.info));
    if (const std::string error = e.script->load(); !error.empty()) {
        report(e, error);
        if (unload(e)) e.info.state = ScriptInfo::State::Failed;
        return;
    }
    if (again) ++e.info.reloads;
}

void ScriptHost::remove(Entry& e) {
    e.info.wanted = false;
    release(e);
    if (!unload(e)) return;
    if (on_.erase(key_of(e.info))) remember(trying_ != decltype(trying_){});
    if (discard_(e.info.mod ? mods_ / from_utf8(e.info.mod->folder) : folder_ / from_utf8(e.info.file))) e.present = false;
    else report(e, tr("The file could not be deleted", "文件删除失败"));
}

bool ScriptHost::unload(Entry& e) {
    if (e.script && !e.script->unload()) {
        e.info.state = ScriptInfo::State::Stuck;
        e.info.error = tr("The game does not return from a call the script made", "脚本发起的调用一直没有从游戏返回");
        return false;
    }
    e.script.reset();
    e.info.hooks = 0;
    e.info.inputs.clear();
    e.info.state = ScriptInfo::State::Stopped;
    if (!e.info.wanted) {
        e.info.error.clear();
        e.info.reloads = 0;
        e.loaded = {};
    }
    return true;
}

void ScriptHost::refresh(Entry& e) {
    if (!e.script || e.info.state == ScriptInfo::State::Stuck) return;
    e.info.hooks = e.script->hooks();
    e.info.inputs = e.script->inputs();
    if (e.script->state() == Script::State::Running) e.info.state = ScriptInfo::State::Running;
    if (e.script->state() != Script::State::Failed) return;
    const std::string error = e.script->error();  // the script has logged it
    if (!unload(e)) return;
    e.info.state = ScriptInfo::State::Failed;
    e.info.error = error;
}

}  // namespace lens::script
