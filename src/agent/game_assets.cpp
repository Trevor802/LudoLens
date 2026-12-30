#include "agent/game_assets.h"

#include <windows.h>

#include <objbase.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <initializer_list>
#include <map>
#include <set>
#include <system_error>
#include <tuple>
#include <unordered_set>

#include "agent/assets.h"
#include "agent/style.h"
#include "common/language.h"

namespace lens {
namespace {

constexpr double kStep = 2;                  // milliseconds of work per frame
constexpr std::size_t kMostText = 4000;      // bytes of a text asset
constexpr std::int64_t kNotForSaving = 52;   // HideFlags.DontSave: what the engine and tools make for themselves

double now() {
    LARGE_INTEGER t, hz;
    QueryPerformanceCounter(&t);
    QueryPerformanceFrequency(&hz);
    return 1000.0 * static_cast<double>(t.QuadPart) / static_cast<double>(hz.QuadPart);
}

bool is_object(const Value& v) { return v.kind == Value::Kind::Object; }
Value whole(std::int64_t v) { return Value::of(v); }
Value real(double v) { return Value::of(v, true); }
Value structure(std::initializer_list<Value> members) {
    Value v;
    v.kind = Value::Kind::Struct;
    for (const auto& m : members) v.fields.emplace_back("", m);
    return v;
}
Value named(std::initializer_list<std::pair<std::string, Value>> members) {
    Value v;
    v.kind = Value::Kind::Struct;
    v.fields = members;
    return v;
}
double number(const Value& v) {
    switch (v.kind) {
        case Value::Kind::Int: return static_cast<double>(v.integer);
        case Value::Kind::Uint: return static_cast<double>(v.natural);
        case Value::Kind::Real: return v.real;
        default: return 0;
    }
}
const Value* member(const Value& v, const char* name) {
    if (v.kind == Value::Kind::Struct)
        for (const auto& [n, value] : v.fields)
            if (n == name) return &value;
    return nullptr;
}
std::string lower(std::string text) {
    for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}
std::string first_line(const std::string& text) { return text.substr(0, text.find_first_of("\r\n")); }

// How likely a texture of a material is the one with its colours, by the name of the parameter or of the texture.
double likely_colours(const std::string& name) {
    const std::string n = lower(name);
    const auto has = [&](std::initializer_list<const char*> words) { return std::any_of(words.begin(), words.end(), [&](const char* w) { return n.find(w) != n.npos; }); };
    if (has({"normal", "bump", "rough", "metal", "spec", "smooth", "gloss", "mask", "noise", "emissi", "occlusion", "ambient", "displace", "height", "parallax", "detail", "ramp", "lightmap"}) || n == "ao" || n.ends_with("_ao")) return 0.5;
    return has({"base", "albedo", "diffuse", "colo", "main"}) ? 3 : 1;
}

// The size of a picture that fits into a square.
std::pair<unsigned, unsigned> fitting(double width, double height, unsigned most, bool square) {
    if (square) return {most, most};
    const double scale = std::min(1.0, most / std::max({width, height, 1.0}));
    return {static_cast<unsigned>(std::max(1.0, std::round(width * scale))), static_cast<unsigned>(std::max(1.0, std::round(height * scale)))};
}

}  // namespace

struct GameAssets::Impl {
    explicit Impl(IRuntime& runtime) : rt(runtime) {}
    virtual ~Impl() = default;
    IRuntime& rt;

    virtual const std::vector<AssetKind>& kinds() const = 0;
    virtual AssetPart list(std::size_t kind, bool restart) = 0;
    virtual AssetPicture picture(const ObjectPtr& object, unsigned most, bool square) = 0;
    virtual bool full_detail(const ObjectPtr&, bool) { return false; }
    virtual AssetDetails details(const ObjectPtr& object) = 0;
    virtual GameAsset load(const std::string&, std::string& error) {
        error = tr("Only Unreal games can do this", "只有虚幻引擎的游戏可以");
        return {};
    }

    // ---- calling the engine ----
    // The first of the given overloads that this game still has. Unused methods are stripped when a game is built.
    MethodInfo method(const ClassInfo& cls, const char* name, std::initializer_list<std::vector<std::string>> overloads) {
        if (!cls.handle) return {};
        const auto listed = rt.methods(cls);
        for (const auto& types : overloads)
            for (const auto& m : listed)
                if (m.has_code && m.name == name && std::equal(types.begin(), types.end(), m.params.begin(), m.params.end(), [](const std::string& t, const ParamInfo& p) { return t == p.type; })) return m;
        return {};
    }
    CallResult call(const MethodInfo& m, const ObjectPtr& self, const std::vector<Value>& args, std::string& error) {
        CallResult r = m.handle ? rt.call(self, m, args) : CallResult{tr("The game was built without a function that this needs", "游戏裁剪掉了这里要用的函数"), {}, {}};
        if (!r.error.empty()) {
            if (error.empty()) error = (m.handle ? m.name + ": " : "") + first_line(r.error);
            r.value = {};
            r.outs.clear();
        }
        return r;
    }
    Value get(const MethodInfo& m, const ObjectPtr& self, std::string& error) { return call(m, self, {}, error).value; }

