#pragma once
#include <cstdint>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "runtime/runtime.h"

namespace lens {

// One visible line of the hierarchy: a scene, or a GameObject in it. In Unreal games: a level, or an actor in it.
struct SceneRow {
    ObjectPtr object;  // null for a scene
    std::string name;
    int depth{};
    int children{};
    bool open{};
    bool active{};  // together with all its parents
    bool match{};   // found by the search, rather than a parent of something found
};

struct SceneRequest {
    std::uint64_t revision{};           // a new number starts over
    std::set<const void*> open;         // unfolded objects, by identity
    std::set<std::string> folded;       // scenes
    std::string search;                 // if not empty: only matches and their parents, all unfolded
    bool rescan{};                      // look for new root objects now
};

struct SceneTree {
    bool done{};  // otherwise ask again; the work is spread over several frames
    std::vector<SceneRow> rows;
    std::size_t objects{};  // in all scenes, without those the game has marked as hidden
    bool cut{};             // more matches than are listed
    std::string error;
};

// What the frame in the game shows.
struct FrameState {
    enum Kind { None, Renderers, Colliders, Ui, Position } kind = None;
    std::size_t parts{};
    bool turned{};  // the frame turns with the object; if not, it lies along the axes of the world
    bool dashed{};  // what is hidden behind something is drawn as dashes
    std::size_t hiders{};  // drawn to find that out, where the engine does not tell
    bool close{};  // the camera is in the frame or right in front of it, so its edges may be out of view
    std::string error;
    double milliseconds{};  // spent per frame of the game
};

// A line of the frame that the panel has to draw. Positions are shares of the game's picture, from the top left.
struct FrameLine {
    float x0{}, y0{}, x1{}, y1{};
};
// Lines of scripts, in the same way; see agent/drawings.h.
struct DrawnLine : FrameLine {
    std::uint32_t color{};
};
constexpr std::size_t kMostDrawn = 30000;  // in one picture
inline bool in_picture(const FrameLine& l) {
    return !((l.x0 < 0 && l.x1 < 0) || (l.x0 > 1 && l.x1 > 1) || (l.y0 < 0 && l.y1 < 0) || (l.y0 > 1 && l.y1 > 1));
}
struct DrawnView {
    std::vector<DrawnLine> lines;
    double milliseconds{};
    std::string error;
};
struct FrameView {
    FrameState state;
    std::vector<FrameLine> lines;
};

// The GameObjects of the loaded scenes, and a frame around one of them that the game itself draws.
// Only uses IRuntime, so it does not depend on the backend. See agent/actor_tree.h and agent/actor_frame.h for Unreal games. Everything except frame_state() must run on the main thread.
class Scene {
public:
    explicit Scene(IRuntime& rt);
    ~Scene();

    SceneTree walk(const SceneRequest& request);
    // The object and its parents, outermost first, for a GameObject or a component. Empty for anything else.
    std::vector<ObjectPtr> path_to(const ObjectPtr& object);

    // Draws a frame around a GameObject, or that of a component, until another call. Null removes it.
    // False if the object is neither; then nothing changes.
    bool frame(const ObjectPtr& object);
    FrameState frame_state() const;
    // In Unreal games the panel draws the frame: this tells where, at this moment.
    FrameView frame_lines();
    // Where the lines are that scripts have drawn. Forgets those whose objects are gone.
    DrawnView drawn_lines();
    // Tells agent/sounds.h where the sounds of scripts are, seen from the camera. Returns what is in the way, or an empty text.
    std::string place_sounds();
    // Removes everything that was added to the game.
    void close();

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};

}  // namespace lens
