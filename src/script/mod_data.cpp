#include "script/mod_data.h"

#include <windows.h>

#include <map>

#include "common/settings.h"
#include "script/files.h"

namespace lens::script::mod_data {
namespace {

constexpr ULONGLONG kPatience = 3000;  // a script that is stuck must not prevent backups for ever

struct Follower {
    std::uint64_t until = 0;
    ULONGLONG since = 0;  // when it was last up to date
};
struct State {
    std::recursive_mutex mutex;
    saves::Watch watch;
    std::uint64_t written = 0, restored = 0;
    std::map<const void*, Follower> followers;
};
State& state() {
    static State s;
    return s;
}

}  // namespace

std::filesystem::path file(const std::filesystem::path& saves, const std::string& slot, const std::string& key) { return saves / "mods" / from_utf8(slot) / from_utf8(key + ".json"); }

void watch(const saves::Place& place) {
    std::lock_guard lock(state().mutex);
    state().watch.on(place);
}

std::uint64_t written() {
    State& s = state();
    std::lock_guard lock(s.mutex);
    if (!s.watch.changed()) return s.written;
    for (auto& [script, f] : s.followers)
        if (f.until >= s.written) f.since = GetTickCount64();
    return ++s.written;
}

void follow(const void* script, std::uint64_t until) {
    std::lock_guard lock(state().mutex);
    state().followers[script].until = until;
}

void leave(const void* script) {
    std::lock_guard lock(state().mutex);
    state().followers.erase(script);
}

bool behind() {
    State& s = state();
    std::lock_guard lock(s.mutex);
    const std::uint64_t now = written();
    for (const auto& [script, f] : s.followers)
        if (f.until < now && GetTickCount64() - f.since < kPatience) return true;
    return false;
}

std::uint64_t restored() {
    std::lock_guard lock(state().mutex);
    return state().restored;
}

bool write(const std::filesystem::path& file, const Json& data, std::uint64_t read_at) {
    std::lock_guard lock(state().mutex);
    return read_at != state().restored || settings::update(file, [&](Json& json) { json = data; });
}

Hold::Hold() : lock_(state().mutex) {}
void Hold::replaced() { ++state().restored; }

}  // namespace lens::script::mod_data