    // Whether an object is of a class or one derived from it, by the name of that class.
    bool is_a(const ObjectPtr& object, std::initializer_list<const char*> names) {
        const auto parent = rt.parent_of();
        Handle c = rt.class_of(object);
        for (int depth = 0; c && depth < 64; ++depth, c = parent(c)) {
            const std::string name = rt.class_info(c).full_name();
            for (const char* n : names)
                if (name == n) return true;
        }
        return false;
    }
    std::string type_name(Handle cls) {
        const auto [it, fresh] = types_.try_emplace(cls);
        if (fresh) it->second = rt.class_info(cls).name;
        return it->second;
    }
    std::string class_name(Handle cls) {
        const auto [it, fresh] = classes_.try_emplace(cls);
        if (fresh) it->second = rt.script_name(rt.class_info(cls));
        return it->second;
    }
    std::map<Handle, std::string> types_, classes_;
};

// ---- Unity ----

struct GameAssets::Unity final : Impl {
    using Impl::Impl;

    const std::vector<AssetKind>& kinds() const override {
        static const std::vector<AssetKind> kinds{
            {"Textures", "贴图", {"UnityEngine.Texture"}, true},
            {"Sprites", "精灵图", {"UnityEngine.Sprite"}, true},
            {"Materials", "材质", {"UnityEngine.Material"}, true},
            {"Models", "模型", {"UnityEngine.Mesh"}},
            {"Prefabs", "预制体", {"UnityEngine.GameObject"}},
            {"Sounds", "声音", {"UnityEngine.AudioClip"}},
            {"Animations", "动画", {"UnityEngine.AnimationClip", "UnityEngine.RuntimeAnimatorController"}},
            {"Shaders", "着色器", {"UnityEngine.Shader"}},
            {"Fonts", "字体", {"UnityEngine.Font"}},
            {"Texts", "文本", {"UnityEngine.TextAsset"}},
            {"Data", "数据", {"UnityEngine.ScriptableObject"}},
        };
        return kinds;
    }

    bool ready = false;
    ClassInfo texture2d_c;
    MethodInfo find_loaded, object_name, hide_flags, destroy;
    MethodInfo object_scene, object_transform, get_parent;
    MethodInfo width_of, height_of, borrow, give_back, get_active, set_active, blit, blit_part, make_texture, read_pixels, pixels32, raw_pixels;
    MethodInfo sprite_texture, sprite_rect;
    MethodInfo texture_names, has_property, get_texture, text_of;

    void prepare() {
        if (ready) return;
        ready = true;
        const auto cls = [&](const char* name) { return rt.find_class(std::string("UnityEngine.") + name); };
        const std::string i = "System.Int32", b = "System.Boolean", s = "System.String", t = "UnityEngine.Texture", r = "UnityEngine.RenderTexture", v = "UnityEngine.Vector2", o = "UnityEngine.Object";
        const std::string format = "UnityEngine.RenderTextureFormat", colours = "UnityEngine.RenderTextureReadWrite", rect = "UnityEngine.Rect";
        const ClassInfo object = cls("Object"), game_object = cls("GameObject"), texture = cls("Texture"), render = cls("RenderTexture"), graphics = cls("Graphics"), sprite = cls("Sprite"), material = cls("Material");
        texture2d_c = cls("Texture2D");
        find_loaded = method(cls("Resources"), "FindObjectsOfTypeAll", {{"System.Type"}});
        object_name = method(object, "get_name", {{}});
        hide_flags = method(object, "get_hideFlags", {{}});
        destroy = method(object, "Destroy", {{o}});
        if (!destroy.handle) destroy = method(object, "DestroyImmediate", {{o}});
        object_scene = method(game_object, "get_scene", {{}});
        object_transform = method(game_object, "get_transform", {{}});
        get_parent = method(cls("Transform"), "get_parent", {{}});
        if (!get_parent.handle) get_parent = method(cls("Transform"), "GetParent", {{}});
        width_of = method(texture, "get_width", {{}});
        height_of = method(texture, "get_height", {{}});
        borrow = method(render, "GetTemporary", {{i, i, i}, {i, i}, {i, i, i, format}, {i, i, i, format, colours}});
        give_back = method(render, "ReleaseTemporary", {{r}});
        get_active = method(render, "get_active", {{}});
        set_active = method(render, "set_active", {{r}});
        blit = method(graphics, "Blit", {{t, r}});
        blit_part = method(graphics, "Blit", {{t, r, v, v}});
        make_texture = method(texture2d_c, ".ctor", {{i, i}, {i, i, "UnityEngine.TextureFormat", b}});
        read_pixels = method(texture2d_c, "ReadPixels", {{rect, i, i}, {rect, i, i, b}});
        pixels32 = method(texture2d_c, "GetPixels32", {{}, {i}});
        raw_pixels = method(texture2d_c, "GetRawTextureData", {{}});
        sprite_texture = method(sprite, "get_texture", {{}});
        sprite_rect = method(sprite, "get_textureRect", {{}});
        texture_names = method(material, "GetTexturePropertyNames", {{}});
        has_property = method(material, "HasProperty", {{s}});
        get_texture = method(material, "GetTexture", {{s}});
        text_of = method(cls("TextAsset"), "get_text", {{}});
    }

