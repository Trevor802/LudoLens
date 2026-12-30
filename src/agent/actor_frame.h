#pragma once
#include <array>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "agent/drawings.h"
#include "agent/scene.h"
#include "agent/sounds.h"

namespace lens {

// A frame around an actor or a component of an Unreal game. The engine's functions for drawing lines are empty in
// released games, so this only finds out where the lines are, for the panel to draw them over the picture.
class ActorFrame {
public:
    explicit ActorFrame(IRuntime& rt) : rt_(rt) {}
    // False if the object has no place in a level. Null ends it.
    bool aim(const ObjectPtr& object);
    // Where the frame is now; meant to be called for every picture of the panel. Main thread.
    FrameView look();
    // Where the lines of scripts are now. Main thread.
    void draw(const std::map<int, drawings::Drawing>& all, DrawnView& out);
    // Where sounds are, seen from the camera. Main thread.
    void place(const std::vector<sounds::Placed>& all, std::string& error);

private:
    struct Vec {
        double x{}, y{}, z{};
        Vec operator+(const Vec& o) const { return {x + o.x, y + o.y, z + o.z}; }
        Vec operator-(const Vec& o) const { return {x - o.x, y - o.y, z - o.z}; }
        Vec operator*(double s) const { return {x * s, y * s, z * s}; }
        double dot(const Vec& o) const { return x * o.x + y * o.y + z * o.z; }
        double length() const;
    };
    struct Axes {
        Vec x{1, 0, 0}, y{0, 1, 0}, z{0, 0, 1};
    };
    struct Transform {
        Axes axes;
        Vec origin, scale{1, 1, 1};
        Vec out(const Vec& p) const { return origin + axes.x * (p.x * scale.x) + axes.y * (p.y * scale.y) + axes.z * (p.z * scale.z); }
    };
    struct Box {
        Vec low, high;
        bool any{};
        void add(const Vec& p);
    };
    // How the game projects: found by asking it about three points in front of the camera.
    struct Camera {
        Vec at;
        Axes axes;  // forward, right, up
        double x{}, y{}, across{}, down{};  // of the picture, from 0 to 1
        bool flat{};  // orthographic
        bool project(const Vec& p, float& u, float& v) const;
        bool line(Vec a, Vec b, FrameLine& l) const;  // without what is behind the camera
    };
    struct Part {
        ObjectPtr object;
        std::optional<MethodInfo> local;  // tells the bounds before the part is turned
    };

    void prepare();
    std::optional<MethodInfo> method(const char* cls, std::initializer_list<const char*> names);
    CallResult call(const ObjectPtr& object, const std::optional<MethodInfo>& m, const std::vector<Value>& args = {});
    Value field(const ObjectPtr& object, const char* cls, const char* name);
    bool is(const ObjectPtr& object, const ClassInfo& cls);
    Transform transform_of(const ObjectPtr& component);
    void find_parts();
    ObjectPtr local_player();
    bool find_eye(Camera& out, std::string& error);  // only where it is and its axes
    bool find_camera(Camera& out, std::string& error);
    std::optional<Transform> placed_at(const ObjectPtr& object);  // an actor or a component
    bool covered(const Vec& from, const Vec& to);

    IRuntime& rt_;
    bool ready_ = false;
    ClassInfo actor_c_, component_c_, primitive_c_, shape_c_, mesh_c_, instanced_c_, spline_c_;
    std::optional<MethodInfo> controller_, project_, viewport_, camera_at_, camera_turn_, bounds_, trace_, local_, to_world_, visible_, parts_of_;
    Value primitive_t_;
    std::map<std::string, std::optional<FieldInfo>> fields_;  // by name

    ObjectPtr target_;
    bool whole_{};       // an actor rather than one component
    ObjectPtr root_;
    std::vector<Part> parts_;
    bool colliders_{};
    double parts_due_ = 0;
    ObjectPtr player_, pawn_;

    static constexpr std::size_t kEdges = 12, kPieces = 12;
    std::array<bool, kEdges * kPieces> hidden_{};
    std::size_t next_ = 0;  // piece to look at
    bool all_seen_ = false;
};

}  // namespace lens
