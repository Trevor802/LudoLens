#include "agent/game_pause.h"

#include <windows.h>

#include <mutex>
#include <optional>
#include <utility>
#include <vector>

#include "agent/main_thread.h"
#include "common/language.h"
#include "hook/hub.h"

namespace lens {
namespace {

// Milliseconds. An Unreal game cannot pause before its level has a player, and the next level starts without the pause.
constexpr ULONGLONG kRetry = 500;

// While the game stands still, its own code and scripts find the time scale that would hold without the pause, and what
// they set is kept for later. Else a script that is ticked in the panel would take the 0 for the normal speed and put
// that back when it ends, and a game that sets its speed would run on.
struct Setter final : CallObserver {
    std::shared_ptr<std::atomic<double>> scale;
    void enter(Call& call) override {
        const double value = call.argument(0).real;
        if (call.set_argument(0, Value::of(0.0, true)).empty()) *scale = value;
    }
    void leave(Call&) override {}
};
struct Getter final : CallObserver {
    std::shared_ptr<std::atomic<double>> scale;
    void enter(Call&) override {}
    void leave(Call& call) override { call.set_result(Value::of(scale->load(), true)); }
};

}  // namespace

struct GamePause::Engine {
    explicit Engine(IRuntime& runtime) : rt(runtime) {}
    IRuntime& rt;
    mutable std::mutex mutex;
    std::string error;  // needs the mutex
    bool on = false;

    // Unity
    const std::shared_ptr<std::atomic<double>> scale = std::make_shared<std::atomic<double>>(1.0);
    std::shared_ptr<Setter> setter;
    std::shared_ptr<Getter> getter;

    void set(bool pause) {
        if (on && level_gone()) paused_ = on = ours = false;
        if (pause == on) return;
        std::string problem;
        if (rt.features().actors) problem = pause ? pause_unreal() : resume_unreal();
        else problem = pause ? pause_unity() : resume_unity();
        on = pause && problem.empty();
        paused_ = on;
        std::lock_guard lock(mutex);
        error = std::move(problem);
    }

    std::optional<MethodInfo> method(const ClassInfo& cls, const char* name) {
        if (cls.handle)
            for (const auto& m : rt.methods(cls))
                if (m.has_code && m.name == name) return m;
        return {};
    }
    static std::string missing() { return tr("The game was built without the function for this", "游戏裁剪掉了需要的函数"); }

    std::string pause_unity() {
        const ClassInfo time = rt.find_class("UnityEngine.Time");
        const auto get = method(time, "get_timeScale"), set = method(time, "set_timeScale");
        if (!get || !set) return missing();
        const CallResult before = rt.call(nullptr, *get, {});
        if (!before.error.empty()) return before.error;
        *scale = before.value.real;
        setter = std::make_shared<Setter>(), getter = std::make_shared<Getter>();
        setter->scale = getter->scale = scale;
        // Both or none: a script must not read a 0 that it cannot put back.
        if (!rt.observe(time, *set, setter).empty() || !rt.observe(time, *get, getter).empty()) let_go();
        const hook::Hub::Quiet guard;  // past the two
        CallResult done = rt.call(nullptr, *set, {Value::of(0.0, true)});
        if (!done.error.empty()) let_go();
        return done.error;
    }
    std::string resume_unity() {
        const ClassInfo time = rt.find_class("UnityEngine.Time");
        const auto get = method(time, "get_timeScale"), set = method(time, "set_timeScale");
        if (!get || !set) return missing();
        let_go();
        const hook::Hub::Quiet guard;
        // Something has set it past the two, such as the user in the panel. That holds.
        if (const CallResult now = rt.call(nullptr, *get, {}); now.error.empty() && now.value.real != 0) return {};
        return rt.call(nullptr, *set, {Value::of(scale->load(), true)}).error;
    }
    void let_go() {
        if (setter) rt.unobserve(setter.get());
        if (getter) rt.unobserve(getter.get());
        setter = nullptr, getter = nullptr;
    }

    // The engine wants any object of the level that is played. The one of the player is always in it.
    ObjectPtr player() {
        const ClassInfo cls = rt.find_class("Engine.PlayerController");
        std::vector<Value> all;
        if (!cls.handle) return nullptr;
        rt.objects(cls, all);
        for (const auto& f : rt.fields(cls)) {
            if (f.name != "Player") continue;
            for (const Value& p : all)
                if (p.object && rt.life_of(p.object) == Life::Unity && rt.get(p.object, f).value.object) return p.object;
        }
        return nullptr;
    }
    bool ours = false;  // rather than the game's own pause
    ObjectPtr paused_player;
    // Only then is it paused anew. A game that goes on by itself in the same level has a reason to.
    bool level_gone() { return paused_player && rt.life_of(paused_player) != Life::Unity; }

    std::string set_unreal(bool pause, bool& was) {
        const ClassInfo cls = rt.find_class("Engine.GameplayStatics");
        const auto is = method(cls, "IsGamePaused"), set = method(cls, "SetGamePaused");
        if (!is || !set) return missing();
        Value world;
        world.kind = Value::Kind::Object;
        world.object = player();
        paused_player = pause ? world.object : nullptr;
        if (!world.object) return tr("The game has no player yet", "游戏里还没有玩家");
        const hook::Hub::Quiet guard;
        const CallResult now = rt.call(nullptr, *is, {world});
        if (!now.error.empty()) return now.error;
        was = now.value.truth;
        if (was == pause) return {};
        const CallResult done = rt.call(nullptr, *set, {world, Value::of(pause)});
        if (!done.error.empty()) return done.error;
        return rt.call(nullptr, *is, {world}).value.truth == pause ? "" : tr("The game does not allow it right now", "游戏现在不允许暂停");
    }
    std::string pause_unreal() {
        bool was = false;
        std::string problem = set_unreal(true, was);
        ours = problem.empty() && !was;
        return problem;
    }
    std::string resume_unreal() {
        bool was = false;
        // Without a player there is another level by now, and that one is not paused.
        if (std::exchange(ours, false) && player()) return set_unreal(false, was);
        return {};
    }
};

GamePause::GamePause(IRuntime& rt) : engine_(std::make_shared<Engine>(rt)) {}
GamePause::~GamePause() { want(false); }

void GamePause::want(bool pause) {
    const bool again = pause && GetTickCount64() - tried_ > kRetry;
    if (pause == wanted_ && !again) return;
    wanted_ = pause;
    tried_ = GetTickCount64();
    main_thread::post([engine = engine_, pause] { engine->set(pause); });
}

std::string GamePause::error() const {
    std::lock_guard lock(engine_->mutex);
    return wanted_ ? engine_->error : "";
}

}  // namespace lens
