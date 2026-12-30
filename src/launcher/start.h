#pragma once
#include <atomic>
#include <functional>
#include <thread>

#include "launcher/games.h"

namespace launcher {

// Starts a game and injects as soon as its process exists. The store decides when that is: it may update the game first,
// or ask something. Some games end at once and have their store start them again, so a new process is followed, too.
class Start {
public:
    enum class State { Waiting, Injected, Ready, Failed, NotStarted, NoGame };
    using Inject = std::function<int(DWORD pid, bool x86)>;  // gives an InjectResult

    Start(Game game, Inject inject);
    ~Start();  // stops waiting; the game itself is left alone
    Start(const Start&) = delete;

    const Game& game() const { return game_; }
    State state() const { return state_; }
    bool over() const { return state_ > State::Injected; }
    int result() const { return result_; }  // of the injection, when it failed
    DWORD pid() const { return pid_; }

private:
    void run();

    const Game game_;
    const Inject inject_;
    std::atomic<State> state_{State::Waiting};
    std::atomic<int> result_{0};
    std::atomic<DWORD> pid_{0};
    std::atomic<bool> stop_{false};
    std::thread worker_;
};

}  // namespace launcher
