#include "agent/scene.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <initializer_list>
#include <map>
#include <optional>
#include <tuple>
#include <utility>

#include "agent/actor_frame.h"
#include "agent/drawings.h"
#include "agent/sounds.h"
#include "agent/actor_tree.h"
#include "agent/style.h"
#include "common/language.h"
#include "hook/hub.h"

namespace lens {
namespace {

constexpr double kStep = 2;            // milliseconds of work per frame
constexpr std::size_t kMostMatches = 1000;
constexpr std::size_t kMostTurned = 256;  // parts whose own bounds are looked up
constexpr std::size_t kMostTracked = 64;  // parts whose bounds are read every frame
constexpr float kThickness = 1.3f / 1080;  // half the width of a line, as a share of the picture's height
constexpr std::int64_t kHidden = 61;  // HideFlags.HideAndDontSave: survives loading a scene, and is not listed

double now() {
    LARGE_INTEGER t, hz;
    QueryPerformanceCounter(&t);
    QueryPerformanceFrequency(&hz);
    return 1000.0 * static_cast<double>(t.QuadPart) / static_cast<double>(hz.QuadPart);
}

struct Vec {
    float x{}, y{}, z{};
    Vec operator+(const Vec& o) const { return {x + o.x, y + o.y, z + o.z}; }
    Vec operator-(const Vec& o) const { return {x - o.x, y - o.y, z - o.z}; }
    Vec operator*(float s) const { return {x * s, y * s, z * s}; }
    float length() const { return std::sqrt(x * x + y * y + z * z); }
};
float dot(const Vec& a, const Vec& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec cross(const Vec& a, const Vec& b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }

bool is_object(const Value& v) { return v.kind == Value::Kind::Object; }
const Value* member(const Value& v, std::size_t i) { return v.kind == Value::Kind::Struct && i < v.fields.size() ? &v.fields[i].second : nullptr; }
Value integer(std::int64_t v) { return Value::of(v); }

Vec vec(const Value* v) {
    Vec out;
    if (!v || v->fields.size() < 3) return out;
    return {static_cast<float>(v->fields[0].second.real), static_cast<float>(v->fields[1].second.real), static_cast<float>(v->fields[2].second.real)};
}

Value structure(std::initializer_list<Value> members) {
    Value v;
    v.kind = Value::Kind::Struct;
    for (const auto& m : members) v.fields.emplace_back("", m);
    return v;
}
Value real(float v) { return Value::of(static_cast<double>(v), true); }
Value value(const Vec& v) { return structure({real(v.x), real(v.y), real(v.z)}); }

struct Box {
    Vec low{INFINITY, INFINITY, INFINITY}, high{-INFINITY, -INFINITY, -INFINITY};
    bool empty() const { return !(low.x <= high.x); }
    void add(const Vec& p) {
        low = {std::min(low.x, p.x), std::min(low.y, p.y), std::min(low.z, p.z)};
        high = {std::max(high.x, p.x), std::max(high.y, p.y), std::max(high.z, p.z)};
    }
};
FrameState failure(std::string error) {
    FrameState s;
    s.error = std::move(error);
    return s;
}

using Corners = std::array<Vec, 8>;  // bit 0: x, bit 1: y, bit 2: z

// Where an object is and which way it is turned: a point (0, 0, 0) and what one step along each axis adds.
struct Space {
    Vec origin, x{1, 0, 0}, y{0, 1, 0}, z{0, 0, 1};
    Vec out(const Vec& p) const { return origin + x * p.x + y * p.y + z * p.z; }
    Vec in(const Vec& p) const { return {dot(p - origin, x), dot(p - origin, y), dot(p - origin, z)}; }  // only for right angles and length 1
    // The same directions without scale and skew.
    Space straight() const {
        Space s;
        s.origin = origin;
        const Vec side = cross(x, y);
        if (!(x.length() > 1e-12f) || !(side.length() > 1e-6f * x.length() * y.length())) return s;
        s.x = x * (1 / x.length());
        s.z = side * (1 / side.length());
        s.y = cross(s.z, s.x);
        return s;
    }
};

}  // namespace

struct Scene::Impl : std::enable_shared_from_this<Impl> {
    explicit Impl(IRuntime& runtime) : rt(runtime), actors(runtime), actor_frame(runtime) {}
    IRuntime& rt;
    // These take the place of everything below in Unreal games.
    ActorTree actors;
    ActorFrame actor_frame;

    // ---- calling the engine ----
    struct Method {
        MethodInfo info;
        explicit operator bool() const { return info.handle != nullptr; }
    };
    // The first of the given overloads that this game still has. Unused methods are stripped when a game is built.
    Method method(const ClassInfo& cls, const char* name, std::initializer_list<std::vector<std::string>> overloads) {
        if (!cls.handle) return {};
        const auto listed = rt.methods(cls);
        for (const auto& types : overloads)
            for (const auto& m : listed)
                if (m.has_code && m.name == name && std::equal(types.begin(), types.end(), m.params.begin(), m.params.end(),
                                                              [](const std::string& t, const ParamInfo& p) { return t.empty() || t == p.type; }))
                    return {m};
        return {};
    }
    Value call(const Method& m, const ObjectPtr& self, const std::vector<Value>& args = {}, std::string* error = nullptr) {
        CallResult r = m ? rt.call(self, m.info, args) : CallResult{tr("The game was built without this function", "游戏裁剪掉了这个函数"), {}};
        if (error && error->empty() && !r.error.empty()) *error = (m ? m.info.name + ": " : "") + r.error.substr(0, r.error.find_first_of("\r\n"));
        return r.error.empty() ? std::move(r.value) : Value{};
    }
    Value create(const ClassInfo& cls, const Method& constructor, const std::vector<Value>& args, std::string& error) {
        CallResult made = rt.allocate(cls);
        if (!made.error.empty()) error = made.error;
        else call(constructor, made.value.object, args, &error);
        return error.empty() ? made.value : Value{};
    }

    bool ready = false;
    ClassInfo object_c, transform_c, renderer_c, collider_c, rect_c, canvas_c, camera_c, vector_c, int_c, canvas_renderer_c, mesh_c, material_c;
    bool native_calls = false;  // see IRuntime::call_engine
    ClassInfo skinned_c, sprite_c, filter_c, box_c, mesh_collider_c, collider2d_c, box2d_c;
    Value transform_t, renderer_t, collider_t, collider2d_t, canvas_t, canvas_renderer_t, filter_t;
    Method matrix_of, get_component, local_bounds, skinned_bounds, root_bone, filter_mesh, mesh_bounds, sprite_of, sprite_bounds, box_center, box_size, collider_mesh, collider2d_bounds, box2d_offset, box2d_size;
    Method find_all, find_active, find_loaded, hierarchy_count, get_parent, child_count, get_child, sibling, position, forward, transform_object, object_transform, component_object, object_name, in_hierarchy,
        layer, scene_of, active_scene, scene_name, in_children, in_parent, renderer_bounds, collider_bounds, corners, render_mode, world_camera, main_camera, fov, orthographic, ortho_size, to_screen, pipeline, camera_depth, camera_used;

