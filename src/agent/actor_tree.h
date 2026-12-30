#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

#include "agent/scene.h"

namespace lens {

// The hierarchy of an Unreal game: its levels, the actors in them, and what is attached to these.
// Levels do not tell what is in them, so this goes through all objects of the game, a part of them each frame.
class ActorTree {
public:
    explicit ActorTree(IRuntime& rt) : rt_(rt) {}
    SceneTree walk(const SceneRequest& request);
    std::vector<ObjectPtr> path_to(const ObjectPtr& object);

private:
    struct Node {
        Placed actor;
        std::vector<std::size_t> children;
    };
    struct Level {
        std::string name;
        bool main{};
        std::vector<std::size_t> roots;
    };
    void end_scan();
    bool sort_some();  // false when `found_` is in order
    bool build_some();  // false when `nodes_` and `levels_` are those of `found_`
    // The next place in `levels_` and below, or false at the end.
    bool list_one(const SceneRequest& request);

    IRuntime& rt_;
    std::vector<Node> nodes_;
    std::vector<Level> levels_;

    std::vector<Placed> found_;
    std::size_t at_ = 0;
    double cost_ = 0, due_ = 0;  // milliseconds
    bool walking_ = false, scanning_ = false, sorting_ = false;
    std::size_t sorted_ = 0, run_ = 0;  // so far; and how many in a row are in order, or 0 at first
    std::size_t left_ = 0, right_ = 0;  // of the two runs being merged into `merged_`
    std::vector<Placed> merged_;

    enum class Build { No, Clear, Nodes, Links, Forget } building_ = Build::No;
    std::size_t built_ = 0;
    std::unordered_map<const void*, std::size_t> known_;     // the place of an actor in `nodes_`
    std::map<const void*, std::size_t> level_places_;
    std::uint64_t revision_ = 0;

    struct Open {
        const std::vector<std::size_t>* actors;
        std::size_t next, row;  // the row they belong to
    };
    std::vector<Open> stack_;
    std::size_t level_ = 0, matches_ = 0;
    SceneTree tree_;
};

}  // namespace lens
