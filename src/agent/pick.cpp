#include "agent/pick.h"

#include <algorithm>
#include <cmath>

#include "agent/main_thread.h"
#include "common/language.h"
#include "hook/hub.h"

namespace lens {
namespace {

constexpr double kFar = 1e5;          // metres, for Unity
constexpr double kFarUnreal = 1e6;    // centimetres; floats get coarse beyond
constexpr double kInside = 100;       // centimetres from the camera
constexpr std::size_t kMostIgnored = 64;
constexpr std::int64_t kLayers = -5;  // Physics.DefaultRaycastLayers: all but "Ignore Raycast"

const Value* member(const Value& v, const char* name) {
    for (const auto& [n, x] : v.fields)
        if (n == name) return &x;
    return nullptr;
}
double real(const Value* v) {
    if (!v) return 0;
    return v->kind == Value::Kind::Int ? static_cast<double>(v->integer) : std::isfinite(v->real) ? v->real : 0;
}
template <class V> V vec(const Value* v) {
    if (!v || v->fields.size() < 3) return {};
    return {real(&v->fields[0].second), real(&v->fields[1].second), real(&v->fields[2].second)};
}
template <class V> Value structure(const V& p, const char* const (&names)[3]) {
    Value v;
    v.kind = Value::Kind::Struct;
    v.fields = {{names[0], Value::of(p.x, true)}, {names[1], Value::of(p.y, true)}, {names[2], Value::of(p.z, true)}};
    return v;
}
template <class V> double length(const V& a, const V& b) { return std::hypot(a.x - b.x, a.y - b.y, a.z - b.z); }
constexpr const char* kLower[3] = {"x", "y", "z"};
constexpr const char* kUpper[3] = {"X", "Y", "Z"};
bool is_object(const Value& v) { return v.kind == Value::Kind::Object && v.object; }
Value integer(std::int64_t v) { return Value::of(v); }

}  // namespace

std::vector<Value> trace_arguments(const MethodInfo& trace, const Value& context, const Value& from, const Value& to, int channel, bool complex, const Value& ignored) {
    std::vector<Value> args;
    for (const auto& p : trace.params) {
        if (p.pass == ParamInfo::Out) continue;
        if (p.name == "WorldContextObject") args.push_back(context);
        else if (p.name == "Start") args.push_back(from);
        else if (p.name == "End") args.push_back(to);
        else if (p.name == "TraceChannel") args.push_back(integer(channel));
        else if (p.type == "bool") args.push_back(Value::of(p.name == "bIgnoreSelf" || (complex && p.name == "bTraceComplex")));
        else if (p.type == "float" || p.type == "double") args.push_back(Value::of(0.0));
        else if (p.type == "LinearColor") {
            Value color;
            color.kind = Value::Kind::Struct;
            color.fields.assign(4, {"", Value::of(0.0)});
            args.push_back(color);
        } else if (p.type.starts_with("Array")) args.push_back(ignored);
        else args.push_back(integer(0));  // no drawing
    }
    return args;
}

Picker::Method Picker::method(const char* cls, const char* name, const std::vector<std::vector<std::string>>& overloads) const {
    const ClassInfo c = rt_.find_class(cls);
    if (!c.handle) return {};
    const auto listed = rt_.methods(c);
    for (const auto& types : overloads)
        for (const auto& m : listed)
            if (m.has_code && m.name == name && std::equal(types.begin(), types.end(), m.params.begin(), m.params.end(), [](const std::string& t, const ParamInfo& p) { return t.empty() || t == p.type; }))
                return m;
    return {};
}

Value Picker::call(const Method& m, const Value& self, const std::vector<Value>& args) const {
    if (!m || (!m->is_static && !is_object(self))) return {};
    CallResult r = rt_.call(m->is_static ? nullptr : self.object, *m, args);
    return r.error.empty() ? std::move(r.value) : Value{};
}

void Picker::prepare() {
    if (std::exchange(ready_, true)) return;
    if (rt_.features().actors) {
        const auto by_name = [&](const char* cls, std::initializer_list<const char*> names) -> Method {
            const ClassInfo c = rt_.find_class(cls);
            if (c.handle)
                for (const auto& m : rt_.methods(c))
                    if (std::any_of(names.begin(), names.end(), [&](const char* n) { return m.name == n; })) return m;
            return {};
        };
        player_c_ = rt_.find_class("Engine.PlayerController");
        viewport_ = by_name("Engine.PlayerController", {"GetViewportSize"});
        to_world_ = by_name("Engine.PlayerController", {"DeprojectScreenPositionToWorld"});
        trace_ = by_name("Engine.KismetSystemLibrary", {"LineTraceSingle", "LineTraceSingle_NEW"});
        get_owner_ = by_name("Engine.ActorComponent", {"GetOwner"});
        is_visible_ = by_name("Engine.SceneComponent", {"IsVisible"});
        was_rendered_ = by_name("Engine.Actor", {"WasRecentlyRendered"});
        if (const ClassInfo c = rt_.find_class("Engine.Actor"); c.handle)
            for (const auto& f : rt_.fields(c))
                if (f.name == "bHidden") hidden_ = f;
        if (player_c_.handle)
            for (const auto& f : rt_.fields(player_c_)) {
                if (f.name == "bShowMouseCursor") shows_cursor_ = f;
                if (f.name == "Player") local_player_ = f;
            }
        if (const ClassInfo c = rt_.find_class("Engine.Controller"); c.handle)  // of a class one gets only its own fields
            for (const auto& f : rt_.fields(c))
                if (f.name == "Pawn") pawn_ = f;
        return;
    }
    const std::string v3 = "UnityEngine.Vector3", ray = "UnityEngine.Ray", i = "System.Int32", f = "System.Single";
    camera_c_ = rt_.find_class("UnityEngine.Camera");
    lock_state_ = method("UnityEngine.Cursor", "get_lockState", {{}});
    main_ = method("UnityEngine.Camera", "get_main", {{}});
    depth_ = method("UnityEngine.Camera", "get_depth", {{}});
    usable_ = method("UnityEngine.Behaviour", "get_isActiveAndEnabled", {{}});
    rect_ = method("UnityEngine.Camera", "get_rect", {{}});
    viewport_ray_ = method("UnityEngine.Camera", "ViewportPointToRay", {{v3}, {v3, ""}});
    screen_ray_ = method("UnityEngine.Camera", "ScreenPointToRay", {{v3}, {v3, ""}});
    width_ = method("UnityEngine.Camera", "get_pixelWidth", {{}});
    height_ = method("UnityEngine.Camera", "get_pixelHeight", {{}});
    by_id_ = method("UnityEngine.Object", "FindObjectFromInstanceID", {{""}});
    by_id_too_ = method("UnityEngine.Resources", "InstanceIDToObject", {{""}});
    if (!by_id_too_) by_id_too_ = method("UnityEngine.Resources", "EntityIdToObject", {{""}});
    overlap_ = method("UnityEngine.Physics", "OverlapSphere", {{v3, f}, {v3, f, i}, {v3, f, i, ""}});
    cast_all_2d_ = method("UnityEngine.Physics2D", "GetRayIntersectionAll", {{ray, f, i}, {ray, f}, {ray}});
    if (!cast_all_2d_) cast_all_2d_ = method("UnityEngine.Physics2D", "GetRayIntersection", {{ray, f, i}, {ray, f}, {ray}});
    is_trigger_ = method("UnityEngine.Collider2D", "get_isTrigger", {{}});
    owner_ = method("UnityEngine.Component", "get_gameObject", {{}});
    transform_ = method("UnityEngine.Component", "get_transform", {{}});
    position_ = method("UnityEngine.Transform", "get_position", {{}});
    // Unused overloads are stripped when a game is built, so take what is left; the one that can leave out triggers first.
    if (const ClassInfo physics = rt_.find_class("UnityEngine.Physics"); physics.handle)
        for (const auto& m : rt_.methods(physics))
            if (m.has_code && m.is_static && (m.name == "RaycastAll" || (m.name == "Raycast" && m.returned() == 1)) && !m.params.empty() && (m.params[0].type == ray || m.params[0].type == v3)) casts_.push_back(m);
    const auto worth = [](const MethodInfo& m) {
        const bool chooses = std::any_of(m.params.begin(), m.params.end(), [](const ParamInfo& p) { return p.type == "UnityEngine.QueryTriggerInteraction"; });
        return (chooses ? 100 : 0) + (m.name == "Raycast" ? 50 : 0) + static_cast<int>(m.params.size());
    };
    std::stable_sort(casts_.begin(), casts_.end(), [&](const MethodInfo& a, const MethodInfo& b) { return worth(a) > worth(b); });
}

bool Picker::cursor_locked() { return !main_thread::is_cursor_free() && game_locks_cursor(); }

bool Picker::game_locks_cursor() {
    const hook::Hub::Quiet guard;
    prepare();
    if (!rt_.features().actors) return lock_state_ ? call(lock_state_, {}).integer == 1 : false;
    return find_player() && shows_cursor_ && !rt_.get(player_, *shows_cursor_).value.truth;
}

std::optional<Hit> Picker::under_cursor(std::string& error) {
    main_thread::Cursor c;
    if (!main_thread::cursor(c)) return {};
    if (cursor_locked()) return at(0.5, 0.5, error);
    if (c.x < 0 || c.y < 0 || c.x >= c.width || c.y >= c.height) return {};
    return at((c.x + 0.5) / c.width, (c.y + 0.5) / c.height, error);
}

std::optional<Hit> Picker::at(double x, double y, std::string& error) {
    const hook::Hub::Quiet guard;  // monitored functions must not fill the log
    prepare();
    return rt_.features().actors ? unreal(x, y, error) : unity(x, y, error);
}

// ---- Unity ----

bool Picker::unity_ray(double x, double y, Ray& out, std::string& error) {
    if (!viewport_ray_ && !(screen_ray_ && width_ && height_)) {
        error = tr("The game was built without the functions that tell where the camera looks", "游戏裁剪掉了换算鼠标位置所需的函数");
        return false;
    }
    Value camera = call(main_, {});
    if (!is_object(camera)) {  // none is tagged as the main one: take what is drawn last
        std::vector<Value> all;
        if (camera_c_.handle) rt_.objects(camera_c_, all);
        double best = 0;
        for (const auto& c : all) {
            if (usable_ && !call(usable_, c).truth) continue;
            const Value depth = call(depth_, c);
            if (!is_object(camera) || real(&depth) > best) camera = c, best = real(&depth);
        }
    }
    if (!is_object(camera)) return false;
    y = 1 - y;  // Unity counts from the bottom
    const Value part = call(rect_, camera);
    if (part.fields.size() == 4) {
        const double left = real(&part.fields[0].second), low = real(&part.fields[1].second), wide = real(&part.fields[2].second), high = real(&part.fields[3].second);
        if (wide > 0 && high > 0) x = (x - left) / wide, y = (y - low) / high;
    }
    Vec p{x, y, 0};
    const Method& ask = viewport_ray_ ? viewport_ray_ : screen_ray_;
    if (!viewport_ray_) {
        const Value w = call(width_, camera), h = call(height_, camera);
        p = {x * real(&w), y * real(&h), 0};
    }
    std::vector<Value> args{structure(p, kLower)};
    if (ask->params.size() == 2) args.push_back(integer(2));  // Camera.MonoOrStereoscopicEye.Mono
    CallResult r = rt_.call(camera.object, *ask, args);
    if (!r.error.empty()) {
        error = r.error;
        return false;
    }
    if (r.value.fields.size() < 2) return false;
    out.from = vec<Vec>(&r.value.fields[0].second), out.way = vec<Vec>(&r.value.fields[1].second);
    out.value = std::move(r.value);
    if (const Value at = call(position_, call(transform_, camera)); at.fields.size() == 3) out.eye = vec<Vec>(&at);
    return out.way.x || out.way.y || out.way.z;
}

// A hit holds the collider's number, or in old versions the collider itself.
Value Picker::collider_of(const Value& hit, const Value& point) const {
    const Value* id = member(hit, "m_Collider");
    if (!id) id = member(hit, "m_ColliderID");
    if (id && is_object(*id)) return *id;
    if (id && id->kind != Value::Kind::Null) {
        if (id->kind == Value::Kind::Int && !id->integer) return {};
        for (const Method& m : {by_id_, by_id_too_})
            if (const Value v = call(m, {}, {*id}); is_object(v)) return v;
    }
    if (!overlap_) return {};
    std::vector<Value> args{point, Value::of(0.01)};
    if (overlap_->params.size() > 2) args.push_back(integer(kLayers));
    if (overlap_->params.size() > 3) args.push_back(integer(1));
    const Value touching = call(overlap_, {}, args);
    return is_object(touching) && rt_.array_length(touching.object) ? rt_.get_element(touching.object, 0).value : Value{};
}

std::optional<Hit> Picker::solid(const Ray& ray, bool triggers) {
    for (const MethodInfo& m : casts_) {
        std::vector<Value> args;
        bool started = false, chooses = false;
        for (const auto& p : m.params) {
            if (p.pass == ParamInfo::Out) continue;
            if (p.type == "UnityEngine.Ray") args.push_back(ray.value);
            else if (p.type == "UnityEngine.Vector3") args.push_back(structure(std::exchange(started, true) ? ray.way : ray.from, kLower));
            else if (p.type == "System.Single") args.push_back(Value::of(kFar));
            else if (p.type == "System.Int32") args.push_back(integer(kLayers));
            else args.push_back(integer(triggers ? 2 : 1)), chooses = true;  // QueryTriggerInteraction: Collide, Ignore
        }
        if (triggers && !chooses) return {};  // the first round did not leave them out
        const CallResult r = rt_.call(nullptr, m, args);
        if (!r.error.empty()) continue;
        Value found;
        if (m.name == "Raycast") {
            if (!r.value.truth || r.outs.empty()) return {};
            found = r.outs[0];
        } else if (is_object(r.value)) {  // in no order
            for (std::size_t i = 0, n = rt_.array_length(r.value.object); i < n; ++i)
                if (Value v = rt_.get_element(r.value.object, i).value; found.kind == Value::Kind::Null || real(member(v, "m_Distance")) < real(member(found, "m_Distance"))) found = std::move(v);
        }
        const Value* point = member(found, "m_Point");
        if (!point) return {};
        Hit hit;
        hit.point = *point;
        if (const Value* n = member(found, "m_Normal")) hit.normal = *n;
        hit.distance = real(member(found, "m_Distance"));
        hit.component = collider_of(found, *point);
        return hit;
    }
    return {};
}

std::optional<Hit> Picker::flat(const Ray& ray, bool triggers) {
    if (!cast_all_2d_) return {};
    std::vector<Value> args{ray.value};
    if (cast_all_2d_->params.size() > 1) args.push_back(Value::of(kFar));
    if (cast_all_2d_->params.size() > 2) args.push_back(integer(kLayers));
    const Value found = call(cast_all_2d_, {}, args);
    std::vector<Value> all;
    if (is_object(found))
        for (std::size_t i = 0, n = std::min<std::size_t>(rt_.array_length(found.object), 200); i < n; ++i) all.push_back(rt_.get_element(found.object, i).value);
    else if (found.kind == Value::Kind::Struct) all.push_back(found);
    std::optional<Hit> best;
    for (const Value& v : all) {
        Hit hit;
        hit.component = collider_of(v, {});
        if (!is_object(hit.component) || (!triggers && call(is_trigger_, hit.component).truth)) continue;
        // 2D hits have no depth; the object has one.
        const Value at = call(position_, call(transform_, hit.component));
        hit.distance = at.fields.size() == 3 && std::abs(ray.way.z) > 1e-6 ? (vec<Vec>(&at).z - ray.from.z) / ray.way.z : real(member(v, "m_Distance"));
        if (best && best->distance <= hit.distance) continue;
        hit.point = structure(Vec{ray.from.x + ray.way.x * hit.distance, ray.from.y + ray.way.y * hit.distance, ray.from.z + ray.way.z * hit.distance}, kLower);
        const Value* n = member(v, "m_Normal");
        hit.normal = structure(n && n->fields.size() == 2 ? Vec{real(&n->fields[0].second), real(&n->fields[1].second), 0} : Vec{}, kLower);
        best = std::move(hit);
    }
    return best;
}

std::optional<Hit> Picker::unity(double x, double y, std::string& error) {
    if (casts_.empty() && !cast_all_2d_) {
        error = tr("The game was built without the functions that cast rays", "游戏裁剪掉了发射射线的函数");
        return {};
    }
    Ray ray;
    if (!unity_ray(x, y, ray, error)) return {};
    // Triggers are zones that one cannot see, so they only count where nothing solid is.
    for (const bool triggers : {false, true}) {
        std::optional<Hit> hit = solid(ray, triggers), other = flat(ray, triggers);
        if (!hit || (other && other->distance < hit->distance)) hit = std::move(other);
        if (!hit) continue;
        hit->object = call(owner_, hit->component);
        if (ray.eye) hit->distance = length(vec<Vec>(&hit->point), *ray.eye);
        return hit;
    }
    return {};
}

// ---- Unreal ----

bool Picker::find_player() {
    if (player_ && rt_.life_of(player_) == Life::Unity) return true;
    player_ = nullptr;
    std::vector<Value> all;
    if (player_c_.handle) rt_.objects(player_c_, all);
    for (const auto& p : all)
        if (rt_.life_of(p.object) == Life::Unity && (!local_player_ || is_object(rt_.get(p.object, *local_player_).value))) {
            player_ = p.object;
            break;
        }
    return player_ != nullptr;
}

std::optional<Hit> Picker::unreal(double x, double y, std::string& error) {
    if (!viewport_ || !to_world_ || !trace_) {
        error = tr("The game was built without the functions that cast rays", "游戏裁剪掉了发射射线的函数");
        return {};
    }
    if (!find_player()) return {};
    const CallResult size = rt_.call(player_, *viewport_, {});
    if (size.outs.size() != 2) return {};
    const CallResult ray = rt_.call(player_, *to_world_, {Value::of(x * real(&size.outs[0])), Value::of(y * real(&size.outs[1]))});
    if (!ray.error.empty()) error = ray.error;
    if (!ray.value.truth || ray.outs.size() != 2) return {};
    const Vec from = vec<Vec>(&ray.outs[0]), way = vec<Vec>(&ray.outs[1]);
    const Value to = structure(Vec{from.x + way.x * kFarUnreal, from.y + way.y * kFarUnreal, from.z + way.z * kFarUnreal}, kUpper);
    const Value pawn = pawn_ ? rt_.get(player_, *pawn_).value : Value{};
    // Along the triangles first, which is exact. Some games are built without them and have only simple shapes.
    for (const auto& [complex, channel] : {std::pair{true, 0}, {true, 1}, {false, 0}, {false, 1}}) {
        Value ignored;
        ignored.kind = Value::Kind::Struct;
        while (ignored.fields.size() < kMostIgnored) {
            std::optional<Hit> hit = trace(ray.outs[0], to, channel, complex, ignored, error);
            if (!error.empty()) return {};
            if (!hit) break;
            if (!is_object(hit->object)) return hit;
            // In first person the camera is inside the player's own body.
            const bool inside = hit->distance < kInside && is_object(pawn) && hit->object.object->identity() == pawn.object->identity();
            if (!inside && !is_unseen(*hit)) return hit;
            ignored.fields.emplace_back("", hit->object);
        }
    }
    return {};
}

// Invisible walls and the like. The shape that was hit is often unseen, as that around a character, while the actor is not.
bool Picker::is_unseen(const Hit& hit) const {
    if (hidden_ && rt_.get(hit.object.object, *hidden_).value.truth) return true;
    if (!is_visible_ || !was_rendered_ || !is_object(hit.component)) return false;
    const CallResult visible = rt_.call(hit.component.object, *is_visible_, {});
    if (!visible.error.empty() || visible.value.truth) return false;
    const CallResult rendered = rt_.call(hit.object.object, *was_rendered_, std::vector<Value>(was_rendered_->given(), Value::of(0.5)));
    return rendered.error.empty() && !rendered.value.truth;
}

std::optional<Hit> Picker::trace(const Value& start, const Value& to, int channel, bool complex, const Value& ignored, std::string& error) {
    Value context;
    context.kind = Value::Kind::Object;
    context.object = player_;
    const CallResult r = rt_.call(nullptr, *trace_, trace_arguments(*trace_, context, start, to, channel, complex, ignored));
    if (!r.error.empty()) error = r.error;
    if (!r.error.empty() || !r.value.truth) return {};
    const auto found = std::find_if(r.outs.begin(), r.outs.end(), [](const Value& v) { return member(v, "ImpactPoint") != nullptr; });
    if (found == r.outs.end()) return {};
    Hit hit;
    hit.point = *member(*found, "ImpactPoint");
    if (const Value* n = member(*found, "ImpactNormal")) hit.normal = *n;
    const Vec p = vec<Vec>(&hit.point), from = vec<Vec>(&start);
    hit.distance = length(p, from);
    // How the hit refers to the actor differs between versions, but the component always knows it.
    if (const Value* c = member(*found, "Component"); c && is_object(*c)) {
        hit.component = *c;
        hit.object = call(get_owner_, *c);
    }
    if (const Value* a = member(*found, "Actor"); !is_object(hit.object) && a) hit.object = *a;
    return hit;
}

}  // namespace lens