    void prepare() {
        if (ready) return;
        ready = true;
        const auto cls = [&](const char* name) { return rt.find_class(std::string("UnityEngine.") + name); };
        const auto type = [&](const ClassInfo& c) { return c.handle ? rt.type_object(c).value : Value{}; };
        const std::string t = "System.Type", b = "System.Boolean";
        object_c = cls("GameObject"), transform_c = cls("Transform"), renderer_c = cls("Renderer"), collider_c = cls("Collider"), rect_c = cls("RectTransform");
        canvas_c = cls("Canvas"), camera_c = cls("Camera"), vector_c = cls("Vector3"), canvas_renderer_c = cls("CanvasRenderer"), mesh_c = cls("Mesh"), material_c = cls("Material");
        int_c = rt.find_class("System.Int32");
        const ClassInfo unity = cls("Object"), component = cls("Component"), scenes = rt.find_class("UnityEngine.SceneManagement.SceneManager"), scene = rt.find_class("UnityEngine.SceneManagement.Scene");
        transform_t = type(transform_c), renderer_t = type(renderer_c), collider_t = type(collider_c), canvas_t = type(canvas_c), canvas_renderer_t = type(canvas_renderer_c);
        find_all = method(unity, "FindObjectsByType", {{t, "UnityEngine.FindObjectsInactive", "UnityEngine.FindObjectsSortMode"}});
        if (!find_all) find_all = method(unity, "FindObjectsOfType", {{t, b}});
        find_active = method(unity, "FindObjectsOfType", {{t}});
        scene_of = method(object_c, "get_scene", {{}});
        // Before Unity 2020 only this finds inactive objects. It also returns prefabs, which are in no scene.
        if (!find_all && scene_of) find_loaded = method(cls("Resources"), "FindObjectsOfTypeAll", {{t}});
        hierarchy_count = method(transform_c, "get_hierarchyCount", {{}});
        get_parent = method(transform_c, "get_parent", {{}});
        if (!get_parent) get_parent = method(transform_c, "GetParent", {{}});
        child_count = method(transform_c, "get_childCount", {{}});
        get_child = method(transform_c, "GetChild", {{"System.Int32"}});
        sibling = method(transform_c, "GetSiblingIndex", {{}});
        position = method(transform_c, "get_position", {{}});
        forward = method(transform_c, "get_forward", {{}});
        component_object = transform_object = method(component, "get_gameObject", {{}});
        object_transform = method(object_c, "get_transform", {{}});
        object_name = method(unity, "get_name", {{}});
        in_hierarchy = method(object_c, "get_activeInHierarchy", {{}});
        layer = method(object_c, "get_layer", {{}});
        active_scene = method(scenes, "GetActiveScene", {{}});
        scene_name = method(scene, "GetNameInternal", {{""}});
        in_children = method(object_c, "GetComponentsInChildren", {{t, b}});
        in_parent = method(object_c, "GetComponentInParent", {{t, b}, {t}});
        renderer_bounds = method(renderer_c, "get_bounds", {{}});
        collider_bounds = method(collider_c, "get_bounds", {{}});
        skinned_c = cls("SkinnedMeshRenderer"), sprite_c = cls("SpriteRenderer"), filter_c = cls("MeshFilter"), box_c = cls("BoxCollider"), mesh_collider_c = cls("MeshCollider");
        filter_t = type(filter_c);
        collider2d_c = cls("Collider2D"), box2d_c = cls("BoxCollider2D"), collider2d_t = type(collider2d_c);
        collider2d_bounds = method(collider2d_c, "get_bounds", {{}});
        box2d_offset = method(collider2d_c, "get_offset", {{}});
        box2d_size = method(box2d_c, "get_size", {{}});
        matrix_of = method(transform_c, "get_localToWorldMatrix", {{}});
        get_component = method(object_c, "GetComponent", {{t}});
        for (const auto& m : renderer_c.handle ? rt.methods(renderer_c) : std::vector<MethodInfo>{})
            if (m.name == "get_bounds_Injected") native_calls = m.params.size() == 2;
        local_bounds = method(renderer_c, "get_localBounds", {{}});
        skinned_bounds = method(skinned_c, "get_localBounds", {{}});
        root_bone = method(skinned_c, "get_rootBone", {{}});
        filter_mesh = method(filter_c, "get_sharedMesh", {{}});
        mesh_bounds = method(mesh_c, "get_bounds", {{}});
        sprite_of = method(sprite_c, "get_sprite", {{}});
        sprite_bounds = method(cls("Sprite"), "get_bounds", {{}});
        box_center = method(box_c, "get_center", {{}});
        box_size = method(box_c, "get_size", {{}});
        collider_mesh = method(mesh_collider_c, "get_sharedMesh", {{}});
        corners = method(rect_c, "GetWorldCorners", {{"UnityEngine.Vector3[]"}});
        render_mode = method(canvas_c, "get_renderMode", {{}});
        world_camera = method(canvas_c, "get_worldCamera", {{}});
        main_camera = method(camera_c, "get_main", {{}});
        fov = method(camera_c, "get_fieldOfView", {{}});
        orthographic = method(camera_c, "get_orthographic", {{}});
        ortho_size = method(camera_c, "get_orthographicSize", {{}});
        to_screen = method(camera_c, "WorldToScreenPoint", {{"UnityEngine.Vector3"}, {"UnityEngine.Vector3", ""}});
        view_matrix = method(camera_c, "get_worldToCameraMatrix", {{}});
        camera_depth = method(camera_c, "get_depth", {{}});
        camera_used = method(rt.find_class("UnityEngine.Behaviour"), "get_isActiveAndEnabled", {{}});
        projection_matrix = method(camera_c, "get_projectionMatrix", {{}});
        camera_rect = method(camera_c, "get_rect", {{}});
        culling_mask = method(camera_c, "get_cullingMask", {{}});
        mesh_renderer_c = cls("MeshRenderer");
        renderer_enabled = method(renderer_c, "get_enabled", {{}});
        forced_off = method(renderer_c, "get_forceRenderingOff", {{}});
        shadow_mode = method(renderer_c, "get_shadowCastingMode", {{}});
        is_visible = method(renderer_c, "get_isVisible", {{}});
        materials_of = method(renderer_c, "get_sharedMaterials", {{}});
        queue_of = method(material_c, "get_renderQueue", {{}});
        scs_c = rt.find_class("SadCatStudios.Rendering.ScsRenderPipeline");
        pipeline = method(rt.find_class("UnityEngine.Rendering.RenderPipelineManager"), "get_currentPipeline", {{}});
    }

    // ---- the tree ----
    struct Root {
        Value object, transform;
        std::int64_t scene{}, order{};
    };
    struct Open {  // an object whose children are being listed
        Value transform;
        std::int64_t next{}, count{};
        std::size_t row{};
    };
    std::vector<Root> roots, found;
    std::map<std::int64_t, std::string> scene_names;
    std::size_t objects = 0;
    std::int64_t in_scenes = 0;  // with find_loaded
    double scan_due = 0;

    bool walking = false, scanning = false;
    std::uint64_t revision = 0;
    Value all;                // Transform[]
    std::size_t at = 0, count = 0;
    std::vector<Open> stack;
    std::size_t root = 0, matches = 0;
    SceneTree tree;

    void begin(const SceneRequest& q) {
        walking = true;
        revision = q.revision;
        tree = {};
        stack.clear();
        root = matches = 0;
        const double from = now();
        scanning = q.rescan || !q.search.empty() || from >= scan_due;
        if (!scanning) return;
        std::string error;
        at = count = 0;
        in_scenes = 0;
        found.clear();
        all = find_all ? call(find_all, nullptr, find_all.info.params.size() == 3 ? std::vector<Value>{transform_t, Value::of(std::string("Include")), Value::of(std::string("None"))} : std::vector<Value>{transform_t, Value::of(true)}, &error)
                       : call(find_loaded ? find_loaded : find_active, nullptr, {transform_t}, &error);
        if (is_object(all)) count = rt.array_length(all.object);
        tree.error = error;
        // This call cannot be split, so repeat it only as often as costs next to nothing.
        const double cost = now() - from;
        scan_due = from + std::max(1000.0, cost * 200);
    }

    void scan_one() {
        const Value transform = rt.get_element(all.object, at++).value;
        std::string error;
        if (!is_object(transform) || is_object(call(get_parent, transform.object, {}, &error)) || !error.empty()) return;
        Root r{call(transform_object, transform.object), transform, 0, call(sibling, transform.object).integer};
        if (!is_object(r.object)) return;
        const Value scene = scene_of ? call(scene_of, r.object.object) : call(active_scene, nullptr);
        if (const Value* handle = member(scene, 0)) r.scene = handle->kind == Value::Kind::Uint ? static_cast<std::int64_t>(handle->natural) : handle->integer;
        if (find_loaded) {
            if (!r.scene) return;
            in_scenes += call(hierarchy_count, transform.object).integer;
        }
        if (!scene_names.contains(r.scene)) {
            const Value* handle = member(scene, 0);
            const Value name = handle ? call(scene_name, nullptr, {scene_name && scene_name.info.params[0].type == "System.Int32" ? *handle : scene}) : Value{};
            scene_names[r.scene] = !name.text.empty() ? name.text : tr("Scene", "场景");
        }
        found.push_back(std::move(r));
    }

    void end_scan() {
        scanning = false;
        all = {};
        objects = find_loaded && in_scenes ? static_cast<std::size_t>(in_scenes) : count;
        std::sort(found.begin(), found.end(), [&](const Root& a, const Root& b) {
            const auto key = [&](const Root& r) { return std::make_tuple(scene_names[r.scene] == "DontDestroyOnLoad", std::cref(scene_names[r.scene]), r.scene, r.order); };
            return key(a) < key(b);
        });
        roots = std::move(found);
        found.clear();
        std::erase_if(scene_names, [&](const auto& s) { return std::none_of(roots.begin(), roots.end(), [&](const Root& r) { return r.scene == s.first; }); });
    }

    void add(const SceneRequest& q, const Value& object, const Value& transform, int depth) {
        std::string error;
        SceneRow row;
        row.name = call(object_name, object.object, {}, &error).text;
        if (!error.empty()) return;  // destroyed in the meantime
        row.object = object.object;
        row.depth = depth;
        row.children = static_cast<int>(call(child_count, transform.object).integer);
        row.active = !in_hierarchy || call(in_hierarchy, object.object).truth;
        const bool searching = !q.search.empty();
        row.match = searching && contains(row.name, q.search);
        matches += row.match;
        row.open = row.children && (searching || q.open.contains(object.object->identity()));
        tree.rows.push_back(std::move(row));
        stack.push_back({transform, 0, tree.rows.back().open ? tree.rows.back().children : 0, tree.rows.size() - 1});
    }

