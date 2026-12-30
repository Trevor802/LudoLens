#pragma once
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "runtime/runtime.h"

namespace lens {

// What a line from the camera through a point of the picture meets first.
struct Hit {
    Value object;     // a GameObject, or an actor
    Value component;  // the collider or component that was met
    Value point, normal;
    double distance{};  // from the camera
};

// Finds the object at a place in the picture by having the game cast a ray. Only solid things are found, not the
// user interface. Main thread only.
class Picker {
public:
    explicit Picker(IRuntime& rt) : rt_(rt) {}
    // Whether the game keeps the cursor to itself, as when one looks around with the mouse. Then the middle of the
    // picture is what the player aims at.
    bool cursor_locked();
    bool game_locks_cursor();  // the same, without regard to whether the panel has freed it
    // Shares of the picture from its top left. Nothing if nothing is there; `error` if the game does not allow to tell.
    std::optional<Hit> at(double x, double y, std::string& error);
    // Where the cursor is, or in the middle while it is locked.
    std::optional<Hit> under_cursor(std::string& error);

private:
    using Method = std::optional<MethodInfo>;
    struct Vec {
        double x{}, y{}, z{};
    };
    struct Ray {
        Vec from, way;  // `way` has length 1
        std::optional<Vec> eye;  // the camera; the ray starts a little in front of it
        Value value;    // as the engine's own Ray, for Unity
    };

    void prepare();
    Method method(const char* cls, const char* name, const std::vector<std::vector<std::string>>& overloads) const;
    Value call(const Method& m, const Value& self, const std::vector<Value>& args = {}) const;

    std::optional<Hit> unity(double x, double y, std::string& error);
    bool unity_ray(double x, double y, Ray& out, std::string& error);
    std::optional<Hit> solid(const Ray& ray, bool triggers);
    std::optional<Hit> flat(const Ray& ray, bool triggers);
    Value collider_of(const Value& hit, const Value& point) const;

    bool find_player();
    std::optional<Hit> unreal(double x, double y, std::string& error);
    std::optional<Hit> trace(const Value& from, const Value& to, int channel, bool complex, const Value& ignored, std::string& error);
    bool is_unseen(const Hit& hit) const;

    IRuntime& rt_;
    bool ready_ = false;
    // Unity
    ClassInfo camera_c_;
    std::vector<MethodInfo> casts_;  // the overloads of Physics.Raycast, best first
    Method lock_state_, main_, depth_, usable_, rect_, viewport_ray_, screen_ray_, width_, height_, by_id_, by_id_too_, overlap_, cast_all_2d_, is_trigger_, owner_, transform_, position_;
    // Unreal
    ClassInfo player_c_;
    Method viewport_, to_world_, trace_, get_owner_, is_visible_, was_rendered_;
    std::optional<FieldInfo> shows_cursor_, local_player_, pawn_, hidden_;
    ObjectPtr player_;
};

// Arguments for the engine's LineTraceSingle. `ignored` lists actors as a struct without names, or is null. `channel` 0 is what blocks the view, 1 what blocks the camera.
std::vector<Value> trace_arguments(const MethodInfo& trace, const Value& context, const Value& from, const Value& to, int channel, bool complex, const Value& ignored = {});

}  // namespace lens
