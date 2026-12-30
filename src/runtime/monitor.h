#pragma once
#include <windows.h>

#include <atomic>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>

#include "hook/hub.h"
#include "runtime/condition.h"
#include "runtime/runtime.h"

namespace lens {

// Follows calls in progress on every thread and collects finished log entries.
// Knows nothing about the engine: the runtime supplies functions that decode a call into an entry.
class Monitor {
public:
    using Decode = std::function<void(const hook::Frame&, LogEntry&)>;
    struct Target {
        Handle key{};
        std::string label;
        hook::Point address;
        hook::Signature signature;
        hook::MakeDetour detour;  // may be empty
        Decode enter, leave;
        std::string names;  // what a condition can refer to
        int shared = 0;
        std::function<bool(const hook::Frame&)> hidden;  // may be empty; true for calls the user filtered out
        bool internal = false;  // the game's own log, not a method the user picked. Logs every call that is not `hidden`, and nothing about its end
    };

    explicit Monitor(hook::Hub& hub) : hub_(hub) {}

    std::string add(Target target);
    void remove(Handle key);
    void set_condition(Handle key, std::shared_ptr<const Condition> condition);  // null: log every call
    std::vector<WatchInfo> list();
    void take(std::vector<LogEntry>& out);

    // Is told about each entry as soon as it is there, on the thread it comes from. It must not use this object.
    void set_sink(std::function<void(const LogEntry&)> sink);
    void write(LogEntry entry);  // adds a line that does not come from a hook
    void stop();

private:
    struct Quota {  // rate limit
        std::atomic<std::uint64_t> second{0};
        std::atomic<int> used{0};
        bool take(int most);
    };
    struct Watch : hook::Hub::Listener {
        Monitor* owner;
        Target target;
        std::atomic<std::uint64_t> calls{0}, skipped{0}, unmatched{0};
        std::atomic<std::shared_ptr<const Condition>> condition;
        Quota shown, hidden, undecided;
        bool admit(const hook::Frame& frame);
        void enter_internal(const hook::Frame& frame);
        void enter(const hook::Frame& frame) override;
        void leave(const hook::Frame& frame) override;
    };
    struct Undecided {  // whether the entry is kept depends on what the call returns
        std::shared_ptr<const Condition> condition;
        Condition::Values values;
    };
    struct Active {
        const std::uintptr_t* slots;
        Watch* watch;
        std::int64_t start;
        std::unique_ptr<LogEntry> entry;
        std::unique_ptr<Undecided> undecided;
    };

    void drop_dead(std::vector<Active>& stack, std::uintptr_t live_from);  // needs mutex_
    void push(LogEntry entry);                                            // needs mutex_

    hook::Hub& hub_;
    std::mutex mutex_;
    std::vector<std::shared_ptr<Watch>> watches_, retired_;
    std::map<DWORD, std::vector<Active>> active_;
    std::deque<LogEntry> log_;
    std::function<void(const LogEntry&)> sink_;
    std::uint64_t next_id_ = 1;
};

}  // namespace lens