    // Returns false at the end.
    bool list_one(const SceneRequest& q) {
        const bool searching = !q.search.empty();
        if (searching && matches >= kMostMatches && !tree.cut) {
            tree.cut = true;
            root = roots.size();
            for (auto& o : stack) o.count = o.next;
        }
        if (!stack.empty()) {
            Open& top = stack.back();
            if (top.next < top.count) {
                const Value child = call(get_child, top.transform.object, {integer(top.next++)});
                const int depth = tree.rows[top.row].depth + 1;
                if (!is_object(child)) return true;
                const Value object = call(transform_object, child.object);
                if (is_object(object)) add(q, object, child, depth);  // invalidates `top`
                return true;
            }
            // Drop what neither matches nor contains a match.
            if (searching && top.row + 1 == tree.rows.size() && !tree.rows[top.row].match) tree.rows.pop_back();
            stack.pop_back();
            return true;
        }
        if (root >= roots.size()) return false;
        const Root& r = roots[root];
        if (!root || roots[root - 1].scene != r.scene) {
            if (searching && !tree.rows.empty() && !tree.rows.back().object) tree.rows.pop_back();  // nothing found in it
            SceneRow head;
            head.name = scene_names[r.scene];
            head.open = searching || !q.folded.contains(head.name);
            head.active = true;
            for (const auto& other : roots) head.children += other.scene == r.scene;
            tree.rows.push_back(std::move(head));
        }
        ++root;
        if (!searching && q.folded.contains(scene_names[r.scene])) return true;
        // Between scans an object may have been destroyed or have got a parent.
        std::string error;
        if (is_object(call(get_parent, r.transform.object, {}, &error)) || !error.empty()) return true;
        add(q, r.object, r.transform, 1);
        return true;
    }

    SceneTree walk(const SceneRequest& q) {
        const hook::Hub::Quiet guard;
        prepare();
        rt.collect();
        const double from = now();
        if (!walking || revision != q.revision) begin(q);
        while (now() - from < kStep) {
            if (scanning) {
                if (at < count) scan_one();
                else end_scan();
            } else if (!list_one(q)) {
                if (!q.search.empty() && !tree.rows.empty() && !tree.rows.back().object) tree.rows.pop_back();
                walking = false;
                tree.done = true;
                tree.objects = objects;
                return std::move(tree);
            }
        }
        return {};
    }

    // Accepts a GameObject or a component.
    Value game_object(const ObjectPtr& object) {
        prepare();
        Value v;
        if (!object) return v;
        std::string error;
        const Handle cls = rt.class_of(object);
        const auto parent = rt.parent_of();
        const ClassInfo component = rt.find_class("UnityEngine.Component");
        for (Handle c = cls; c; c = parent(c)) {
            if (c == component.handle) return call(component_object, object, {}, &error);
            if (c == object_c.handle) {
                v.kind = Value::Kind::Object;
                v.object = object;
                v.cls = cls;
                return v;
            }
        }
        return v;
    }

    // ---- the frame ----
    struct Observer final : CallObserver {
        std::weak_ptr<Impl> owner;
        void enter(Call&) override {
            const auto impl = owner.lock();
            if (!impl) return;
            const double from = now();
            try {
                impl->draw();
                std::lock_guard lock(impl->state_mutex);
                impl->state.milliseconds = now() - from;
            } catch (...) {
                impl->report(failure(tr("An error in the game's own code", "游戏自身的代码出错")));
            }
        }
        void leave(Call&) override {}
    };
    std::shared_ptr<Observer> observer;
    Value target, target_transform;
    struct Part {
        Value object;      // the renderer or collider
        Value transform;   // what its own bounds are relative to; nothing if they are unknown
        Vec middle, extent;
    };
    std::vector<Part> parts;
    FrameState::Kind parts_kind = FrameState::None;
    const Method* parts_bounds = &renderer_bounds;
    double parts_due = 0;
    Box parts_box;  // in the space of the frame
    bool turned = false;

    bool built = false;
    std::string build_error;
    // A mesh of thin strips.
    struct Strips {
        Value mesh, vertices;
        std::vector<Vec> points;
    };
    Strips solid, dashed, screen;
    Value on_top, in_front, behind;  // materials: drawn over everything, where nothing is in front, where something is
    bool by_depth = false;           // whether the last two work
    Value corner_array;
    Value overlay, overlay_transform, overlay_renderer;
    Method set_vertices, set_bounds, draw_mesh, destroy, set_mesh;

    mutable std::mutex state_mutex;
    FrameState state;
    void report(FrameState s) {
        std::lock_guard lock(state_mutex);
        state = std::move(s);
    }

    static constexpr std::size_t kEdges = 12;  // of a box
    static constexpr std::size_t kDashes = 64;  // at most, per edge
    void set_flags(const Value& object) {
        std::string ignored;
        call(method(rt.find_class("UnityEngine.Object"), "set_hideFlags", {{""}}), object.object, {integer(kHidden)}, &ignored);
    }

    Strips make_strips(std::size_t strips, std::string& error) {
        Strips made;
        made.points.assign(strips * 4, {});
        CallResult array = rt.make_array(vector_c, made.points.size());
        made.vertices = array.value;
        error = array.error;
        if (error.empty()) made.mesh = create(mesh_c, method(mesh_c, ".ctor", {{}}), {}, error);
        if (!error.empty()) return {};
        set_flags(made.mesh);
        std::vector<std::int32_t> triangles;
        for (std::int32_t e = 0; e < static_cast<std::int32_t>(strips); ++e)
            for (const std::int32_t i : {0, 1, 2, 2, 1, 3}) triangles.push_back(e * 4 + i);
        array = rt.make_array(int_c, triangles.size());
        error = array.error;
        if (error.empty()) error = rt.fill_array(array.value.object, triangles.data(), triangles.size() * sizeof(std::int32_t));
        if (error.empty()) call(set_vertices, made.mesh.object, {made.vertices}, &error);
        if (error.empty()) call(method(mesh_c, "set_triangles", {{"System.Int32[]"}}), made.mesh.object, {array.value}, &error);
        return made;
    }

    // `test` is a UnityEngine.Rendering.CompareFunction, for the distance to what is drawn already.
    Value make_material(const Value& shader, int test, float opacity, std::string& error, bool only_depth = false) {
        const Value made = create(material_c, method(material_c, ".ctor", {{"UnityEngine.Shader"}}), {shader}, error);
        if (!error.empty()) return {};
        set_flags(made);
        const Method set_int = method(material_c, "SetInt", {{"System.String", "System.Int32"}});
        const Method set_float = method(material_c, "SetFloat", {{"System.String", "System.Single"}});
        const std::pair<const char*, int> settings[] = {{"_SrcBlend", only_depth ? 0 : 5}, {"_DstBlend", only_depth ? 1 : 10}, {"_Cull", 0}, {"_ZWrite", only_depth}, {"_ZTest", test}};
        for (const auto& [name, n] : settings)
            if (set_int) call(set_int, made.object, {Value::of(std::string(name)), integer(n)});
            else call(set_float, made.object, {Value::of(std::string(name)), real(static_cast<float>(n))});
        call(method(material_c, "SetColor", {{"System.String", "UnityEngine.Color"}}), made.object,
             {Value::of(std::string("_Color")), structure({real(0.2f), real(1.0f), real(0.35f), real(opacity)})});
        call(method(material_c, "set_renderQueue", {{"System.Int32"}}), made.object, {integer(5000)});
        return made;
    }

    void build() {
        built = true;
        std::string& error = build_error;
        error.clear();
        const ClassInfo shader_c = rt.find_class("UnityEngine.Shader"), graphics = rt.find_class("UnityEngine.Graphics");
        const Method find = method(shader_c, "Find", {{"System.String"}});
        Value shader;
        by_depth = false;
        for (const char* name : {"Hidden/Internal-Colored", "Sprites/Default", "UI/Default"})
            if (!is_object(shader)) {
                shader = call(find, nullptr, {Value::of(std::string(name))}, &error);
                by_depth = is_object(shader) && std::string_view(name) == "Hidden/Internal-Colored";  // the others have no _ZTest
            }
        if (!is_object(shader)) {
            if (error.empty()) error = tr("The game has no suitable shader", "游戏里没有合适的着色器");
            return;
        }
        error.clear();
        on_top = make_material(shader, 8, 1, error);
        if (error.empty()) in_front = make_material(shader, 4, 1, error);
        if (error.empty()) behind = make_material(shader, 5, 0.8f, error);
        if (!error.empty()) return;
        CallResult four = rt.make_array(vector_c, 4);
        corner_array = four.value;
        error = four.error;
        if (!error.empty()) return;
        set_vertices = method(mesh_c, "set_vertices", {{"UnityEngine.Vector3[]"}});
        set_bounds = method(mesh_c, "set_bounds", {{"UnityEngine.Bounds"}});
        draw_mesh = method(graphics, "DrawMesh", {{"UnityEngine.Mesh", "UnityEngine.Matrix4x4", "UnityEngine.Material", "System.Int32", "UnityEngine.Camera", "", "", "", "", "", "", ""}});
        solid = make_strips(kEdges, error);
        if (error.empty()) dashed = make_strips(kEdges * kDashes, error);
        if (error.empty() && !draw_mesh) error = tr("The game was built without Graphics.DrawMesh", "游戏裁剪掉了 Graphics.DrawMesh");
    }