    // ---- the list ----
    std::vector<const char*> waiting;  // classes that are still to be looked for
    Value all;                         // Object[]
    std::size_t at = 0, count = 0;
    bool prefabs = false, texts = false;

    AssetPart list(std::size_t kind, bool restart) override {
        prepare();
        AssetPart out;
        const double begin = now();
        if (restart) {
            waiting = kinds()[kind].classes;
            all = {};
            at = count = 0;
            prefabs = waiting.front() == std::string_view("UnityEngine.GameObject");
            texts = waiting.front() == std::string_view("UnityEngine.TextAsset");
            if (prefabs && (!object_scene.handle || !object_transform.handle || !get_parent.handle)) {
                waiting.clear();
                out.error = tr("Prefabs cannot be told from the objects in the scene: the game was built without GameObject.scene", "分不清预制体和场景里的物体：游戏裁剪掉了 GameObject.scene");
                return out;
            }
        }
        while (now() - begin < kStep) {
            if (at < count) {
                for (int n = 0; n < 16 && at < count; ++n) add(rt.get_element(all.object, at++).value, out);
                continue;
            }
            all = {};
            if (waiting.empty()) return out;
            const ClassInfo cls = rt.find_class(waiting.front());
            waiting.erase(waiting.begin());
            at = count = 0;
            if (!cls.handle) continue;  // the game has none of these
            all = call(find_loaded, nullptr, {rt.type_object(cls).value}, out.error).value;
            if (is_object(all)) count = rt.array_length(all.object);
        }
        out.done = false;
        return out;
    }

    void add(const Value& v, AssetPart& out) {
        if (!is_object(v)) return;
        std::string error;
        if (hide_flags.handle && (static_cast<std::int64_t>(number(get(hide_flags, v.object, error))) & kNotForSaving) == kNotForSaving) return;
        if (prefabs) {
            // This finds what is in the scenes, too. Prefabs are in none. Only the outermost object of each counts.
            const Value scene = get(object_scene, v.object, error);
            if (!error.empty() || scene.fields.empty()) return;
            const Value* handle = &scene.fields.front().second;
            while (handle->kind == Value::Kind::Struct && !handle->fields.empty()) handle = &handle->fields.front().second;
            if (number(*handle) != 0) return;
            const Value transform = get(object_transform, v.object, error);
            if (!is_object(transform) || is_object(get(get_parent, transform.object, error))) return;
        }
        // The engine keeps an empty one for each class of the game's scripts, often thousands.
        if (texts && text_of.handle && get(text_of, v.object, error).text.empty()) return;
        std::string name = get(object_name, v.object, error).text;
        if (!error.empty()) return;  // destroyed in the meantime
        out.assets.push_back({v.object, std::move(name), type_name(v.cls), {}, class_name(v.cls)});
    }

    // ---- pictures ----
    AssetPicture picture(const ObjectPtr& object, unsigned most, bool square) override {
        prepare();
        AssetPicture out;
        if (is_a(object, {"UnityEngine.Sprite"})) {
            const Value texture = get(sprite_texture, object, out.error);
            if (!is_object(texture)) return out;
            std::string packed;  // for some there is no rectangle; then the whole texture has to do
            const Value rect = get(sprite_rect, object, packed);
            if (packed.empty() && rect.fields.size() >= 4 && blit_part.handle) copy(texture, &rect, most, square, out);
            else copy(texture, nullptr, most, square, out);
            return out;
        }
        if (is_a(object, {"UnityEngine.Material"})) {
            const Value texture = colours_of(object, out);
            if (is_object(texture)) copy(texture, nullptr, most, square, out);
            else if (out.error.empty()) out.error = tr("This material has no texture", "这个材质没有贴图");
            return out;
        }
        Value self;
        self.kind = Value::Kind::Object;
        self.object = object;
        self.cls = rt.class_of(object);
        copy(self, nullptr, most, square, out);
        return out;
    }

