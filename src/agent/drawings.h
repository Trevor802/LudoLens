#pragma once
#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

#include "runtime/runtime.h"

// Lines that scripts have put into the world of the game. Scene tells where they are in the picture, and the panel draws them.
namespace lens::drawings {

struct Drawing {
    std::shared_ptr<const std::vector<double>> lines;  // six numbers for each: from x, y, z, to x, y, z
    ObjectPtr on;                // the lines are given along the axes of this object and move with it; null: those of the world
    std::uint32_t color{};       // 0xRRGGBB
    const void* owner{};         // the script
};

inline std::mutex g_mutex;
inline std::map<int, Drawing> g_all;
inline int g_last = 0;
inline std::atomic<std::size_t> g_count{0};

inline int add(Drawing d) {
    std::lock_guard lock(g_mutex);
    g_all.emplace(++g_last, std::move(d));
    g_count = g_all.size();
    return g_last;
}
// Other lines in place of the old ones. False if it is gone, as when its object was destroyed.
inline bool change(int id, const void* owner, std::vector<double> lines) {
    auto fresh = std::make_shared<const std::vector<double>>(std::move(lines));
    std::lock_guard lock(g_mutex);
    const auto it = g_all.find(id);
    if (it == g_all.end() || it->second.owner != owner) return false;
    it->second.lines = std::move(fresh);
    return true;
}
template <class Is> void remove_if(Is is) {
    std::map<int, Drawing> gone;  // destroyed after the lock
    std::lock_guard lock(g_mutex);
    for (auto it = g_all.begin(); it != g_all.end();) {
        const auto next = std::next(it);
        if (is(it->first, it->second)) gone.insert(g_all.extract(it));
        it = next;
    }
    g_count = g_all.size();
}
inline std::map<int, Drawing> all() {
    std::lock_guard lock(g_mutex);
    return g_all;
}
inline bool any() { return g_count > 0; }

}  // namespace lens::drawings