    // ---- pipelines other than the built-in one ----
    // They may not draw our shader, but the engine carries out drawing commands whatever the pipeline. So the frame
    // goes into a picture of its own, after the depth of everything that may hide it, and a canvas shows that picture.
    struct Look {  // how the game sees the scene
        Value view, projection;
        float x = 0, y = 0, width = 1, height = 1;  // where on the screen
    };
    ClassInfo scs_c;  // SadCatStudios.Rendering.ScsRenderPipeline, of the game REPLACED
    std::map<std::pair<Handle, std::string>, FieldInfo> known_fields;
    Value field_of(const Value& of, const char* name) {
        if (of.kind == Value::Kind::Struct) {
            for (const auto& [n, v] : of.fields)
                if (n == name) return v;
            return {};
        }
        if (!is_object(of)) return {};
        const auto [entry, is_new] = known_fields.try_emplace({of.cls, name});
        if (is_new)
            for (const auto& f : rt.fields(rt.class_info(of.cls)))
                if (f.name == name) entry->second = f;
        return entry->second.handle ? rt.get(of.object, entry->second).value : Value{};
    }
    std::optional<Look> look_of(const Value& used, const Value& camera) {
        Look look;
        look.view = call(view_matrix, camera.object), look.projection = call(projection_matrix, camera.object);
        if (look.view.fields.size() != 16 || look.projection.fields.size() != 16) return {};
        const Value rect = camera_rect ? call(camera_rect, camera.object) : Value{};
        if (member(rect, 3)) {
            float sides[4];
            for (std::size_t i = 0; i < 4; ++i) sides[i] = static_cast<float>(member(rect, i)->real);
            const float right = std::min(sides[0] + sides[2], 1.0f), top = std::min(sides[1] + sides[3], 1.0f);
            look.x = std::max(sides[0], 0.0f), look.y = std::max(sides[1], 0.0f), look.width = right - look.x, look.height = top - look.y;
            if (!(look.width > 0.01f && look.height > 0.01f)) return {};
        }
        if (scs_c.handle && is_object(used) && used.cls == scs_c.handle) fix_shape(used, look);
        return look;
    }
    // This pipeline shows less than the camera says, with bars above and below. Only its own matrix tells.
    void fix_shape(const Value& used, Look& look) {
        const Value manager = field_of(used, "_frameManager"), frames = field_of(manager, "_sceneFrames");
        if (!is_object(frames)) return;
        const Value both = field_of(rt.get_element(frames.object, static_cast<std::size_t>(field_of(manager, "_currFrameIdx").integer)).value, "_nonJitteredProjectionViewMatrix");
        if (both.fields.size() != 16) return;
        // The view matrix has no scale, so the rows show that of the projection.
        const auto row = [&](std::size_t i) { return Vec{static_cast<float>(both.fields[i].second.real), static_cast<float>(both.fields[i + 4].second.real), static_cast<float>(both.fields[i + 8].second.real)}.length(); };
        const float across = row(0), up = row(1), camera_across = static_cast<float>(look.projection.fields[0].second.real), camera_up = static_cast<float>(look.projection.fields[5].second.real);
        if (!(across > 0 && up > 0 && camera_across > 0 && camera_up > 0)) return;
        const float wider = (up / across) / (camera_up / camera_across);
        look.projection.fields[0].second = real(across), look.projection.fields[5].second = real(up);
        if (wider > 1) look.y += look.height * (1 - 1 / wider) / 2, look.height /= wider;
        else look.x += look.width * (1 - wider) / 2, look.width *= wider;
    }

    // ---- what may hide the frame ----
    struct Hider {
        Value renderer;
        std::vector<std::int64_t> submeshes;  // the opaque ones
        Vec middle;
        float radius{};
        bool visible{};
    };
    std::vector<Hider> hiders, next_hiders;
    Value hider_list;  // Renderer[], being looked through
    std::size_t hider_at = 0, hider_count = 0;
    double hiders_due = 0;
    static constexpr double kHiderTime = 0.7;         // milliseconds per frame for looking through the list
    static constexpr std::size_t kMostHiders = 1000;  // drawn per frame

    void find_hiders(std::int64_t mask) {
        const double from = now();
        if (!is_object(hider_list)) {
            if (from < hiders_due) return;
            hider_list = find_active ? call(find_active, nullptr, {renderer_t})
                                     : call(find_all, nullptr, find_all.info.params.size() == 3 ? std::vector<Value>{renderer_t, Value::of(std::string("Exclude")), Value::of(std::string("None"))} : std::vector<Value>{renderer_t, Value::of(false)});
            hider_at = 0;
            hider_count = is_object(hider_list) ? rt.array_length(hider_list.object) : 0;
            // This call cannot be split, so repeat it only as often as costs next to nothing.
            hiders_due = from + std::max(500.0, (now() - from) * 200);
        }
        while (hider_at < hider_count && now() - from < kHiderTime) look_at_renderer(rt.get_element(hider_list.object, hider_at++).value, mask);
        if (hider_at < hider_count) return;
        hider_list = {};
        // Levels of detail that are not shown are not visible. Some pipelines do not tell, then all count.
        if (std::any_of(next_hiders.begin(), next_hiders.end(), [](const Hider& h) { return h.visible; })) std::erase_if(next_hiders, [](const Hider& h) { return !h.visible; });
        hiders = std::move(next_hiders);
        next_hiders.clear();
    }
    void look_at_renderer(const Value& renderer, std::int64_t mask) {
        // Sprites, particles, lines and texts leave no depth.
        if (!is_object(renderer) || (renderer.cls != mesh_renderer_c.handle && renderer.cls != skinned_c.handle)) return;
        const ObjectPtr& self = renderer.object;
        if (renderer_enabled && !call(renderer_enabled, self).truth) return;
        if (forced_off && call(forced_off, self).truth) return;
        if (shadow_mode && call(shadow_mode, self).integer == 3) return;  // only its shadow is shown
        const Value object = call(component_object, self);
        if (!is_object(object) || !((mask >> call(layer, object.object).integer) & 1)) return;
        const Value b = call(renderer_bounds, self);
        if (!member(b, 1)) return;
        Hider h{renderer, {}, vec(member(b, 0)), vec(member(b, 1)).length(), !is_visible || call(is_visible, self).truth};
        const Value used = call(materials_of, self);
        if (is_object(used)) {
            const std::size_t n = rt.array_length(used.object);
            for (std::size_t i = 0; i < n; ++i) {
                const Value material = rt.get_element(used.object, i).value;
                if (is_object(material) && (!queue_of || call(queue_of, material.object).integer <= 2500)) h.submeshes.push_back(static_cast<std::int64_t>(i));
            }
        } else if (!materials_of) {
            h.submeshes.push_back(0);
        }
        if (!h.submeshes.empty()) next_hiders.push_back(std::move(h));
    }

    void forget_hiders() {
        hiders.clear();
        next_hiders.clear();
        hider_list = {};
        hiders_due = 0;
    }

    // Adds the depth of what lies between the eye and a ball around the frame.
    std::size_t draw_hiders(const Vec& eye, const Vec& ahead, const Vec& middle, float radius, std::string& error) {
        const Vec to = middle - eye;
        const float far_away = to.length() + radius;
        const bool parallel = ahead.length() > 0;
        std::size_t drawn = 0;
        for (Hider& h : hiders) {
            if (drawn >= kMostHiders || !error.empty()) break;
            if (!is_object(h.renderer)) continue;
            const Vec there = h.middle - eye;
            const float size = h.radius * 1.5f, distance = there.length();  // it may have moved since
            if (parallel) {
                if (cross(h.middle - middle, ahead).length() > size + radius) continue;
            } else if (distance > size && to.length() > radius) {
                if (distance - size > far_away) continue;
                const float angle = std::atan2(cross(there, to).length(), there.x * to.x + there.y * to.y + there.z * to.z);
                if (angle > std::asin(size / distance) + std::asin(radius / to.length())) continue;
            }
            for (const std::int64_t i : h.submeshes) {
                std::string gone;
                call(cmd_renderer, commands.object, {h.renderer, depth_only, integer(i), integer(0)}, &gone);
                if (!gone.empty()) {  // destroyed since
                    h.renderer = {};
                    break;
                }
                ++drawn;
            }
        }
        return drawn;
    }

    Strips card;  // shows the picture
    Value picture, commands, picture_material, depth_only;
    std::int64_t picture_width = 0, picture_height = 0;
    float picture_x = 0, picture_y = 0;
    Method view_matrix, projection_matrix, camera_rect, culling_mask, renderer_enabled, forced_off, shadow_mode, is_visible, materials_of, queue_of;
    ClassInfo mesh_renderer_c;
    Method cmd_renderer, cmd_target, cmd_clear, cmd_view, cmd_draw, cmd_reset, execute, to_target, set_texture;

