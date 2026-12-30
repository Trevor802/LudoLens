#pragma once
#include <atomic>
#include <memory>
#include <string>

#include "runtime/runtime.h"

namespace lens {

// Stops the time of the game while the user works in the panel, with the engine's own means: Unity's Time.timeScale, or
// SetGamePaused in Unreal. The game's thread goes on, so everything in the panel still works.
class GamePause {
public:
    explicit GamePause(IRuntime& rt);
    ~GamePause();  // lets the game go on
    GamePause(const GamePause&) = delete;

    // Whether the game should stand still now. To be called again and again, by the thread of the panel.
    void want(bool pause);
    std::string error() const;  // why it does not work, or empty

    static bool paused() { return paused_; }  // by this, not by the game

private:
    struct Engine;  // main thread
    const std::shared_ptr<Engine> engine_;
    bool wanted_ = false;
    unsigned long long tried_ = 0;
    static inline std::atomic<bool> paused_{false};
};

}  // namespace lens
