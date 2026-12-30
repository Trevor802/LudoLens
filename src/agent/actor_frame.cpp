#include "agent/actor_frame.h"

#include <windows.h>

#include <algorithm>
#include <cmath>

#include "agent/pick.h"
#include "common/language.h"

namespace lens {
namespace {

constexpr std::size_t kMostParts = 200;
constexpr std::size_t kTraces = 24;  // per picture; what is covered seldom changes from one to the next
constexpr double kTraceTime = 1.5, kFirstTraceTime = 6;  // milliseconds; in a level full of things a trace takes long
constexpr double kNear = 5;          // in front of the camera, centimetres
constexpr double kHuge = 1e6;        // skies and the like, which would make every frame useless

double now() {
    LARGE_INTEGER t, hz;
    QueryPerformanceCounter(&t);
    QueryPerformanceFrequency(&hz);
    return 1000.0 * static_cast<double>(t.QuadPart) / static_cast<double>(hz.QuadPart);
}

const Value* member(const Value& v, const char* name) {
    for (const auto& [n, x] : v.fields)
        if (n == name) return &x;
    return nullptr;
}
double real(const Value& v, const char* name) {
    const Value* m = member(v, name);
    return m && std::isfinite(m->real) ? m->real : 0;
}
template <class V> V vec(const Value& v) { return {real(v, "X"), real(v, "Y"), real(v, "Z")}; }
template <class V> Value value(const V& p) {
    Value v;
    v.kind = Value::Kind::Struct;
    v.fields = {{"X", Value::of(p.x)}, {"Y", Value::of(p.y)}, {"Z", Value::of(p.z)}};
    return v;
}
Value value(const ObjectPtr& o) {
    Value v;
    if (o) v.kind = Value::Kind::Object, v.object = o;
    return v;
}

}  // namespace

double ActorFrame::Vec::length() const { return std::sqrt(dot(*this)); }

void ActorFrame::Box::add(const Vec& p) {
    low = any ? Vec{std::min(low.x, p.x), std::min(low.y, p.y), std::min(low.z, p.z)} : p;
    high = any ? Vec{std::max(high.x, p.x), std::max(high.y, p.y), std::max(high.z, p.z)} : p;
    any = true;
}

bool ActorFrame::Camera::project(const Vec& p, float& u, float& v) const {
    const Vec d = p - at;
    const double depth = d.dot(axes.x);
    if (depth < kNear) return false;
    const double by = flat ? 1 : depth;
    u = static_cast<float>(x + across * d.dot(axes.y) / by);
    v = static_cast<float>(y + down * d.dot(axes.z) / by);
    return true;
}

bool ActorFrame::Camera::line(Vec a, Vec b, FrameLine& l) const {
    const double da = (a - at).dot(axes.x), db = (b - at).dot(axes.x), edge = kNear * 1.01;
    if (da < edge && db < edge) return false;
    if (da < edge) a = a + (b - a) * ((edge - da) / (db - da));
    if (db < edge) b = b + (a - b) * ((edge - db) / (da - db));
    return project(a, l.x0, l.y0) && project(b, l.x1, l.y1);
}

std::optional<MethodInfo> ActorFrame::method(const char* cls, std::initializer_list<const char*> names) {
    const ClassInfo c = rt_.find_class(cls);
    if (c.handle)
        for (const auto& m : rt_.methods(c))
            for (const char* name : names)
                if (m.name == name) return m;
    return {};
}

CallResult ActorFrame::call(const ObjectPtr& object, const std::optional<MethodInfo>& m, const std::vector<Value>& args) {
    if (!m || (!object && !m->is_static)) return {tr("The game has no such function", "游戏里没有这个函数"), {}, {}};
    return rt_.call(m->is_static ? nullptr : object, *m, args);
}

Value ActorFrame::field(const ObjectPtr& object, const char* cls, const char* name) {
    // Finding a class takes a look at all objects, and this is asked for every picture. Classes of the engine stay.
    const auto [it, fresh] = fields_.try_emplace(name);
    if (fresh)
        for (const auto& f : rt_.fields(rt_.find_class(cls)))
            if (f.name == name) it->second = f;
    return it->second ? rt_.get(object, *it->second).value : Value{};
}

bool ActorFrame::is(const ObjectPtr& object, const ClassInfo& cls) { return cls.handle && rt_.accepts(cls.handle, object); }

void ActorFrame::prepare() {
    if (ready_) return;
    ready_ = true;
    actor_c_ = rt_.find_class("Engine.Actor"), component_c_ = rt_.find_class("Engine.SceneComponent"), primitive_c_ = rt_.find_class("Engine.PrimitiveComponent");
    shape_c_ = rt_.find_class("Engine.ShapeComponent"), mesh_c_ = rt_.find_class("Engine.StaticMeshComponent"), instanced_c_ = rt_.find_class("Engine.InstancedStaticMeshComponent"), spline_c_ = rt_.find_class("Engine.SplineMeshComponent");
    controller_ = method("Engine.GameplayStatics", {"GetPlayerController"});
    project_ = method("Engine.PlayerController", {"ProjectWorldLocationToScreen"});
    viewport_ = method("Engine.PlayerController", {"GetViewportSize"});
    camera_at_ = method("Engine.PlayerCameraManager", {"GetCameraLocation"});
    camera_turn_ = method("Engine.PlayerCameraManager", {"GetCameraRotation"});
    bounds_ = method("Engine.KismetSystemLibrary", {"GetComponentBounds"});
    trace_ = method("Engine.KismetSystemLibrary", {"LineTraceSingle", "LineTraceSingle_NEW"});
    local_ = method("Engine.StaticMeshComponent", {"GetLocalBounds"});
    to_world_ = method("Engine.SceneComponent", {"K2_GetComponentToWorld"});
    visible_ = method("Engine.SceneComponent", {"IsVisible"});
    parts_of_ = method("Engine.Actor", {"K2_GetComponentsByClass", "GetComponentsByClass"});
    if (primitive_c_.handle) primitive_t_ = rt_.type_object(primitive_c_).value;
}

bool ActorFrame::aim(const ObjectPtr& object) {
    prepare();
    ObjectPtr next = object;
    if (object && (rt_.life_of(object) != Life::Unity || !rt_.placed_as(object))) return false;
    if (object && !is(object, actor_c_) && !is(object, component_c_)) next = rt_.placed_as(object);  // a component without a place of its own
    target_ = next;
    whole_ = next && is(next, actor_c_);
    root_ = whole_ ? field(next, "Engine.Actor", "RootComponent").object : next;
    parts_.clear();
    parts_due_ = 0;
    hidden_ = {};
    next_ = 0;
    all_seen_ = false;
    player_ = pawn_ = nullptr;
    return true;
}

void ActorFrame::find_parts() {
    parts_.clear();
    std::vector<ObjectPtr> all;
    if (!whole_) {
        if (is(target_, primitive_c_)) all.push_back(target_);
    } else if (const ObjectPtr list = call(target_, parts_of_, {primitive_t_}).value.object) {
        for (std::size_t i = 0, n = std::min(rt_.array_length(list), kMostParts); i < n; ++i)
            if (const Value v = rt_.get_element(list, i).value; v.object) all.push_back(v.object);
    }
    std::vector<Part> shapes;
    for (const auto& o : all) {
        const bool shape = is(o, shape_c_);
        // The bounds of the mesh do not hold for many copies of it, or a bent one.
        const Part part{o, is(o, mesh_c_) && !is(o, instanced_c_) && !is(o, spline_c_) ? local_ : std::nullopt};
        const bool shown = call(o, visible_).value.truth && !field(o, "Engine.SceneComponent", "bHiddenInGame").truth;
        if (shape) shapes.push_back(part);
        else if (shown || !whole_) parts_.push_back(part);
    }
    colliders_ = parts_.empty() && !shapes.empty();
    if (colliders_) parts_ = std::move(shapes);
}

ActorFrame::Transform ActorFrame::transform_of(const ObjectPtr& component) {
    Transform t;
    const Value v = call(component, to_world_).value;
    if (v.kind != Value::Kind::Struct) return t;
    if (const Value* p = member(v, "Translation")) t.origin = vec<Vec>(*p);
    if (const Value* s = member(v, "Scale3D")) t.scale = vec<Vec>(*s);
    if (const Value* q = member(v, "Rotation")) {
        const double x = real(*q, "X"), y = real(*q, "Y"), z = real(*q, "Z"), w = real(*q, "W");
        t.axes.x = {1 - 2 * (y * y + z * z), 2 * (x * y + w * z), 2 * (x * z - w * y)};
        t.axes.y = {2 * (x * y - w * z), 1 - 2 * (x * x + z * z), 2 * (y * z + w * x)};
        t.axes.z = {2 * (x * z + w * y), 2 * (y * z - w * x), 1 - 2 * (x * x + y * y)};
    }
    return t;
}

// The one who sits in front of the screen, without an object to start from.
ObjectPtr ActorFrame::local_player() {
    std::vector<Value> all;
    if (const ClassInfo c = rt_.find_class("Engine.PlayerController"); c.handle) rt_.objects(c, all);
    for (const Value& p : all)
        if (p.object && rt_.life_of(p.object) == Life::Unity && field(p.object, "Engine.PlayerController", "Player").object) return p.object;
    return nullptr;
}

bool ActorFrame::find_eye(Camera& out, std::string& error) {
    if (!player_ || rt_.life_of(player_) != Life::Unity) player_ = target_ ? call(nullptr, controller_, {value(target_), Value::of(std::int64_t{0})}).value.object : local_player();
    if (!player_) {
        error = tr("The level of this object is loaded, but not shown", "这个物体所在的关卡已加载，但没有在显示");
        return false;
    }
    const ObjectPtr manager = player_ ? field(player_, "Engine.PlayerController", "PlayerCameraManager").object : nullptr;
    if (!manager) {
        error = tr("The game has no camera right now", "游戏现在没有摄像机");
        return false;
    }
    pawn_ = field(player_, "Engine.Controller", "Pawn").object;
    out.at = vec<Vec>(call(manager, camera_at_).value);
    const Value turn = call(manager, camera_turn_).value;
    const double degree = 3.14159265358979323846 / 180;
    const double sp = std::sin(real(turn, "Pitch") * degree), cp = std::cos(real(turn, "Pitch") * degree), sy = std::sin(real(turn, "Yaw") * degree), cy = std::cos(real(turn, "Yaw") * degree),
                 sr = std::sin(real(turn, "Roll") * degree), cr = std::cos(real(turn, "Roll") * degree);
    out.axes = {{cp * cy, cp * sy, sp}, {sr * sp * cy - cr * sy, sr * sp * sy + cr * cy, -sr * cp}, {-(cr * sp * cy + sr * sy), cy * sr - cr * sp * sy, cr * cp}};
    return true;
}

bool ActorFrame::find_camera(Camera& out, std::string& error) {
    if (!find_eye(out, error)) return false;
    const CallResult size = call(player_, viewport_);
    const double width = size.outs.size() == 2 ? static_cast<double>(size.outs[0].integer) : 0, height = size.outs.size() == 2 ? static_cast<double>(size.outs[1].integer) : 0;
    if (width <= 0 || height <= 0) {
        error = tr("The game shows no picture right now", "游戏现在没有画面");
        return false;
    }
    const auto ask = [&](const Vec& p, double& x, double& y) {
        std::vector<Value> args{value(p), Value::of(false)};
        args.resize(project_ ? project_->given() : 0, Value::of(false));
        const CallResult r = call(player_, project_, args);
        if (!r.error.empty() || !r.value.truth || r.outs.empty()) return false;
        x = real(r.outs[0], "X") / width, y = real(r.outs[0], "Y") / height;
        return true;
    };
    constexpr double kFar = 1000, kSide = 200;
    const Vec ahead = out.at + out.axes.x * kFar;
    double x1, y1, x2, y2, x3, y3;
    if (!ask(ahead, out.x, out.y) || !ask(ahead + out.axes.y * kSide, x1, y1) || !ask(ahead + out.axes.z * kSide, x2, y2) || !ask(ahead + out.axes.x * kFar + out.axes.y * kSide, x3, y3)) {
        error = tr("The game does not tell where things are in the picture", "游戏没有给出物体在画面里的位置");
        return false;
    }
    out.flat = std::abs((x3 - out.x) - (x1 - out.x)) < 0.2 * std::abs(x1 - out.x);
    const double by = out.flat ? 1 : kFar;
    out.across = (x1 - out.x) / kSide * by;
    out.down = (y2 - out.y) / kSide * by;
    return true;
}

// Whether something solid is in between. The player's own body does not count.
bool ActorFrame::covered(const Vec& from, const Vec& to) {
    const Vec way = to - from;
    const double length = way.length();
    if (length < 2 * kNear) return false;
    const std::vector<Value> args = trace_arguments(*trace_, value(pawn_ ? pawn_ : player_), value(from), value(from + way * std::max(0.98, 1 - 5 / length)), 0, false);
    const CallResult r = call(nullptr, trace_, args);
    if (!r.error.empty()) trace_.reset();
    return r.error.empty() && r.value.truth;
}

FrameView ActorFrame::look() {
    FrameView out;
    const double from = now();
    if (!target_) return out;
    if (rt_.life_of(target_) != Life::Unity) {
        target_ = nullptr;  // destroyed
        return out;
    }
    Camera camera;
    if (!find_camera(camera, out.state.error)) return out;
    if (from >= parts_due_) {
        find_parts();
        // Asking an actor with many parts takes longer, so do it less often.
        parts_due_ = now() + std::max(500.0, (now() - from) * 100);
    }

    // The box turns with the object if all of its parts tell their bounds before they are turned.
    const Transform base = root_ ? transform_of(root_) : Transform{};
    const bool turned = !parts_.empty() && std::all_of(parts_.begin(), parts_.end(), [](const Part& p) { return p.local.has_value(); });
    const Axes axes = turned ? base.axes : Axes{};
    Box box;
    const auto add = [&](const Vec& p) { box.add({p.dot(axes.x), p.dot(axes.y), p.dot(axes.z)}); };
    std::size_t used = 0;
    for (const Part& part : parts_) {
        if (rt_.life_of(part.object) != Life::Unity) continue;
        Vec low, high;
        Transform t;
        if (turned) {
            const CallResult r = call(part.object, part.local);
            if (r.outs.size() != 2) continue;
            low = vec<Vec>(r.outs[0]), high = vec<Vec>(r.outs[1]);
            t = transform_of(part.object);
        } else {
            const CallResult r = call(nullptr, bounds_, {value(part.object)});
            if (r.outs.size() < 2) continue;
            const Vec middle = vec<Vec>(r.outs[0]), half = vec<Vec>(r.outs[1]);
            low = middle - half, high = middle + half;
        }
        const double size = (high - low).length();
        if (size < 1e-3 || (size > kHuge && whole_ && parts_.size() > 1)) continue;
        for (int i = 0; i < 8; ++i) add(t.out({i & 1 ? high.x : low.x, i & 2 ? high.y : low.y, i & 4 ? high.z : low.z}));
        ++used;
    }
    FrameState& s = out.state;
    s.parts = used;
    s.turned = turned && used;
    s.kind = !used ? FrameState::Position : colliders_ ? FrameState::Colliders : FrameState::Renderers;

    struct Edge {
        Vec from, to;
    };
    std::vector<Edge> edges;
    if (used) {
        const auto corner = [&](int i) { return axes.x * (i & 1 ? box.high.x : box.low.x) + axes.y * (i & 2 ? box.high.y : box.low.y) + axes.z * (i & 4 ? box.high.z : box.low.z); };
        for (int i = 0; i < 8; ++i)
            for (const int bit : {1, 2, 4})
                if (!(i & bit)) edges.push_back({corner(i), corner(i | bit)});
        const Vec eye{camera.at.dot(axes.x), camera.at.dot(axes.y), camera.at.dot(axes.z)};
        s.close = eye.x > box.low.x && eye.x < box.high.x && eye.y > box.low.y && eye.y < box.high.y && eye.z > box.low.z && eye.z < box.high.z;
    } else {
        // A cross, as large in the picture wherever it is.
        const double size = camera.flat ? 0.02 / std::max(1e-9, std::abs(camera.down)) : 0.02 * std::max(kNear, (base.origin - camera.at).dot(camera.axes.x)) / std::max(1e-9, std::abs(camera.down));
        for (const Vec& way : {base.axes.x, base.axes.y, base.axes.z}) edges.push_back({base.origin - way * size, base.origin + way * size});
    }
    const std::size_t pieces = edges.size() * kPieces;
    const auto at = [&](std::size_t piece, double share) {
        const Edge& e = edges[piece / kPieces];
        return e.from + (e.to - e.from) * ((static_cast<double>(piece % kPieces) + share) / kPieces);
    };
    if (trace_) {
        const double until = now() + (all_seen_ ? kTraceTime : kFirstTraceTime);
        for (std::size_t i = 0, n = all_seen_ ? std::min(kTraces, pieces) : pieces; i < n && trace_ && (i < 4 || now() < until); ++i, ++next_) {
            const std::size_t piece = next_ % pieces;
            const Vec p = at(piece, 0.5);
            float u, v;
            if (!camera.project(p, u, v) || u < 0 || u > 1 || v < 0 || v > 1) hidden_[piece] = false;
            else hidden_[piece] = covered(camera.flat ? p - camera.axes.x * (p - camera.at).dot(camera.axes.x) : camera.at, p);
        }
        all_seen_ = true;
        s.dashed = trace_.has_value();
    }
    const auto line = [&](Vec a, Vec b) {
        FrameLine l;
        if (camera.line(a, b, l)) out.lines.push_back(l);
    };
    for (std::size_t i = 0; i < pieces; ++i) {
        if (!s.dashed || !hidden_[i]) line(at(i, 0), at(i, 1));
        else line(at(i, 0.125), at(i, 0.375)), line(at(i, 0.625), at(i, 0.875));
    }
    s.milliseconds = now() - from;
    return out;
}

std::optional<ActorFrame::Transform> ActorFrame::placed_at(const ObjectPtr& object) {
    const ObjectPtr place = is(object, actor_c_) ? field(object, "Engine.Actor", "RootComponent").object : is(object, component_c_) ? object : nullptr;
    return place ? std::optional(transform_of(place)) : std::nullopt;
}

void ActorFrame::place(const std::vector<sounds::Placed>& all, std::string& error) {
    prepare();
    Camera camera;
    const bool seen = find_eye(camera, error);
    for (const auto& s : all) {
        std::optional<Vec> at;
        if (s.on) {
            if (rt_.life_of(s.on) != Life::Unity) {
                sounds::lost(s.id);
                continue;
            }
            if (const auto t = placed_at(s.on)) at = t->origin;
        } else if (s.at) at = Vec{(*s.at)[0], (*s.at)[1], (*s.at)[2]};
        if (!seen || !at) {
            sounds::place(s.id, {});
            continue;
        }
        Vec ear = camera.at;
        if (s.ear && rt_.life_of(s.ear) == Life::Unity)
            if (const auto t = placed_at(s.ear)) ear = t->origin;
        const Vec way = *at - ear;
        sounds::place(s.id, sounds::Point{way.dot(camera.axes.y), way.dot(camera.axes.z), way.dot(camera.axes.x)});
    }
}

void ActorFrame::draw(const std::map<int, drawings::Drawing>& all, DrawnView& out) {
    prepare();
    Camera camera;
    if (!find_camera(camera, out.error)) return;
    for (const auto& [id, d] : all) {
        Transform t;
        if (d.on) {
            if (rt_.life_of(d.on) != Life::Unity) {
                drawings::remove_if([&](int other, const auto&) { return other == id; });
                continue;
            }
            const auto place = placed_at(d.on);
            if (!place) continue;
            t = *place;
        }
        const std::vector<double>& p = *d.lines;
        for (std::size_t i = 0; i + 6 <= p.size() && out.lines.size() < kMostDrawn; i += 6) {
            DrawnLine l;
            l.color = d.color;
            if (camera.line(t.out({p[i], p[i + 1], p[i + 2]}), t.out({p[i + 3], p[i + 4], p[i + 5]}), l) && in_picture(l)) out.lines.push_back(l);
        }
    }
}

}  // namespace lens