    void build_picture(const Look& look, std::string& error) {
        build_overlay(error);
        if (!error.empty()) return;
        const Vec middle = vec(ptr(call(position, overlay_transform.object, {}, &error)));
        picture_x = look.x, picture_y = look.y;
        picture_width = std::llround(middle.x * 2 * look.width), picture_height = std::llround(middle.y * 2 * look.height);
        if (error.empty() && (picture_width < 1 || picture_height < 1)) error = tr("The screen has no size", "屏幕没有大小");
        if (!error.empty()) return;
        const ClassInfo buffer_c = rt.find_class("UnityEngine.Rendering.CommandBuffer"), texture_c = rt.find_class("UnityEngine.RenderTexture"), vector2_c = rt.find_class("UnityEngine.Vector2");
        const std::string id = "UnityEngine.Rendering.RenderTargetIdentifier", b = "System.Boolean", i = "System.Int32", m = "UnityEngine.Matrix4x4";
        cmd_reset = method(buffer_c, "Clear", {{}});
        cmd_target = method(buffer_c, "SetRenderTarget", {{id}, {id, id}});
        cmd_clear = method(buffer_c, "ClearRenderTarget", {{b, b, "UnityEngine.Color"}});
        cmd_view = method(buffer_c, "SetViewProjectionMatrices", {{m, m}});
        cmd_draw = method(buffer_c, "DrawMesh", {{"UnityEngine.Mesh", m, "UnityEngine.Material", i, i}});
        cmd_renderer = method(buffer_c, "DrawRenderer", {{"UnityEngine.Renderer", "UnityEngine.Material", i, i}});
        for (const Method* m_ : {&cmd_reset, &cmd_target, &cmd_clear, &cmd_view, &cmd_draw, &cmd_renderer})
            if (!*m_) error = tr("The game was built without drawing commands", "游戏裁剪掉了绘制命令");
        if (!error.empty()) return;
        execute = method(rt.find_class("UnityEngine.Graphics"), "ExecuteCommandBuffer", {{""}});
        to_target = method(rt.find_class(id), "op_Implicit", {{"UnityEngine.Texture"}});
        set_texture = method(canvas_renderer_c, "SetTexture", {{"UnityEngine.Texture"}});
        commands = create(buffer_c, method(buffer_c, ".ctor", {{}}), {}, error);
        if (error.empty()) picture = create(texture_c, method(texture_c, ".ctor", {{i, i, i, "UnityEngine.RenderTextureFormat"}}), {integer(picture_width), integer(picture_height), integer(24), integer(0)}, error);
        if (!error.empty()) return;
        set_flags(picture);
        const Value shader = call(method(rt.find_class("UnityEngine.Shader"), "Find", {{"System.String"}}), nullptr, {Value::of(std::string("UI/Default"))}, &error);
        if (error.empty()) picture_material = create(material_c, method(material_c, ".ctor", {{"UnityEngine.Shader"}}), {shader}, error);
        if (!error.empty()) return;
        set_flags(picture_material);
        const Value plain = call(method(rt.find_class("UnityEngine.Shader"), "Find", {{"System.String"}}), nullptr, {Value::of(std::string("Hidden/Internal-Colored"))}, &error);
        if (error.empty()) depth_only = make_material(plain, 4, 0, error, true);
        if (error.empty()) card = make_strips(1, error);
        if (!error.empty()) return;
        call(method(canvas_renderer_c, "SetMaterial", {{"UnityEngine.Material", "System.Int32"}}), overlay_renderer.object, {picture_material, integer(0)}, &error);
        const CallResult corners_ = rt.make_array(vector2_c, 4);
        const float whole[] = {0, 0, 0, 1, 1, 0, 1, 1};
        if (error.empty()) error = corners_.error.empty() ? rt.fill_array(corners_.value.object, whole, sizeof whole) : corners_.error;
        if (error.empty()) call(method(mesh_c, "set_uv", {{"UnityEngine.Vector2[]"}}), card.mesh.object, {corners_.value}, &error);
        const float left = middle.x * (look.x * 2 - 1), right = left + middle.x * 2 * look.width, low = middle.y * (look.y * 2 - 1), high = low + middle.y * 2 * look.height;
        card.points = {{left, low}, {left, high}, {right, low}, {right, high}};
        if (error.empty()) upload(card, error);
        call(set_texture, overlay_renderer.object, {picture}, &error);
        call(set_mesh, overlay_renderer.object, {card.mesh}, &error);
    }

    // Shows what `fill` adds to the commands. Returns an error, or an empty string.
    template <class Fill> std::string draw_picture(const Look& look, Fill fill) {
        std::string error;
        if (is_object(overlay)) {
            call(object_name, overlay.object, {}, &error);  // destroyed by the game?
            if (!error.empty()) overlay = {};
        }
        bool fits = is_object(overlay) && is_object(picture);
        if (fits) {
            const Vec middle = vec(ptr(call(position, overlay_transform.object)));
            fits = look.x == picture_x && look.y == picture_y && std::llround(middle.x * 2 * look.width) == picture_width && std::llround(middle.y * 2 * look.height) == picture_height;
        }
        if (!fits) {
            discard_overlay();
            build_picture(look, error = {});
        }
        overlay_shown = true;
        if (error.empty()) call(cmd_reset, commands.object, {}, &error);
        const Value to = call(to_target, nullptr, {picture}, &error);
        if (error.empty()) call(cmd_target, commands.object, cmd_target.info.params.size() == 1 ? std::vector<Value>{to} : std::vector<Value>{to, to}, &error);
        if (error.empty()) call(cmd_clear, commands.object, {Value::of(true), Value::of(true), structure({real(0), real(0), real(0), real(0)})}, &error);
        if (error.empty()) call(cmd_view, commands.object, {look.view, look.projection}, &error);
        if (error.empty()) fill(error);
        if (error.empty()) call(execute, nullptr, {commands}, &error);
        return error;
    }

    // Screens overlaid on the picture are drawn after all cameras, so this needs a canvas of its own.
    void build_overlay(std::string& error) {
        const Method constructor = method(object_c, ".ctor", {{"System.String"}}), add_component = method(object_c, "AddComponent", {{"System.Type"}});
        const auto make = [&] {
            const Value made = create(object_c, constructor, {Value::of(std::string("LudoLens"))}, error);
            if (error.empty()) set_flags(made);
            return made;
        };
        overlay = make();
        if (!error.empty()) return;
        const Value canvas = call(add_component, overlay.object, {canvas_t}, &error);
        if (!error.empty() || !is_object(canvas)) return;
        call(method(canvas_c, "set_renderMode", {{""}}), canvas.object, {integer(0)}, &error);
        call(method(canvas_c, "set_sortingOrder", {{"System.Int32"}}), canvas.object, {integer(32767)});
        overlay_transform = call(object_transform, overlay.object, {}, &error);
        const Value child = make();
        if (!error.empty()) return;
        call(method(transform_c, "SetParent", {{"UnityEngine.Transform", "System.Boolean"}}), call(object_transform, child.object).object, {overlay_transform, Value::of(false)}, &error);
        overlay_renderer = call(add_component, child.object, {canvas_renderer_t}, &error);
        screen = make_strips(kEdges, error);
        if (!error.empty()) return;
        call(method(canvas_renderer_c, "set_materialCount", {{"System.Int32"}}), overlay_renderer.object, {integer(1)}, &error);
        call(method(canvas_renderer_c, "SetMaterial", {{"UnityEngine.Material", "System.Int32"}}), overlay_renderer.object, {on_top, integer(0)}, &error);
        set_mesh = method(canvas_renderer_c, "SetMesh", {{"UnityEngine.Mesh"}});
        if (error.empty() && !set_mesh) error = tr("The game was built without CanvasRenderer.SetMesh", "游戏裁剪掉了 CanvasRenderer.SetMesh");
    }

    void discard(Value& object) {
        std::string ignored;
        if (!is_object(object)) return;
        if (!destroy) destroy = method(rt.find_class("UnityEngine.Object"), "Destroy", {{"UnityEngine.Object"}, {"UnityEngine.Object", "System.Single"}});
        if (destroy) call(destroy, nullptr, destroy.info.params.size() == 2 ? std::vector<Value>{object, real(0)} : std::vector<Value>{object}, &ignored);
        object = {};
    }
    void discard_overlay() {
        discard(overlay);  // and its child
        if (is_object(commands)) call(method(rt.class_info(commands.cls), "Dispose", {{}}), commands.object);
        if (is_object(picture)) call(method(rt.class_info(picture.cls), "Release", {{}}), picture.object);
        commands = {};
        for (Value* v : {&picture, &picture_material, &depth_only, &card.mesh}) discard(*v);
        card = {};
        discard(screen.mesh);
        screen = {};
        overlay_transform = overlay_renderer = {};
    }

    using Lines = std::vector<std::pair<Vec, Vec>>;

    static Lines edges(const Corners& c) {
        Lines out;
        for (int a = 0; a < 8; ++a)
            for (const int bit : {1, 2, 4})
                if (!(a & bit)) out.emplace_back(c[a], c[a | bit]);
        return out;
    }

    // Cuts lines into dashes that look equally long wherever they are.
    template <class Side, class Half> static Lines dashes(const Lines& lines, Side side, Half half) {
        Lines out;
        for (const auto& [from, to] : lines) {
            const float length = (to - from).length();
            if (!(length > 1e-9f)) continue;
            const Vec along = (to - from) * (1 / length);
            const float least = length / (2 * kDashes - 1);
            for (float at = 0; at < length;) {
                const Vec p = from + along * at, look = side(p);
                const float slant = look.length() > 1e-9f ? cross(along, look).length() / look.length() : 1;
                const float step = std::max(half(p) * 10 / std::max(slant, 0.2f), least);
                out.emplace_back(p, from + along * std::min(at + step, length));
                at += step * 2;
            }
        }
        return out;
    }

    // Each line becomes a strip that faces the eye. `half` gives half its width at a point.
    template <class Side, class Half> static void outline(std::vector<Vec>& points, const Lines& lines, Side side, Half half) {
        std::size_t n = 0;
        for (const auto& [from, to] : lines) {
            if (n + 4 > points.size()) break;
            const Vec edge = to - from;
            Vec s = cross(edge, side(from + edge * 0.5f));
            const float length = s.length();
            s = length > 1e-9f ? s * (1 / length) : Vec{};
            // A little longer, so that corners close.
            const Vec more = edge.length() > 1e-9f ? edge * (1 / edge.length()) : Vec{};
            const float h = half(from), k = half(to);
            points[n++] = from - more * h - s * h;
            points[n++] = from - more * h + s * h;
            points[n++] = to + more * k - s * k;
            points[n++] = to + more * k + s * k;
        }
        std::fill(points.begin() + static_cast<std::ptrdiff_t>(n), points.end(), points[0]);  // unused strips vanish
    }

