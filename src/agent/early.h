#pragma once
#include <memory>
#include <string>

namespace lens {

// For a game that LudoLens has started itself: the agent is in the process before the engine is. Waits until the engine
// can be used and has the game stand still there, so that mods are in place before the game's own scripts begin.
//
// Unity tells its scripts about the first scene right before it loads it, with everything else in place. Unreal has no
// such moment that could be seen from outside, so there it is the first time that the game reads its messages.
class EarlyStart {
public:
    EarlyStart() = default;
    ~EarlyStart() { let_go(); }
    EarlyStart(const EarlyStart&) = delete;

    // False if the game never got that far. The main thread is held afterwards, but runs what is posted to it.
    bool wait(std::string& error);
    void let_go();  // the game goes on
    // Cleans up, after let_go(), or if there was no early start at all. False if the game may still return through our code,
    // so that the DLL must stay loaded.
    static bool finished();
};

}  // namespace lens