    Value colours_of(const ObjectPtr& material, AssetPicture& out) {
        std::vector<std::string> names{"_BaseMap", "_BaseColorMap", "_MainTex", "_BaseTex", "_Albedo", "_AlbedoMap", "_Diffuse", "_DiffuseMap"};
        std::string ignored;  // not every game can list them
        if (const Value listed = get(texture_names, material, ignored); is_object(listed))
            for (std::size_t n = 0; n < rt.array_length(listed.object); ++n) names.push_back(rt.get_element(listed.object, n).value.text);
        Value best;
        double most = 0;
        std::set<std::string> seen;
        for (const auto& name : names) {
            if (name.empty() || !seen.insert(name).second || likely_colours(name) <= most) continue;
            // Asking for one that is not there writes an error to the game's log.
            if (!call(has_property, material, {Value::of(name)}, out.error).value.truth) continue;
            Value texture = call(get_texture, material, {Value::of(name)}, out.error).value;
            if (!is_object(texture) || !is_flat(texture.object)) continue;
            most = likely_colours(name);
            best = std::move(texture);
            out.from = name;
        }
        if (is_object(best)) {
            out.error.clear();
            out.from += "  " + get(object_name, best.object, ignored).text;
        }
        return best;
    }

    bool is_flat(const ObjectPtr& texture) { return is_a(texture, {"UnityEngine.Texture2D", "UnityEngine.RenderTexture"}); }

    // Most textures are only in the memory of the graphics card, so it draws them into one that can be read.
    void copy(const Value& texture, const Value* rect, unsigned most, bool square, AssetPicture& out) {
        std::string& error = out.error;
        if (!is_flat(texture.object)) {
            error = tr("Only flat textures have a picture", "只有平面贴图能预览");
            return;
        }
        const double tw = number(get(width_of, texture.object, error)), th = number(get(height_of, texture.object, error));
        double x = 0, y = 0, w = tw, h = th;
        if (rect) x = number(rect->fields[0].second), y = number(rect->fields[1].second), w = number(rect->fields[2].second), h = number(rect->fields[3].second);
        if (!error.empty()) return;
        if (tw < 1 || th < 1 || w <= 0 || h <= 0) {
            error = tr("This texture is empty", "这张贴图是空的");
            return;
        }
        // Whatever is missing, nothing must have been changed by then.
        std::string missing;
        const auto need = [&](bool there, const char* name) { if (!there) missing += (missing.empty() ? "" : ", ") + std::string(name); };
        need(blit.handle || blit_part.handle, "Graphics.Blit");
        need(borrow.handle, "RenderTexture.GetTemporary");
        need(give_back.handle, "RenderTexture.ReleaseTemporary");
        need(get_active.handle && set_active.handle, "RenderTexture.active");
        need(make_texture.handle, "new Texture2D");
        need(read_pixels.handle, "Texture2D.ReadPixels");
        need(pixels32.handle || raw_pixels.handle, "Texture2D.GetPixels32");
        need(destroy.handle, "Object.Destroy");
        if (!missing.empty()) {
            error = tr("No picture: the game was built without ", "无法预览，游戏裁剪掉了：") + missing;
            return;
        }
        const auto [width, height] = fitting(w, h, most, square);
        const Value wide = whole(width), high = whole(height), none = whole(0);
        const CallResult made = rt.allocate(texture2d_c);
        if (!made.error.empty()) {
            error = first_line(made.error);
            return;
        }
        // TextureFormat.RGBA32 is what the shorter one takes as well.
        call(make_texture, made.value.object, make_texture.params.size() == 2 ? std::vector<Value>{wide, high} : std::vector<Value>{wide, high, whole(4), Value::of(false)}, error);
        if (!error.empty()) return;
        std::vector<Value> size{wide, high, none, whole(7), none};  // RenderTextureFormat.Default, RenderTextureReadWrite.Default
        size.resize(borrow.params.size());
        std::string ignored;
        const Value before = get(get_active, nullptr, ignored);
        const Value target = call(borrow, nullptr, size, error).value;
        if (is_object(target)) {
            if (rect || !blit.handle) call(blit_part, nullptr, {texture, target, structure({real(w / tw), real(h / th)}), structure({real(x / tw), real(y / th)})}, error);
            else call(blit, nullptr, {texture, target}, error);
            call(set_active, nullptr, {target}, error);
            std::vector<Value> from{structure({real(0), real(0), real(width), real(height)}), none, none, Value::of(false)};
            from.resize(read_pixels.params.size());
            if (error.empty()) call(read_pixels, made.value.object, from, error);
            call(set_active, nullptr, {before}, ignored);
            call(give_back, nullptr, {target}, ignored);
        }
        if (error.empty()) {
            const Value pixels = pixels32.handle ? call(pixels32, made.value.object, std::vector<Value>(pixels32.params.size(), none), error).value : get(raw_pixels, made.value.object, error);
            std::string bytes;
            const std::size_t line = std::size_t{4} * width;
            if (is_object(pixels)) error = rt.read_array(pixels.object, bytes);
            if (error.empty() && bytes.size() >= line * height) {
                out.pixels.resize(line * height);
                for (unsigned row = 0; row < height; ++row) std::memcpy(out.pixels.data() + line * row, bytes.data() + line * (height - 1 - row), line);  // Unity begins at the bottom
                out.width = width, out.height = height;
                out.shape = static_cast<float>(w / h);
            } else if (error.empty()) error = tr("The engine gave no pixels", "引擎没有给出像素");
        }
        call(destroy, nullptr, {made.value}, ignored);
    }