    void upload(const Strips& to, std::string& error) {
        error = rt.fill_array(to.vertices.object, to.points.data(), to.points.size() * sizeof(Vec));
        call(set_vertices, to.mesh.object, {to.vertices}, &error);
        Box around;
        for (const Vec& p : to.points) around.add(p);
        if (set_bounds) call(set_bounds, to.mesh.object, {structure({value((around.low + around.high) * 0.5f), value((around.high - around.low) * 0.5f)})}, &error);
    }

    bool collect_parts(const Value& type, const Method& bounds, FrameState::Kind kind) {
        if (!is_object(type) || !bounds) return false;
        const Value list = call(in_children, target.object, {type, Value::of(false)});
        if (!is_object(list)) return false;
        const std::size_t n = rt.array_length(list.object);
        for (std::size_t i = 0; i < n; ++i)
            if (Value v = rt.get_element(list.object, i).value; is_object(v)) parts.push_back({std::move(v), {}, {}, {}});
        parts_kind = kind;
        parts_bounds = &bounds;
        return !parts.empty();
    }

    // 16 numbers, column by column. `wrapped` is often stripped; the function of the engine behind it stays.
    std::optional<std::array<float, 16>> matrix(const Method& wrapped, const char* inner, const Value& on) {
        std::array<float, 16> out{};
        if (!wrapped) return rt.call_engine(inner, on.object, native_calls, out.data()) ? std::optional(out) : std::nullopt;
        const Value m = call(wrapped, on.object);
        if (m.fields.size() != 16) return {};
        for (std::size_t i = 0; i < 16; ++i) out[i] = static_cast<float>(m.fields[i].second.real);
        return out;
    }

    // ---- lines of scripts ----
    std::map<int, Value> carriers;  // the transforms of the objects they are on

    Value seeing_camera() {
        if (const Value camera = call(main_camera, nullptr); is_object(camera)) return camera;
        std::vector<Value> cameras;
        if (camera_c.handle) rt.objects(camera_c, cameras);
        Value best;
        double highest = 0;
        for (const Value& c : cameras) {  // the last one to draw
            if (camera_used && !call(camera_used, c.object).truth) continue;
            const double depth = call(camera_depth, c.object).real;
            if (!is_object(best) || depth > highest) best = c, highest = depth;
        }
        return best;
    }

    void draw_lines(const std::map<int, drawings::Drawing>& drawn, DrawnView& out) {
        prepare();
        std::erase_if(carriers, [&](const auto& c) { return !drawn.contains(c.first); });
        const Value camera = seeing_camera();
        if (!is_object(camera)) {
            out.error = tr("There is no camera", "没有相机");
            return;
        }
        const auto view = matrix(view_matrix, "UnityEngine.Camera::get_worldToCameraMatrix_Injected", camera), lens = matrix(projection_matrix, "UnityEngine.Camera::get_projectionMatrix_Injected", camera);
        if (!view || !lens) {
            out.error = tr("The game was built without the functions that tell where the camera looks", "游戏裁剪掉了获取相机位置所需的函数");
            return;
        }
        using Four = std::array<double, 4>;
        const auto turn = [](const std::array<float, 16>& m, const Four& p) {
            Four r{};
            for (int row = 0; row < 4; ++row)
                for (int k = 0; k < 4; ++k) r[row] += static_cast<double>(m[k * 4 + row]) * p[k];
            return r;
        };
        double left = 0, low = 0, wide = 1, high = 1;  // the part of the screen that the camera fills
        if (const Value part = call(camera_rect, camera.object); part.fields.size() == 4 && part.fields[2].second.real > 0 && part.fields[3].second.real > 0)
            left = part.fields[0].second.real, low = part.fields[1].second.real, wide = part.fields[2].second.real, high = part.fields[3].second.real;
        for (const auto& [id, d] : drawn) {
            std::optional<std::array<float, 16>> place;
            if (d.on) {
                Value& transform = carriers[id];
                if (!is_object(transform)) {
                    const Value object = game_object(d.on);
                    if (is_object(object)) transform = call(object_transform, object.object);
                }
                if (is_object(transform) && rt.life_of(transform.object) == Life::Unity) place = matrix(matrix_of, "UnityEngine.Transform::get_localToWorldMatrix_Injected", transform);
                if (!place) {
                    drawings::remove_if([&](int other, const auto&) { return other == id; });
                    continue;
                }
            }
            const std::vector<double>& p = *d.lines;
            const auto seen = [&](std::size_t i) {
                Four v{p[i], p[i + 1], p[i + 2], 1};
                if (place) v = turn(*place, v);
                return turn(*view, v);  // the camera looks along -z
            };
            for (std::size_t i = 0; i + 6 <= p.size() && out.lines.size() < kMostDrawn; i += 6) {
                constexpr double kNear = 0.02;
                Four a = seen(i), b = seen(i + 3);
                if (-a[2] < kNear && -b[2] < kNear) continue;
                const auto cut = [&](Four& from, const Four& to) {
                    if (-from[2] >= kNear) return;
                    const double share = (-kNear - from[2]) / (to[2] - from[2]);
                    for (int k = 0; k < 3; ++k) from[k] += (to[k] - from[k]) * share;
                };
                cut(a, b), cut(b, a);
                const Four u = turn(*lens, a), v = turn(*lens, b);
                if (!(u[3] > 0) || !(v[3] > 0)) continue;
                DrawnLine l;
                l.color = d.color;
                const auto x = [&](const Four& q) { return static_cast<float>(left + (q[0] / q[3] + 1) / 2 * wide); };
                const auto y = [&](const Four& q) { return static_cast<float>(1 - (low + (q[1] / q[3] + 1) / 2 * high)); };
                l.x0 = x(u), l.y0 = y(u), l.x1 = x(v), l.y1 = y(v);
                if (in_picture(l)) out.lines.push_back(l);
            }
        }
    }

    // Where a GameObject or a component is, in the world.
    std::optional<std::array<double, 3>> place_of(const ObjectPtr& object) {
        if (!object || rt.life_of(object) != Life::Unity) return {};
        const Value o = game_object(object);
        const Value transform = is_object(o) ? call(object_transform, o.object) : Value{};
        const auto m = is_object(transform) ? matrix(matrix_of, "UnityEngine.Transform::get_localToWorldMatrix_Injected", transform) : std::nullopt;
        if (!m) return {};
        return std::array<double, 3>{(*m)[12], (*m)[13], (*m)[14]};
    }

    void place_sounds(const std::vector<sounds::Placed>& wanted, std::string& error) {
        prepare();
        const Value camera = seeing_camera();
        const auto view = is_object(camera) ? matrix(view_matrix, "UnityEngine.Camera::get_worldToCameraMatrix_Injected", camera) : std::nullopt;
        if (!is_object(camera)) error = tr("There is no camera", "没有相机");
        else if (!view) error = tr("The game was built without the functions that tell where the camera looks", "游戏裁剪掉了获取相机位置所需的函数");
        const auto from_camera = [&](const std::array<double, 3>& p, double w) {
            std::array<double, 3> r{};
            for (std::size_t row = 0; row < 3; ++row) r[row] = (*view)[row] * p[0] + (*view)[4 + row] * p[1] + (*view)[8 + row] * p[2] + (*view)[12 + row] * w;
            r[2] = -r[2];  // the camera looks along -z
            return r;
        };
        for (const auto& s : wanted) {
            if (s.on && rt.life_of(s.on) != Life::Unity) {
                sounds::lost(s.id);
                continue;
            }
            const auto place = s.on ? place_of(s.on) : s.at;
            if (!view || !place) {
                sounds::place(s.id, {});
                continue;
            }
            if (const auto ear = place_of(s.ear)) sounds::place(s.id, from_camera({(*place)[0] - (*ear)[0], (*place)[1] - (*ear)[1], (*place)[2] - (*ear)[2]}, 0));
            else sounds::place(s.id, from_camera(*place, 1));
        }
    }

    std::optional<Space> space_of(const Value& transform) {
        const Value m = call(matrix_of, transform.object);
        if (m.fields.size() != 16) return {};
        const auto column = [&](std::size_t i) { return Vec{static_cast<float>(m.fields[i * 4].second.real), static_cast<float>(m.fields[i * 4 + 1].second.real), static_cast<float>(m.fields[i * 4 + 2].second.real)}; };
        return Space{column(3), column(0), column(1), column(2)};
    }

    // Bounds along the axes of the world, as the engine reports them. False for an empty mesh or text.
    bool world_bounds(const Part& part, Vec& middle, Vec& extent) {
        const Value b = call(*parts_bounds, part.object.object);
        if (!member(b, 1)) return false;
        middle = vec(member(b, 0)), extent = vec(member(b, 1));
        return extent.length() > 0 || middle.length() > 0;
    }

