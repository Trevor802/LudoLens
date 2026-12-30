#pragma once
#include <mutex>
#include <utility>
#include <vector>

#include "runtime/runtime.h"

// What scripts and the panel want of each other. Here is what scripts want the panel to do. They ask on the game's main thread, and the panel's thread takes it.
namespace lens::requests {

struct Request {
    ObjectPtr object;               // null: the owner's frame goes away
    bool open = false;              // show the object in the panel too, instead of only drawing a frame around it
    const void* owner = nullptr;    // the script
};

inline std::mutex g_mutex;
inline std::vector<Request> g_waiting;

inline void post(Request r) {
    std::lock_guard lock(g_mutex);
    g_waiting.push_back(std::move(r));
}
inline std::vector<Request> take() {
    std::lock_guard lock(g_mutex);
    return std::exchange(g_waiting, {});
}

// The other way round: the object that the panel shows, or null.
inline ObjectPtr g_selected;
inline void select(const ObjectPtr& object) {
    ObjectPtr before;  // let go of after the lock
    std::lock_guard lock(g_mutex);
    if (g_selected != object) before = std::exchange(g_selected, object);
}
inline ObjectPtr selected() {
    std::lock_guard lock(g_mutex);
    return g_selected;
}

}  // namespace lens::requests