    // ---- details ----
    AssetDetails details(const ObjectPtr& object) override {
        prepare();
        struct Fact { const char *cls, *getter, *english, *chinese; };
        static constexpr Fact kFacts[] = {
            {"Texture", "get_width", "Width", "宽"}, {"Texture", "get_height", "Height", "高"}, {"Texture2D", "get_format", "Format", "格式"}, {"RenderTexture", "get_format", "Format", "格式"},
            {"Texture", "get_mipmapCount", "Mip levels", "Mip 层数"}, {"Texture", "get_isReadable", "Readable by scripts", "脚本可读"},
            {"Sprite", "get_texture", "Texture", "贴图"}, {"Sprite", "get_rect", "Part of it", "所在区域"}, {"Sprite", "get_pixelsPerUnit", "Pixels per unit", "每单位像素"},
            {"Material", "get_shader", "Shader", "着色器"}, {"Material", "get_renderQueue", "Render queue", "渲染队列"},
            {"Mesh", "get_vertexCount", "Vertices", "顶点"}, {"Mesh", "get_subMeshCount", "Parts", "子网格"}, {"Mesh", "get_bounds", "Bounds", "范围"}, {"Mesh", "get_isReadable", "Readable by scripts", "脚本可读"},
            {"AudioClip", "get_length", "Seconds", "时长（秒）"}, {"AudioClip", "get_channels", "Channels", "声道"}, {"AudioClip", "get_frequency", "Samples per second", "采样率"},
            {"AnimationClip", "get_length", "Seconds", "时长（秒）"}, {"AnimationClip", "get_frameRate", "Frames per second", "帧率"}, {"Motion", "get_isLooping", "Loops", "循环"},
            {"GameObject", "get_layer", "Layer", "层"}, {"GameObject", "get_tag", "Tag", "标签"},
        };
        AssetDetails out;
        out.alive = rt.life_of(object) == Life::Unity;
        if (!out.alive) return out;
        const auto parent = rt.parent_of();
        Handle c = rt.class_of(object);
        for (int depth = 0; c && depth < 64; ++depth, c = parent(c)) {
            const ClassInfo cls = rt.class_info(c);
            if (cls.name_space != "UnityEngine") continue;
            std::vector<MethodInfo> listed;
            for (const Fact& f : kFacts) {
                if (cls.name != f.cls) continue;
                if (listed.empty()) listed = rt.methods(cls);
                for (const auto& m : listed)
                    if (m.has_code && m.name == f.getter && m.params.empty())
                        if (const InvokeResult r = rt.invoke(object, m, {}); r.ok) out.facts.emplace_back(tr(f.english, f.chinese), first_line(r.text));
            }
            if (cls.name == "TextAsset") {
                std::string ignored;
                out.text = get(text_of, object, ignored).text;
                shorten(out.text);
            }
        }
        return out;
    }

    static void shorten(std::string& text) {
        if (text.size() <= kMostText) return;
        std::size_t end = kMostText;
        while (end && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) --end;  // not in the middle of a character
        text.resize(end);
        text += "…";
    }
};

// ---- Unreal ----

struct GameAssets::Unreal final : Impl {
    using Impl::Impl;

    // The registry wants the module and the name of a class; see split().
    const std::vector<AssetKind>& kinds() const override {
        static const std::vector<AssetKind> kinds{
            {"Textures", "贴图", {"Engine.Texture"}, true},
            {"Materials", "材质", {"Engine.MaterialInterface"}, true},
            {"Models", "模型", {"Engine.StaticMesh"}},
            {"Characters", "骨骼模型", {"Engine.SkeletalMesh"}},
            {"Animations", "动画", {"Engine.AnimationAsset"}},
            {"Sounds", "声音", {"Engine.SoundBase"}},
            {"Effects", "特效", {"Engine.ParticleSystem", "Niagara.NiagaraSystem"}},
            {"Fonts", "字体", {"Engine.Font"}},
            {"Data", "数据", {"Engine.DataTable", "Engine.DataAsset", "Engine.CurveBase"}},
        };
        return kinds;
    }

    // ---- the list ----
    std::vector<std::string> waiting;  // classes
    enum class Stage { Loaded, Files } stage = Stage::Loaded;
    std::size_t at = 0;
    ClassInfo cls;
    std::unordered_set<std::string> seen;  // paths, for which the engine ignores the case