    // Finds the bounds of a part along its own axes. The engine makes the bounds in the world from them, so they
    // are only right if they lead to the same. They do not for meshes that were merged when the game was built.
    void find_own_bounds(Part& part) {
        Vec middle, extent;
        if (!matrix_of || !world_bounds(part, middle, extent)) return;
        const Value object = call(component_object, part.object.object), own = is_object(object) ? call(object_transform, object.object) : Value{};
        const auto fits = [&](const Value& transform, const Vec& m, const Vec& e) {
            if (!is_object(transform)) return false;
            const auto space = space_of(transform);
            if (!space) return false;
            const Vec at = space->out(m), &x = space->x, &y = space->y, &z = space->z;
            const Vec reach{std::abs(x.x) * e.x + std::abs(y.x) * e.y + std::abs(z.x) * e.z, std::abs(x.y) * e.x + std::abs(y.y) * e.y + std::abs(z.y) * e.z,
                            std::abs(x.z) * e.x + std::abs(y.z) * e.y + std::abs(z.z) * e.z};
            const float allowed = extent.length() * 0.01f + middle.length() * 1e-5f;
            if (!((at - middle).length() <= allowed && (reach - extent).length() <= allowed)) return false;
            part.transform = transform, part.middle = m, part.extent = e;
            return true;
        };
        const auto try_bounds = [&](const Value& b, const Value& transform) { return member(b, 1) && fits(transform, vec(member(b, 0)), vec(member(b, 1))); };
        const auto try_mesh = [&](const Value& mesh_) { return is_object(mesh_) && try_bounds(call(mesh_bounds, mesh_.object), own); };
        const ObjectPtr& self = part.object.object;
        const Handle kind = part.object.cls;
        if (parts_kind == FrameState::Colliders) {
            if (kind == box_c.handle && box_center && box_size) {
                const Value center = call(box_center, self), size = call(box_size, self);
                fits(own, vec(&center), vec(&size) * 0.5f);
            } else if (kind == box2d_c.handle && box2d_offset && box2d_size) {
                const Value offset = call(box2d_offset, self), size = call(box2d_size, self);
                const auto flat = [](const Value& v) { return v.fields.size() == 2 ? Vec{static_cast<float>(v.fields[0].second.real), static_cast<float>(v.fields[1].second.real), 0} : Vec{}; };
                fits(own, flat(offset), flat(size) * 0.5f);
            } else if (kind == mesh_collider_c.handle && collider_mesh) {
                try_mesh(call(collider_mesh, self));
            }
        } else if (kind == skinned_c.handle) {
            Value b = local_bounds ? call(local_bounds, self) : skinned_bounds ? call(skinned_bounds, self) : Value{};
            Vec own_box[2];
            if (!member(b, 1) && (rt.call_engine("UnityEngine.Renderer::get_localBounds_Injected", part.object.object, native_calls, own_box) ||
                                  rt.call_engine("UnityEngine.SkinnedMeshRenderer::GetLocalAABB_Injected", part.object.object, native_calls, own_box)))
                b = structure({value(own_box[0]), value(own_box[1])});
            if (!root_bone || !try_bounds(b, call(root_bone, self))) try_bounds(b, own);
        } else if (local_bounds && try_bounds(call(local_bounds, self), own)) {
        } else if (kind == sprite_c.handle) {
            const Value sprite = sprite_of ? call(sprite_of, self) : Value{};
            if (is_object(sprite)) try_bounds(call(sprite_bounds, sprite.object), own);
        } else if (is_object(filter_t) && get_component && filter_mesh && is_object(object)) {
            const Value filter = call(get_component, object.object, {filter_t});
            if (is_object(filter)) try_mesh(call(filter_mesh, filter.object));
        }
    }

    // The bounds of all parts, in `space`: along the axes of the target if the bounds of every part are known
    // along its own, else along those of the world.
    Box measure(Space& space) {
        const bool fresh = now() >= parts_due;
        if (fresh) {
            parts_due = now() + 500;
            parts.clear();
            parts_kind = FrameState::Position;
            if (!collect_parts(renderer_t, renderer_bounds, FrameState::Renderers) && !collect_parts(collider_t, collider_bounds, FrameState::Colliders) &&
                !collect_parts(collider2d_t, collider2d_bounds, FrameState::Colliders)) parts_kind = FrameState::Position;
            turned = matrix_of && parts.size() <= kMostTurned;
            for (Part& part : parts) {
                if (!turned) break;
                find_own_bounds(part);
                Vec middle, extent;
                turned = is_object(part.transform) || !world_bounds(part, middle, extent);  // what is empty does not count
            }
        }
        // A single part gives the direction itself. It fits best, and a skinned mesh turns with a bone, not with its object.
        const auto own = space_of(turned && parts.size() == 1 && is_object(parts.front().transform) ? parts.front().transform : target_transform);
        space = own ? own->straight() : Space{vec(ptr(call(position, target_transform.object)))};
        if (!turned) space = Space{space.origin};
        if (parts.size() > kMostTracked && !fresh) return parts_box;
        Box box;
        for (const Part& part : parts) {
            Space around;
            Vec middle = part.middle, extent = part.extent;
            if (turned) {
                const auto its = is_object(part.transform) ? space_of(part.transform) : std::nullopt;
                if (!its) continue;
                around = *its;
            } else if (!world_bounds(part, middle, extent)) {
                continue;
            }
            for (int i = 0; i < 8; ++i)
                box.add(space.in(around.out(middle + Vec{i & 1 ? extent.x : -extent.x, i & 2 ? extent.y : -extent.y, i & 4 ? extent.z : -extent.z})));
        }
        return parts_box = box;
    }

    // The corners of a UI element. False if it is not one.
    bool ui_corners(Corners& c, Value& canvas) {
        if (target_transform.cls != rect_c.handle || !rect_c.handle || !corners || !is_object(canvas_t)) return false;
        canvas = call(in_parent, target.object, in_parent && in_parent.info.params.size() == 2 ? std::vector<Value>{canvas_t, Value::of(true)} : std::vector<Value>{canvas_t});
        if (!is_object(canvas)) return false;
        std::string error;
        call(corners, target_transform.object, {corner_array}, &error);
        if (!error.empty()) return false;
        constexpr int order[] = {0, 2, 3, 1};  // bottom left, top left, top right, bottom right
        for (std::size_t i = 0; i < 4; ++i) {
            const Value corner = rt.get_element(corner_array.object, i).value;
            c[order[i]] = c[order[i] | 4] = vec(&corner);
        }
        return true;
    }

    void draw() {
        const hook::Hub::Quiet guard;
        if (!is_object(target)) return;
        std::string error;
        call(object_name, target.object, {}, &error);
        if (!error.empty()) {
            target = {};
            hide_overlay();
            return report({});  // destroyed
        }
        if (!built) build();
        if (!build_error.empty()) return report(failure(build_error));

        Corners c;
        Value canvas, camera;
        const bool ui = ui_corners(c, canvas);
        bool on_canvas = false;  // drawn in front of a camera, where distances mean nothing
        if (ui) {
            camera = call(world_camera, canvas.object);
            const std::int64_t mode = call(render_mode, canvas.object).integer;
            if (mode == 0 || (mode == 1 && !is_object(camera))) {
                FrameState s{FrameState::Ui};
                s.error = draw_on_screen(edges(c));
                return report(std::move(s));
            }
            on_canvas = mode == 1;
        }
        const Value drawn_by = camera;
        if (!is_object(camera)) camera = call(main_camera, nullptr);
        if (!is_object(camera)) {
            std::vector<Value> cameras;
            rt.objects(camera_c, cameras);
            if (cameras.empty()) return report(failure(tr("There is no camera", "没有相机")));
            camera = cameras.front();
        }
        const Value eye_transform = call(object_transform, call(component_object, camera.object).object);
        const Vec eye = vec(ptr(call(position, eye_transform.object)));
        const bool flat = orthographic && call(orthographic, camera.object).truth;
        const float angle = fov ? static_cast<float>(call(fov, camera.object).real) : 60.0f;
        const float scale = flat ? static_cast<float>(call(ortho_size, camera.object).real) * 2 : std::tan(angle * 0.00872665f) * 2;
        const Value used = call(pipeline, nullptr);
        std::optional<Look> look;
        if (is_object(used) && by_depth && !on_canvas && !picture_failed) look = look_of(used, camera);
        const float thickness = look ? kThickness / look->height : kThickness;  // the picture may be less tall than the screen
        const auto half = [&](const Vec& p) { return thickness * scale * (flat ? 1 : (p - eye).length()); };

        FrameState s{FrameState::Ui};
        Value drawn_on = target;  // the object whose layer to use
        if (!ui) {
            Space space;
            const Box box = measure(space);
            s.turned = turned;
            s.kind = box.empty() ? FrameState::Position : parts_kind;
            s.parts = parts.size();
            const Vec from = space.in(eye);
            const Vec nearest{std::clamp(from.x, box.low.x, std::max(box.low.x, box.high.x)), std::clamp(from.y, box.low.y, std::max(box.low.y, box.high.y)), std::clamp(from.z, box.low.z, std::max(box.low.z, box.high.z))};
            s.close = !flat && !box.empty() && (nearest - from).length() < (box.high - box.low).length() * 0.17f;
            if (!parts.empty()) drawn_on = call(component_object, parts.front().object.object);
            Vec low = box.low, high = box.high;
            if (box.empty()) {  // nothing to measure: a small box of constant size on the screen
                const float r = half(space.origin) * 4;
                low = {-r, -r, -r};
                high = {r, r, r};
            }
            for (int i = 0; i < 8; ++i) c[i] = space.out({i & 1 ? high.x : low.x, i & 2 ? high.y : low.y, i & 4 ? high.z : low.z});
        }
        const Vec ahead = flat && forward ? vec(ptr(call(forward, eye_transform.object))) : Vec{};
        const bool parallel = flat && ahead.length() > 0;
        Lines lines = edges(c);
        // A pipeline made for one game may only draw that game's own shaders. Screens are drawn in any case.
        if (to_screen && is_object(used) && !look) {
            s.error = draw_on_screen(project(lines, camera));
            return report(std::move(s));
        }
        if (!look) hide_overlay();
        const auto side = [&](const Vec& p) { return parallel ? ahead : p - eye; };
        // On the layer of what is shown, so that the cameras that show the object show the frame.
        Value matrix;
        matrix.kind = Value::Kind::Struct;
        for (int i = 0; i < 16; ++i) matrix.fields.emplace_back("", real(i % 5 == 0 ? 1.0f : 0.0f));
        const Value on_layer = call(layer, drawn_on.object);
        const auto show = [&](Strips& strips, const Lines& what, const Value& material) {
            if (!error.empty()) return;
            outline(strips.points, what, side, half);
            upload(strips, error);
            if (look) call(cmd_draw, commands.object, {strips.mesh, matrix, material, integer(0), integer(0)}, &error);
            else call(draw_mesh, nullptr, {strips.mesh, matrix, material, on_layer, drawn_by, integer(0), Value{}, integer(0), Value::of(false), Value{}, integer(0), Value{}}, &error);
        };
        if (!by_depth || on_canvas) {
            show(solid, lines, on_top);
        } else {
            // A little closer, or edges that lie on a surface would flicker.
            for (auto& [a, b] : lines)
                for (Vec* p : {&a, &b}) *p = parallel ? *p - ahead * (scale * 0.003f) : *p + (eye - *p) * 0.003f;
            const auto both = [&] {
                show(solid, lines, in_front);
                show(dashed, dashes(lines, side, half), behind);
            };
            if (look) {
                find_hiders(culling_mask ? call(culling_mask, camera.object).integer : -1);
                Box around;
                for (const Vec& p : c) around.add(p);
                error = draw_picture(*look, [&](std::string& e) {
                    s.hiders = draw_hiders(eye, parallel ? ahead : Vec{}, (around.low + around.high) * 0.5f, (around.high - around.low).length() * 0.5f, e);
                    if (e.empty()) both();
                    if (e.empty()) e = error;
                });
            } else {
                both();
            }
            if (look && !error.empty()) {  // from the next frame on without it
                picture_failed = true;
                discard_overlay();
            }
            s.dashed = error.empty();
        }
        s.error = error;
        report(std::move(s));
    }

