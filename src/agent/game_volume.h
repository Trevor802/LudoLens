#pragma once
#include <condition_variable>
#include <mutex>
#include <optional>
#include <thread>

namespace lens {

// The volume of the game as Windows keeps it: the same that the volume mixer shows, so a change in one is seen in the
// other, and Windows remembers it for the next start. It holds for all sound of this process, also what Lens.play plays.
// Windows is asked on a thread of its own, as that can take a while, and only while somebody looks.
class GameVolume {
public:
    struct State {
        int percent = 100;
        bool muted = false;
        bool exists = false;  // Windows knows it only once the game has opened a sound device
        bool operator==(const State&) const = default;
    };

    GameVolume() = default;
    ~GameVolume();
    GameVolume(const GameVolume&) = delete;

    // To be called with every frame that shows it. Null until Windows has answered for the first time.
    std::optional<State> look();
    void set(int percent, bool muted);

private:
    void run();

    std::mutex mutex_;
    std::condition_variable wake_;
    std::thread thread_;
    std::optional<State> state_, wanted_;
    unsigned long long looked_at_ = 0;
    bool ending_ = false;
};

}  // namespace lens