    AssetPart list(std::size_t kind, bool restart) override {
        AssetPart out;
        const double begin = now();
        if (restart) {
            waiting.assign(kinds()[kind].classes.begin(), kinds()[kind].classes.end());
            stage = Stage::Loaded;
            at = 0;
            cls = rt.find_class(waiting.front());
            seen.clear();
        }
        while (now() - begin < kStep) {
            if (waiting.empty()) return out;
            if (stage == Stage::Loaded) {
                std::vector<LoadedAsset> found;
                const bool more = cls.handle && rt.loaded_assets(cls.handle, at, 1000, found);
                for (auto& f : found) {
                    std::string type = type_name(f.cls);
                    if (type.starts_with("LightMap") || type.starts_with("ShadowMap")) continue;  // hundreds of them, made for each level
                    if (seen.insert(lower(f.path)).second) out.assets.push_back({std::move(f.object), name_in(f.path), std::move(type), std::move(f.path), {}});
                }
                if (!more) stage = Stage::Files, at = 0;
                continue;
            }
            const std::size_t dot = waiting.front().find('.');
            std::vector<std::string> paths;
            const bool more = rt.asset_files("/Script/" + waiting.front().substr(0, dot), waiting.front().substr(dot + 1), at, 200, paths);
            for (auto& p : paths)
                if (seen.insert(lower(p)).second) out.assets.push_back({nullptr, name_in(p), {}, std::move(p), {}});
            if (more) continue;
            waiting.erase(waiting.begin());
            stage = Stage::Loaded;
            at = 0;
            if (!waiting.empty()) cls = rt.find_class(waiting.front());
        }
        out.done = false;
        return out;
    }
    static std::string name_in(const std::string& path) { return path.substr(path.find_last_of("./") + 1); }

    GameAsset load(const std::string& path, std::string& error) override {
        const MethodInfo m = function("Engine.KismetSystemLibrary", "LoadAsset_Blocking");
        const Value v = call(m, nullptr, {Value::of(path)}, error).value;
        if (!is_object(v)) {
            if (error.empty()) error = tr("The engine could not load it", "引擎无法加载它");
            return {};
        }
        return {v.object, name_in(path), type_name(v.cls), path, {}};
    }

    std::map<std::string, MethodInfo> functions;
    MethodInfo function(const std::string& owner, const std::string& name) {
        const auto [it, fresh] = functions.try_emplace(owner + "." + name);
        if (fresh)
            if (const ClassInfo c = rt.find_class(owner); c.handle)
                for (auto& m : rt.methods(c))
                    if (m.name == name) it->second = std::move(m);
        return it->second;
    }

    // ---- pictures ----
    Value context;                       // something in the world, which the functions for drawing want to know
    std::map<std::pair<unsigned, unsigned>, Value> targets;  // to draw into, by size

    bool alive(const Value& v) { return is_object(v) && rt.life_of(v.object) != Life::Gone && rt.life_of(v.object) != Life::Destroyed; }

    Value field(const ObjectPtr& object, const char* name) {
        const auto parent = rt.parent_of();
        Handle c = rt.class_of(object);
        for (int depth = 0; c && depth < 64; ++depth, c = parent(c))
            for (const auto& f : rt.fields(rt.class_info(c)))
                if (f.name == name) return rt.get(object, f).value;
        return {};
    }

    AssetPicture picture(const ObjectPtr& object, unsigned most, bool square) override {
        AssetPicture out;
        Value texture;
        if (is_a(object, {"Engine.MaterialInterface"})) {
            texture = colours_of(object, out.from);
            if (!is_object(texture)) {
                out.error = tr("This material does not tell which textures it uses", "看不出这个材质用了哪些贴图");
                return out;
            }
        } else {
            texture.kind = Value::Kind::Object;
            texture.object = object;
            texture.cls = rt.class_of(object);
        }
        copy(texture, most, square, out);
        return out;
    }

    bool full_detail(const ObjectPtr& object, bool on) override {
        std::string ignored;
        ObjectPtr texture = object;
        if (is_a(object, {"Engine.MaterialInterface"})) texture = colours_of(object, ignored).object;
        if (!texture || !is_a(texture, {"Engine.Texture2D"})) return false;
        const auto parent = rt.parent_of();
        Handle c = rt.class_of(texture);
        for (int depth = 0; c && depth < 64; ++depth, c = parent(c))
            for (const auto& f : rt.fields(rt.class_info(c)))
                if (f.name == "bForceMiplevelsToBeResident") return rt.get(texture, f).value.truth != on && rt.set(texture, f, Value::of(on)).empty();
        return false;
    }

