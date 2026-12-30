#pragma once
#include <chrono>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

#include "runtime/runtime.h"

namespace lens {

// Keeps in the settings of a game which methods the user monitors, with their conditions, to go on with them the next time.
// While they are on trial it says so there: if the game ends right after they were restored, perhaps because of them,
// they are not restored by themselves the next time.
class WatchMemory {
public:
    struct Waiting {  // one that is not monitored at the moment
        std::size_t id{};
        std::string label, condition;
        std::string problem;  // empty: its class is not loaded
    };

    WatchMemory(IRuntime& rt, std::filesystem::path file);

    // These run on the main thread.
    void restore();  // starts those whose class is there
    void add(const std::vector<MethodHit>& started);
    void stop(const std::vector<Handle>& methods);  // stops monitoring them, for good
    void set_condition(Handle method, const std::string& condition);  // one that was accepted
    void forget(const std::vector<std::size_t>& ids);

    // The rest may be called from any thread.
    std::vector<Waiting> waiting(const std::vector<WatchInfo>& watches) const;
    bool waits_for(const std::vector<ClassInfo>& classes) const;  // whether restore() could do something
    bool held_back() const;  // because the game ended right after the last time
    void allow();            // the user wants them nevertheless
    void end_trial(bool now = false);  // if its time is over

private:
    struct Entry {
        std::string cls, image, method, condition;
        std::vector<std::string> params;  // their types
        std::size_t id{};
        Handle handle{};  // null until it is monitored
        std::string label{}, problem{};
    };
    Entry* find(Handle method, const std::vector<WatchInfo>& watches);
    void save();

    IRuntime& rt_;
    const std::filesystem::path file_;
    mutable std::mutex mutex_;
    std::vector<Entry> entries_;
    std::size_t next_id_ = 1;
    bool held_back_ = false, failed_ = false;
    std::chrono::steady_clock::time_point trial_{};  // when it ends; zero if there is none
};

}  // namespace lens
