#pragma once
#include <windows.h>

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "hook/hook.h"

namespace lens::hook {

// Where calls are caught.
struct Point {
    void* target{};
    bool pointer{};  // see Hook::install
    // One function may run many others, like an interpreter does. Then this tells which one a call is for, and `key` which one is wanted.
    const void* (*key_of)(const Frame&){};
    const void* key{};
    Point(void* function = nullptr) : target(function) {}
    bool operator==(const Point& p) const { return target == p.target && key == p.key; }
};

// Lets several listeners share the hook of one function, and knows which hooked calls are in progress.
class Hub {
public:
    // Called on whatever thread makes the call. A listener may see `leave` without `enter` if it was
    // attached in between, and `enter` without `leave` if the call ended with an exception.
    class Listener {
    public:
        virtual ~Listener() = default;
        virtual void enter(const Frame& frame) = 0;
        virtual void leave(const Frame& frame) = 0;
    };

    // While one exists, hooked calls made by this thread are not reported to anyone.
    class Quiet {
    public:
        Quiet();
        ~Quiet();
        Quiet(const Quiet&) = delete;
    };

    Hub() = default;
    Hub(const Hub&) = delete;

    // Returns an empty string on success.
    std::string attach(const Point& point, const Signature& signature, std::shared_ptr<Listener> listener, const MakeDetour& detour = {});
    void detach(const Listener* listener);

    // Removes every hook. False while a hooked call is still running somewhere; try again later.
    bool stop();

private:
    using Listeners = std::vector<std::shared_ptr<Listener>>;
    struct Site {
        Hub* hub;
        void* target;
        const void* (*key_of)(const Frame&);
        Signature signature;
        std::unique_ptr<Hook> hook;
        std::atomic<std::shared_ptr<const std::map<const void*, Listeners>>> listeners;  // by Point::key
        template <class F> void each(const Frame& frame, F&& visit) const;
    };

    static void on_enter(void* user, const Frame& frame);
    static void on_leave(void* user, const Frame& frame);
    void retire(std::size_t index);  // needs mutex_

    std::mutex mutex_;
    std::vector<std::unique_ptr<Site>> sites_, retired_;  // calls in progress still refer to retired ones
    bool started_ = false;

    std::mutex active_mutex_;
    std::map<DWORD, std::vector<const std::uintptr_t*>> active_;  // calls in progress, by thread
};

}  // namespace lens::hook