    // Only instances of materials list their textures. What one does not change is in its parent.
    Value colours_of(const ObjectPtr& material, std::string& from) {
        Value best, m;
        double most = 0;
        m.kind = Value::Kind::Object;
        m.object = material;
        for (int depth = 0; is_object(m) && depth < 16; ++depth) {
            const Value list = field(m.object, "TextureParameterValues");
            for (std::size_t i = 0; is_object(list) && i < rt.array_length(list.object); ++i) {
                const Value entry = rt.get_element(list.object, i).value;
                const Value *info = member(entry, "ParameterInfo"), *texture = member(entry, "ParameterValue");
                const Value* name = info ? member(*info, "Name") : member(entry, "ParameterName");  // before 4.19
                if (!name || !texture || !is_object(*texture) || !is_flat(texture->object)) continue;
                std::string label = rt.text_of(texture->object);
                label.resize(std::min(label.size(), label.find(" : ")));
                // The name of the texture decides if those of the parameters do not.
                const double likely = likely_colours(name->text) + likely_colours(label) / 10;
                if (likely <= most) continue;
                most = likely;
                best = *texture;
                from = name->text + "  " + label;
            }
            m = field(m.object, "Parent");
        }
        return best;
    }

    bool is_flat(const ObjectPtr& texture) { return is_a(texture, {"Engine.Texture2D", "Engine.TextureRenderTarget2D"}); }

    bool find_context() {
        if (alive(context)) return true;
        context = {};
        for (const char* name : {"Engine.PlayerController", "Engine.Pawn", "Engine.Actor"}) {
            std::vector<Value> found;
            if (const ClassInfo c = rt.find_class(name); c.handle) rt.objects(c, found);
            for (auto& v : found)
                if (rt.placed_as(v.object)) return context = std::move(v), true;
        }
        return false;
    }

    void copy(const Value& texture, unsigned most, bool square, AssetPicture& out) {
        const char* const drawing = "Engine.KismetRenderingLibrary";
        std::string& error = out.error;
        if (!is_flat(texture.object)) {
            error = tr("Only flat textures have a picture", "只有平面贴图能预览");
            return;
        }
        if (!find_context()) {
            error = tr("There is no level yet", "还没有进入关卡");
            return;
        }
        double w = 0, h = 0;
        if (is_a(texture.object, {"Engine.Texture2D"})) {
            w = number(get(function("Engine.Texture2D", "Blueprint_GetSizeX"), texture.object, error));
            h = number(get(function("Engine.Texture2D", "Blueprint_GetSizeY"), texture.object, error));
        } else w = number(field(texture.object, "SizeX")), h = number(field(texture.object, "SizeY"));
        if (!error.empty()) return;
        if (w < 1 || h < 1) {
            error = tr("This texture is empty", "这张贴图是空的");
            return;
        }
        const auto [width, height] = fitting(w, h, most, square);
        const MethodInfo read = function(drawing, "ReadRenderTarget"), save = function(drawing, "ExportRenderTarget"), begin = function(drawing, "BeginDrawCanvasToRenderTarget"), end = function(drawing, "EndDrawCanvasToRenderTarget"),
                         draw = function("Engine.Canvas", "K2_DrawTexture"), make = function(drawing, "CreateRenderTarget2D");
        if ((!read.handle && !save.handle) || !begin.handle || !end.handle || !draw.handle || !make.handle) {
            error = tr("This version of the engine cannot read textures", "这个版本的引擎无法读取贴图");
            return;
        }
        if (targets.size() > 8) targets.clear();  // the engine throws them away once nobody uses them
        Value& target = targets[{width, height}];
        const auto color = [](double r, double g, double b, double a) { return named({{"R", real(r)}, {"G", real(g)}, {"B", real(b)}, {"A", real(a)}}); };
        if (!alive(target)) {
            // ETextureRenderTargetFormat 2: 8 bits for each of the 4 colours. What follows is different in newer versions.
            std::vector<Value> args{context, whole(width), whole(height), whole(2), color(0, 0, 0, 1)};
            while (args.size() < make.given()) args.push_back(Value::of(false));
            args.resize(make.given());
            target = call(make, nullptr, args, error).value;
            if (!is_object(target)) return;
        }
        const CallResult canvas = call(begin, nullptr, {context, target}, error);
        if (canvas.outs.size() < 3 || !is_object(canvas.outs[0])) {
            if (error.empty()) error = tr("The engine did not let it draw", "引擎不允许绘制");
            return;
        }
        const auto pair = [](double x, double y) { return named({{"X", real(x)}, {"Y", real(y)}}); };
        call(draw, canvas.outs[0].object, {texture, pair(0, 0), pair(width, height), pair(0, 0), pair(1, 1), color(1, 1, 1, 1), whole(0), real(0), pair(0.5, 0.5)}, error);
        call(end, nullptr, {context, canvas.outs[2]}, error);  // in any case
        if (!error.empty()) return;
        if (read.handle) from_array(read, target, width, height, out);
        else from_file(save, target, width, height, out);
        if (out.pixels.empty()) return;
        for (std::size_t i = 3; i < out.pixels.size(); i += 4) out.pixels[i] = 255;
        out.width = width, out.height = height;
        out.shape = static_cast<float>(w / h);
    }

