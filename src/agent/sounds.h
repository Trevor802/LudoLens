#pragma once
#include <array>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "runtime/runtime.h"

// Sounds that scripts play. LudoLens plays them itself, whatever the game uses for its own, so the volume settings of the
// game do not apply to them. Files are read by Windows: WAV, MP3, M4A, FLAC and what else it knows.
// Scene tells where they are, seen from the camera. All of this may be called from any thread.
namespace lens::sounds {

using Point = std::array<double, 3>;

// What a script asks for. Lengths are in units of the game.
struct Sound {
    std::filesystem::path file;
    double volume = 1, pitch = 1;
    bool loop = false, paused = false;
    std::optional<Point> at;  // a place in the world
    ObjectPtr on;             // or an object that it moves with; neither: the same in both ears
    ObjectPtr ear;            // what it is heard from; null: the camera. Left and right are always those of the camera.
    double close = 2, reach = 50;  // full volume up to there, and silence from there on
    const void* owner{};      // the script
    std::string script;       // its name, for messages

    bool placed() const { return at || on; }
};

// The file is read in the background; the sound starts as soon as that is done and its place is known.
int add(Sound sound);
struct Change {
    std::optional<double> volume, pitch;
    std::optional<bool> paused;
    std::optional<Point> at;
};
bool change(int id, const void* owner, const Change& change);  // false if it has ended
bool playing(int id, const void* owner);                       // also while it is paused or not read yet
void stop(int id, const void* owner);
void stop_all(const void* owner);

bool any();
// Forgets what has ended; meant to be called often while there are any.
void update();
std::vector<std::string> take_messages();  // what went wrong, for the log

// Those that have a place.
struct Placed {
    int id{};
    std::optional<Point> at;
    ObjectPtr on, ear;
};
std::vector<Placed> placed();
// Where it is, seen from the ear: to the right, up, ahead. Null if nobody can tell: then it stays where it was, or is
// heard in the middle.
void place(int id, const std::optional<Point>& seen);
void lost(int id);  // its object was destroyed: it plays to its end where it was, but does not start again

// How loud a sound is in the left and the right ear.
std::array<double, 2> loudness(const Point& seen, double close, double reach);

// Before the DLL is unloaded. Nothing plays after that.
void shutdown();

}  // namespace lens::sounds