    // For taking a member of a temporary.
    Value held;
    const Value* ptr(Value v) {
        held = std::move(v);
        return &held;
    }

    // Turns lines in the world into ones on the screen, without what is behind the camera.
    Lines project(const Lines& lines, const Value& camera) {
        constexpr float kNear = 0.05f;
        const auto seen_at = [&](const Vec& p) {
            std::vector<Value> args{value(p)};
            if (to_screen.info.params.size() == 2) args.push_back(integer(2));  // Camera.MonoOrStereoscopicEye.Mono
            return vec(ptr(call(to_screen, camera.object, args)));  // z is the distance
        };
        Lines out;
        for (const auto& [a, b] : lines) {
            Vec from = seen_at(a), to = seen_at(b);
            if (from.z < kNear && to.z < kNear) continue;
            if (from.z < kNear) from = seen_at(a + (b - a) * ((kNear * 1.01f - from.z) / (to.z - from.z)));
            else if (to.z < kNear) to = seen_at(b + (a - b) * ((kNear * 1.01f - to.z) / (from.z - to.z)));
            from.z = to.z = 0;
            out.emplace_back(from, to);
        }
        return out;
    }

    bool overlay_shown = false, picture_failed = false;
    std::string overlay_error;
    // Lines are in pixels. Returns an error, or an empty string.
    std::string draw_on_screen(Lines lines) {
        std::string error;
        if (is_object(picture)) discard_overlay();  // it was showing that
        if (is_object(overlay)) {
            call(object_name, overlay.object, {}, &error);  // destroyed by the game?
            if (!error.empty()) {
                overlay = {};
                discard_overlay();
                error.clear();
            }
        }
        if (!is_object(overlay) && overlay_error.empty()) {
            discard_overlay();
            build_overlay(overlay_error);
            if (!overlay_error.empty()) discard_overlay();
        }
        if (!overlay_error.empty()) return overlay_error;
        const Vec origin = vec(ptr(call(position, overlay_transform.object)));
        for (auto& [a, b] : lines) a = a - origin, b = b - origin;
        // Straight ahead is along z; pixels, thicker on larger screens.
        const float half = std::max(1.0f, std::abs(origin.y) * 2 * kThickness);
        outline(screen.points, lines, [](const Vec&) { return Vec{0, 0, 1}; }, [&](const Vec&) { return half; });
        upload(screen, error);
        call(set_mesh, overlay_renderer.object, {screen.mesh}, &error);
        overlay_shown = true;
        return error;
    }
    void hide_overlay() {
        if (!overlay_shown) return;
        overlay_shown = false;
        discard_overlay();
    }

    bool frame(const ObjectPtr& object) {
        const hook::Hub::Quiet guard;
        prepare();
        Value next;
        if (object) {
            next = game_object(object);
            if (!is_object(next)) return false;
        }
        target = next;
        target_transform = is_object(target) ? call(object_transform, target.object) : Value{};
        parts_due = 0;
        parts.clear();
        report({});
        if (!is_object(target)) {
            hide_overlay();
            forget_hiders();
            if (observer) rt.unobserve(observer.get());
            observer.reset();
            return true;
        }
        if (observer) return true;
        // Runs once per frame, before the cameras do; the engine calls it itself, so no game is built without it.
        observer = std::make_shared<Observer>();
        observer->owner = weak_from_this();
        const ClassInfo context = rt.find_class("UnityEngine.UnitySynchronizationContext");
        const Method tick = method(context, "ExecuteTasks", {{}});
        std::string error = tick ? rt.observe(context, tick.info, observer) : tr("The game has no function to draw from", "游戏里没有可用的每帧函数");
        if (!error.empty()) {
            observer.reset();
            report(failure(error));
        }
        return true;
    }

    void close() {
        const hook::Hub::Quiet guard;
        frame(nullptr);
        discard_overlay();
        for (Value* v : {&solid.mesh, &dashed.mesh, &on_top, &in_front, &behind}) discard(*v);
        solid = dashed = {};
        built = picture_failed = false;
        known_fields.clear();
        corner_array = {};
        roots.clear();
        found.clear();
        stack.clear();
        all = held = {};
        walking = false;
        rt.collect();
    }
};

Scene::Scene(IRuntime& rt) : impl_(std::make_shared<Impl>(rt)) {}
Scene::~Scene() = default;
SceneTree Scene::walk(const SceneRequest& request) {
    if (!impl_->rt.features().actors) return impl_->walk(request);
    const hook::Hub::Quiet guard;
    return impl_->actors.walk(request);
}
bool Scene::frame(const ObjectPtr& object) {
    if (!impl_->rt.features().actors) return impl_->rt.features().frame && impl_->frame(object);
    const hook::Hub::Quiet guard;
    return impl_->actor_frame.aim(object);
}
FrameView Scene::frame_lines() {
    const hook::Hub::Quiet guard;
    FrameView view = impl_->rt.features().actors ? impl_->actor_frame.look() : FrameView{};
    impl_->report(view.state);
    return view;
}
DrawnView Scene::drawn_lines() {
    const hook::Hub::Quiet guard;
    DrawnView view;
    const double from = now();
    const auto all = drawings::all();
    if (impl_->rt.features().actors) impl_->actor_frame.draw(all, view);
    else impl_->draw_lines(all, view);
    view.milliseconds = now() - from;
    return view;
}
std::string Scene::place_sounds() {
    const hook::Hub::Quiet guard;
    std::string error;
    const auto all = sounds::placed();
    if (all.empty()) return error;
    if (impl_->rt.features().actors) impl_->actor_frame.place(all, error);
    else impl_->place_sounds(all, error);
    return error;
}
void Scene::close() {
    if (impl_->rt.features().actors) impl_->actor_frame.aim(nullptr);
    else impl_->close();
}
FrameState Scene::frame_state() const {
    std::lock_guard lock(impl_->state_mutex);
    return impl_->state;
}
std::vector<ObjectPtr> Scene::path_to(const ObjectPtr& object) {
    const hook::Hub::Quiet guard;
    Impl& s = *impl_;
    if (s.rt.features().actors) return s.actors.path_to(object);
    std::vector<ObjectPtr> out;
    Value at = s.game_object(object);
    while (is_object(at) && out.size() < 1000) {
        out.push_back(at.object);
        const Value parent = s.call(s.get_parent, s.call(s.object_transform, at.object).object);
        at = is_object(parent) ? s.call(s.transform_object, parent.object) : Value{};
    }
    std::reverse(out.begin(), out.end());
    return out;
}

}  // namespace lens