    void from_array(const MethodInfo& read, const Value& target, unsigned width, unsigned height, AssetPicture& out) {
        std::vector<Value> args{context, target};
        while (args.size() < read.given()) args.push_back(Value::of(true));
        const CallResult r = call(read, nullptr, args, out.error);
        std::string bytes;
        if (!r.outs.empty() && is_object(r.outs[0])) out.error = rt.read_array(r.outs[0].object, bytes);
        const std::size_t size = std::size_t{4} * width * height;
        if (bytes.size() != size) {
            if (out.error.empty()) out.error = tr("The engine gave no pixels", "引擎没有给出像素");
            return;
        }
        out.pixels.assign(bytes.begin(), bytes.end());
        for (std::size_t i = 0; i < size; i += 4) std::swap(out.pixels[i], out.pixels[i + 2]);  // FColor begins with blue
    }

    // Unreal 4 can only write it to a file, as a PNG.
    void from_file(const MethodInfo& save, const Value& target, unsigned width, unsigned height, AssetPicture& out) {
        std::error_code ignored;
        const std::filesystem::path folder = std::filesystem::temp_directory_path(ignored);
        const std::string name = "ludolens-" + std::to_string(GetCurrentProcessId()) + ".png";
        const std::u8string place = folder.generic_u8string();
        const std::filesystem::path file = folder / name;
        std::filesystem::remove(file, ignored);
        call(save, nullptr, {context, target, Value::of(std::string(place.begin(), place.end())), Value::of(name)}, out.error);
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        assets::Picture read = assets::read_picture(file, std::max(width, height));
        if (SUCCEEDED(com)) CoUninitialize();
        std::filesystem::remove(file, ignored);
        if (read.small_width == width && read.small_height == height) out.pixels = std::move(read.pixels);
        else if (out.error.empty()) out.error = tr("The engine gave no pixels", "引擎没有给出像素");
    }

    // ---- details ----
    AssetDetails details(const ObjectPtr& object) override {
        struct Fact { const char *field, *english, *chinese; };
        static constexpr Fact kFacts[] = {
            {"LODGroup", "Texture group", "贴图分组"}, {"CompressionSettings", "Compression", "压缩方式"}, {"SRGB", "sRGB", "sRGB"}, {"Parent", "Parent", "父材质"}, {"BlendMode", "Blend mode", "混合模式"},
            {"MaterialDomain", "Used for", "用途"}, {"Skeleton", "Skeleton", "骨架"}, {"PhysicsAsset", "Physics", "物理资源"}, {"Duration", "Seconds", "时长（秒）"}, {"NumChannels", "Channels", "声道"},
            {"SampleRate", "Samples per second", "采样率"}, {"bLooping", "Loops", "循环"}, {"SequenceLength", "Seconds", "时长（秒）"}, {"RateScale", "Speed", "播放速度"}, {"RowStruct", "Rows are", "行的类型"},
        };
        AssetDetails out;
        const Life life = rt.life_of(object);
        out.alive = life != Life::Gone && life != Life::Destroyed;
        if (!out.alive) return out;
        std::string ignored;
        if (is_a(object, {"Engine.Texture2D"}))
            for (const auto& [name, english, chinese] : {std::tuple{"Blueprint_GetSizeX", "Width", "宽"}, std::tuple{"Blueprint_GetSizeY", "Height", "高"}})
                if (const MethodInfo m = function("Engine.Texture2D", name); m.handle) out.facts.emplace_back(tr(english, chinese), std::to_string(static_cast<int>(number(get(m, object, ignored)))));
        const ObjectView view = rt.inspect(object);
        for (const Fact& f : kFacts)
            for (const auto& row : view.rows)
                if (row.field.name == f.field) {
                    out.facts.emplace_back(tr(f.english, f.chinese), row.text);
                    break;
                }
        return out;
    }
};

GameAssets::GameAssets(IRuntime& rt) {
    if (rt.features().actors) impl_ = std::make_unique<Unreal>(rt);
    else impl_ = std::make_unique<Unity>(rt);
}
GameAssets::~GameAssets() = default;
const std::vector<AssetKind>& GameAssets::kinds() const { return impl_->kinds(); }
AssetPart GameAssets::list(std::size_t kind, bool restart) { return impl_->list(kind, restart); }
AssetPicture GameAssets::picture(const ObjectPtr& object, unsigned most, bool square) { return impl_->picture(object, most, square); }
bool GameAssets::full_detail(const ObjectPtr& object, bool on) { return impl_->full_detail(object, on); }
AssetDetails GameAssets::details(const ObjectPtr& object) { return impl_->details(object); }
GameAsset GameAssets::load(const std::string& path, std::string& error) { return impl_->load(path, error); }

}  // namespace lens
