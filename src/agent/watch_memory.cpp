#include "agent/watch_memory.h"

#include <algorithm>
#include <map>
#include <set>

#include "common/language.h"
#include "common/settings.h"

namespace lens {
namespace {

constexpr auto kTrial = std::chrono::seconds(10);

std::vector<std::string> params_of(const MethodInfo& m) {
    std::vector<std::string> out;
    for (const auto& p : m.params) out.push_back(p.type);
    return out;
}

std::string label_of(const std::string& cls, const std::string& method) { return cls.substr(cls.find_last_of('.') + 1) + "." + method; }

}  // namespace

WatchMemory::WatchMemory(IRuntime& rt, std::filesystem::path file) : rt_(rt), file_(std::move(file)) {
    const Json json = settings::read(file_);
    if (const Json* list = json.find("watches"))
        for (const Json& e : list->items) {
            const std::string cls = e.text_of("class"), method = e.text_of("method");
            if (!cls.empty() && !method.empty()) entries_.push_back({cls, e.text_of("assembly"), method, e.text_of("condition"), e.texts_of("parameters"), next_id_++, nullptr, label_of(cls, method)});
        }
    held_back_ = !entries_.empty() && settings::on_trial(json, "watches");
}

// Needs mutex_.
void WatchMemory::save() {
    Json list;
    list.kind = Json::Kind::List;
    for (const auto& e : entries_) {
        Json& item = list.items.emplace_back();
        item.at("class") = Json::of(e.cls);
        item.at("assembly") = Json::of(e.image);
        item.at("method") = Json::of(e.method);
        item.put("parameters", Json::of(e.params));
        item.put("condition", Json::of(e.condition));
    }
    const bool ok = settings::update(file_, [&](Json& json) {
        json.put("watches", list);
        settings::set_trial(json, "watches", (held_back_ || trial_ != decltype(trial_){}) && !entries_.empty());
    });
    if (!ok && !failed_) rt_.write_log(LogKind::Warning, LogSource::Script, tr("What is monitored could not be saved for the next time", "监听的方法保存失败，下次不会自动恢复"));
    failed_ = !ok;
}

// Needs mutex_. An Unreal class that was loaded again has new functions, which are known by their names then.
WatchMemory::Entry* WatchMemory::find(Handle method, const std::vector<WatchInfo>& watches) {
    const auto watch = std::find_if(watches.begin(), watches.end(), [&](const WatchInfo& w) { return w.method == method; });
    if (watch == watches.end()) return nullptr;
    Entry* by_name = nullptr;
    for (auto& e : entries_) {
        if (!e.handle || e.label != watch->label) continue;
        if (e.handle == method) return &e;
        if (std::none_of(watches.begin(), watches.end(), [&](const WatchInfo& w) { return w.method == e.handle; })) by_name = &e;
    }
    return by_name;
}

void WatchMemory::restore() {
    std::lock_guard lock(mutex_);
    if (held_back_) {
        rt_.write_log(LogKind::Warning, LogSource::Script,
                      tr("The last time the game ended right after monitoring had been restored, so it is not now. The list \"Monitoring\" can start it: ",
                         "上次恢复监听后游戏很快就结束了，所以这次没有自动恢复。可以在“监听中”列表里手动恢复，数量：") + std::to_string(entries_.size()));
        return;
    }
    std::map<std::pair<std::string, std::string>, std::vector<Entry*>> by_class;
    for (auto& e : entries_)
        if (!e.handle && e.problem.empty()) by_class[{e.cls, e.image}].push_back(&e);
    std::size_t done = 0;
    std::string refused;
    for (const auto& [name, entries] : by_class) {
        ClassInfo cls = rt_.find_class(name.first);
        if (!cls.handle) continue;
        if (cls.image != name.second)  // there may be another one of that name
            for (const auto& c : rt_.classes())
                if (c.image == name.second && name.first.ends_with(c.name) && rt_.script_name(c) == name.first) {
                    cls = c;
                    break;
                }
        const std::vector<MethodInfo> methods = rt_.methods(cls);
        for (Entry* e : entries) {
            const MethodInfo* found = nullptr;
            int same = 0;
            for (const auto& m : methods) {
                if (m.name != e->method) continue;
                if (params_of(m) == e->params) {
                    found = &m;
                    same = 1;
                    break;
                }
                found = &m;
                ++same;
            }
            if (same != 1) e->problem = tr("The class no longer has this method", "类里已经没有这个方法");
            else {
                if (trial_ == decltype(trial_){}) {
                    trial_ = std::chrono::steady_clock::now() + kTrial;
                    save();
                }
                e->problem = rt_.watch(cls, *found);
            }
            if (!e->problem.empty()) {
                refused += "\n" + e->label + ": " + e->problem;
                continue;
            }
            ++done;
            e->handle = found->handle;
            e->label = cls.name + "." + found->name;
            if (e->condition.empty()) continue;
            if (const std::string error = rt_.set_condition(e->handle, e->condition); !error.empty())
                refused += "\n" + e->label + tr(", without its condition ", "，没能用上条件 ") + e->condition + ": " + error;
        }
    }
    if (done) rt_.write_log(LogKind::Info, LogSource::Script, tr("Monitored again as the last time. Methods: ", "已恢复上次的监听，方法数量：") + std::to_string(done));
    if (!refused.empty()) rt_.write_log(LogKind::Warning, LogSource::Script, tr("Not monitored as the last time:", "以下监听没能恢复：") + refused);
}

void WatchMemory::add(const std::vector<MethodHit>& started) {
    std::lock_guard lock(mutex_);
    for (const auto& [cls, m] : started) {
        const std::string label = cls.name + "." + m.name;
        if (std::any_of(entries_.begin(), entries_.end(), [&](const Entry& e) { return e.handle == m.handle && e.label == label; })) continue;
        Entry e{rt_.script_name(cls), cls.image, m.name, "", params_of(m), next_id_++, m.handle, label};
        // One that waited, or whose class was loaded again.
        std::erase_if(entries_, [&](const Entry& o) { return o.cls == e.cls && o.image == e.image && o.method == e.method && o.params == e.params; });
        entries_.push_back(std::move(e));
    }
    if (!started.empty()) save();
}

void WatchMemory::stop(const std::vector<Handle>& methods) {
    std::lock_guard lock(mutex_);
    const auto watches = rt_.watches();
    std::set<std::size_t> gone;
    for (const Handle m : methods) {
        if (const Entry* e = find(m, watches)) gone.insert(e->id);
        rt_.unwatch(m);
    }
    if (std::erase_if(entries_, [&](const Entry& e) { return gone.contains(e.id); })) save();
}

void WatchMemory::set_condition(Handle method, const std::string& condition) {
    std::lock_guard lock(mutex_);
    Entry* e = find(method, rt_.watches());
    if (!e) return;
    e->condition = condition;
    save();
}

void WatchMemory::forget(const std::vector<std::size_t>& ids) {
    std::lock_guard lock(mutex_);
    const auto watches = rt_.watches();
    const auto wanted = [&](const Entry& e) { return std::find(ids.begin(), ids.end(), e.id) != ids.end(); };
    for (const auto& e : entries_)  // the runtime waits for a class that was unloaded, too
        if (wanted(e) && e.handle && std::none_of(watches.begin(), watches.end(), [&](const WatchInfo& w) { return w.method == e.handle; })) rt_.unwatch(e.handle);
    std::erase_if(entries_, wanted);
    if (entries_.empty()) held_back_ = false;
    save();
}

std::vector<WatchMemory::Waiting> WatchMemory::waiting(const std::vector<WatchInfo>& watches) const {
    std::lock_guard lock(mutex_);
    std::set<std::string> labels;
    for (const auto& w : watches) labels.insert(w.label);
    std::vector<Waiting> out;
    for (const auto& e : entries_)
        if (!e.handle || !labels.contains(e.label)) out.push_back({e.id, e.label, e.condition, e.problem});
    return out;
}

bool WatchMemory::waits_for(const std::vector<ClassInfo>& classes) const {
    std::lock_guard lock(mutex_);
    if (held_back_) return false;
    std::set<std::string> names;
    for (const auto& e : entries_)
        if (!e.handle && e.problem.empty()) names.insert(e.cls.substr(e.cls.find_last_of('.') + 1));
    return !names.empty() && std::any_of(classes.begin(), classes.end(), [&](const ClassInfo& c) { return names.contains(c.name); });
}

bool WatchMemory::held_back() const {
    std::lock_guard lock(mutex_);
    return held_back_;
}

void WatchMemory::allow() {
    std::lock_guard lock(mutex_);
    held_back_ = false;
    save();
}

void WatchMemory::end_trial(bool now) {
    std::lock_guard lock(mutex_);
    if (trial_ == decltype(trial_){} || (!now && std::chrono::steady_clock::now() < trial_)) return;
    trial_ = {};
    save();
}

}  // namespace lens
