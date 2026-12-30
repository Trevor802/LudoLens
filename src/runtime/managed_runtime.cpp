#include "runtime/managed_runtime.h"

#include <algorithm>
#include <cmath>
#include <cctype>
#include <map>
#include <mutex>
#include <optional>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>

#include "common/language.h"
#include "runtime/monitor.h"

namespace lens {
namespace {

constexpr std::uint32_t kStatic = 0x0010;   // same bit for fields and methods
constexpr std::uint32_t kLiteral = 0x0040;  // FIELD_ATTRIBUTE_LITERAL
constexpr std::uint32_t kVirtual = 0x0040;  // METHOD_ATTRIBUTE_VIRTUAL
constexpr size_t kObjectHeader = 2 * sizeof(void*);
constexpr size_t kArrayHeader = 4 * sizeof(void*);  // object header, bounds, length
constexpr size_t kMaxCallText = 200, kMaxMessage = 16000;  // bytes of a string shown in the log

enum TypeKind : int {
    kVoid = 0x01, kBool = 0x02, kChar = 0x03, kI1 = 0x04, kU1 = 0x05, kI2 = 0x06, kU2 = 0x07, kI4 = 0x08,
    kU4 = 0x09, kI8 = 0x0a, kU8 = 0x0b, kR4 = 0x0c, kR8 = 0x0d, kString = 0x0e, kPtr = 0x0f,
    kIntPtr = 0x18, kUIntPtr = 0x19, kFnPtr = 0x1b, kSzArray = 0x1d,
};

template <class T> std::string number(T v) {
    char buf[64];
    const auto r = std::to_chars(buf, buf + sizeof(buf), v);
    return {buf, r.ptr};
}

std::string_view trim(std::string_view s) {
    const auto a = s.find_first_not_of(" \t");
    return a == s.npos ? std::string_view{} : s.substr(a, s.find_last_not_of(" \t") - a + 1);
}

template <class T> bool store(std::string_view s, std::uint8_t* out) {
    s = trim(s);
    T v{};
    std::from_chars_result r{};
    if constexpr (std::is_floating_point_v<T>) r = std::from_chars(s.data(), s.data() + s.size(), v);
    else if (s.starts_with("0x")) r = std::from_chars(s.data() + 2, s.data() + s.size(), v, 16);
    else r = std::from_chars(s.data(), s.data() + s.size(), v);
    if (r.ec != std::errc{} || r.ptr != s.data() + s.size()) return false;
    std::memcpy(out, &v, sizeof(T));
    return true;
}

// Properties of the engine that only report a state. Others may do more: Renderer.material makes a copy.
bool is_harmless(const std::string& cls, const std::string& property) {
    static const std::unordered_map<std::string_view, std::string_view> known{
        {"Object", " name hideFlags "},
        {"GameObject", " activeSelf activeInHierarchy layer tag isStatic transform gameObject "},
        {"Component", " gameObject transform tag "},
        {"Behaviour", " enabled isActiveAndEnabled "},
        {"Transform", " position localPosition rotation localRotation eulerAngles localEulerAngles localScale lossyScale parent root childCount "},
        {"RectTransform", " rect anchoredPosition sizeDelta anchorMin anchorMax pivot offsetMin offsetMax "},
        {"Renderer", " enabled isVisible sharedMaterial bounds sortingOrder sortingLayerName "},
        {"SpriteRenderer", " sprite color flipX flipY size "},
        {"MeshFilter", " sharedMesh "},
        {"SkinnedMeshRenderer", " sharedMesh rootBone "},
        {"Camera", " fieldOfView orthographic orthographicSize nearClipPlane farClipPlane depth cullingMask clearFlags backgroundColor targetTexture pixelWidth pixelHeight "},
        {"Light", " type color intensity range spotAngle "},
        {"Rigidbody", " position rotation velocity linearVelocity angularVelocity mass useGravity isKinematic "},
        {"Rigidbody2D", " position rotation velocity linearVelocity angularVelocity mass gravityScale bodyType simulated "},
        {"Collider", " enabled isTrigger bounds attachedRigidbody "},
        {"Collider2D", " isTrigger offset bounds attachedRigidbody "},
        {"BoxCollider", " center size "},
        {"SphereCollider", " center radius "},
        {"CapsuleCollider", " center radius height direction "},
        {"CharacterController", " velocity isGrounded radius height center slopeLimit stepOffset "},
        {"AudioSource", " clip volume pitch loop mute isPlaying time "},
        {"AudioClip", " length channels frequency samples "},
        {"Animator", " speed runtimeAnimatorController "},
        {"Canvas", " renderMode sortingOrder scaleFactor "},
        {"CanvasGroup", " alpha interactable blocksRaycasts "},
        {"Texture", " width height filterMode wrapMode "},
        {"Sprite", " rect pivot pixelsPerUnit border "},
        {"Mesh", " vertexCount subMeshCount bounds isReadable "},
        {"Material", " shader renderQueue "},
    };
    const auto it = known.find(cls);
    return it != known.end() && it->second.find(" " + property + " ") != std::string_view::npos;
}

// Handles may be released from any thread, but only the main thread may talk to the GC.
struct HandleBin {
    std::mutex mutex;
    std::vector<std::uintptr_t> dead;
};

// `object` may be anything when the compiler merged a method with one that is not called on objects.
bool shows_guarded(const InstanceFilter& filter, const void* object, void* (*class_of)(void*), InstanceFilter::Parent parent) {
    __try {
        return filter.shows(object, class_of(const_cast<void*>(object)), parent);
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return true;
    }
}

bool call_guarded(void (*function)(void*, void*), void* self, void* out) {
    __try {
        function(self, out);
        return true;
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return false;
    }
}

// ImageConversion.LoadImage inside the engine. Newer versions of Unity take the engine's half of the texture and a span.
struct Span {
    void* data;
    std::int32_t length;
};
bool load_image_guarded(void* function, bool spans, void* texture, void* native_texture, void* array, Span bytes, bool unreadable, bool& loaded) {
    __try {
        loaded = spans ? reinterpret_cast<bool (*)(void*, Span*, bool)>(function)(native_texture, &bytes, unreadable)
                       : reinterpret_cast<bool (*)(void*, void*, bool)>(function)(texture, array, unreadable);
        return true;
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return false;
    }
}

bool set_guarded(void* function, void* self, void* value) {
    __try {
        reinterpret_cast<void (*)(void*, void*)>(function)(self, value);
        return true;
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return false;
    }
}

// Weak or strong, depending on the handle.
class GcRef final : public ObjectRef {
public:
    GcRef(std::uintptr_t handle, const void* object, std::shared_ptr<HandleBin> bin) : handle(handle), object_(object), bin_(std::move(bin)) {}
    ~GcRef() override {
        std::lock_guard lock(bin_->mutex);
        bin_->dead.push_back(handle);
    }
    const void* identity() const override { return object_; }
    const std::uintptr_t handle;

private:
    const void* const object_;  // neither runtime moves objects
    std::shared_ptr<HandleBin> bin_;
};

class ManagedRuntime final : public IRuntime {
public:
    ManagedRuntime(const Api& api, std::unique_ptr<Engine> engine) : api_(api), engine_(std::move(engine)) {}
    ~ManagedRuntime() override { collect(); }

    const char* backend() const override { return engine_->name(); }

    void collect() override {
        std::vector<std::uintptr_t> dead;
        {
            std::lock_guard lock(bin_->mutex);
            dead.swap(bin_->dead);
        }
        for (const auto h : dead) api_.gchandle_free(h);
    }

    std::vector<ClassInfo> classes() override {
        std::vector<ClassInfo> out;
        for (void* image : engine_->images()) {
            const size_t n = api_.image_get_class_count(image);
            for (size_t j = 0; j < n; ++j)
                if (void* cls = api_.image_get_class(image, j)) out.push_back(describe(cls));
        }
        return out;
    }

    std::vector<MethodInfo> methods(const ClassInfo& cls) override {
        std::vector<MethodInfo> out;
        void* iter = nullptr;
        while (void* m = left_out(cls.handle) ? nullptr : api_.class_get_methods(cls.handle, &iter)) out.push_back(describe_method(m));
        return out;
    }

    MethodHits find_methods(const MemberSearch& search) override {
        MethodHits out;
        const auto matches = find_members(search, api_.class_get_methods, [this](void* m) { return api_.method_get_name(m); }, out.total);
        for (const auto& m : matches) out.hits.push_back({describe(m.cls), describe_method(m.member)});
        return out;
    }

    FieldHits find_fields(const MemberSearch& search) override {
        FieldHits out;
        const auto name = [this](void* f) -> std::string_view {
            const std::string_view full = api_.field_get_name(f);
            if ((api_.field_get_flags(f) & kLiteral) || full == "value__") return {};  // constants, enums among them
            const auto end = full.find(">k__BackingField");  // of an automatic property
            return full.starts_with('<') && end != full.npos ? full.substr(1, end - 1) : full;
        };
        for (const auto& m : find_members(search, api_.class_get_fields, name, out.total)) out.hits.push_back({describe(m.cls), describe_field(m.member)});
        return out;
    }

    struct Match { int rank; void* cls; void* member; std::string_view name; };

    // `next` lists the members of a class, `name_of` gives the name to compare.
    template <class Next, class NameOf>
    std::vector<Match> find_members(const MemberSearch& search, Next next, NameOf name_of, std::size_t& total) {
        std::vector<Match> matches;
        if (search.text.empty()) return matches;
        for (void* image : engine_->images()) {
            if (!search.image.empty() && search.image != str(api_.image_get_name(image))) continue;
            const size_t n = api_.image_get_class_count(image);
            for (size_t j = 0; j < n; ++j) {
                void* cls = api_.image_get_class(image, j);
                if (!cls || (!search.generated && api_.class_get_name(cls)[0] == '<')) continue;
                void* iter = nullptr;
                while (void* m = next(cls, &iter)) {
                    const std::string_view name = name_of(m);
                    if (const int rank = match_rank(name, search.text); rank >= 0) matches.push_back({rank, cls, m, name});
                }
            }
        }
        total = matches.size();
        // Best matches first, then alphabetically by class and member, ignoring case. Overloads stay together.
        std::stable_sort(matches.begin(), matches.end(), [this](const Match& a, const Match& b) {
            if (a.rank != b.rank) return a.rank < b.rank;
            if (a.cls != b.cls)
                if (const int order = _stricmp(api_.class_get_name(a.cls), api_.class_get_name(b.cls))) return order < 0;
            return std::lexicographical_compare(a.name.begin(), a.name.end(), b.name.begin(), b.name.end(),
                                                [](unsigned char x, unsigned char y) { return std::tolower(x) < std::tolower(y); });
        });
        matches.resize(std::min(matches.size(), search.limit));
        return matches;
    }

    void* entry_point(const MethodInfo& method) override {
        std::string error;
        return engine_->code(method.handle, error);
    }

    std::vector<Row> statics(const ClassInfo& cls) override {
        collect();
        api_.runtime_class_init(cls.handle);
        std::vector<Row> out;
        for (auto& f : fields(cls.handle))
            if (f.is_static) {
                const auto data = read_static(f.handle);
                out.push_back(make_row(std::move(f), data.data()));
            }
        return out;
    }

    ObjectView inspect(const ObjectPtr& object, std::size_t first) override {
        collect();
        ObjectView view;
        auto* obj = static_cast<std::uint8_t*>(target(object));
        if (!obj) return view;
        void* cls = api_.object_get_class(obj);
        view.alive = true;
        view.cls = describe(cls);
        const hook::Hub::Quiet guard;  // monitored getters must not fill the log
        view.label = describe_object(obj);
        if (api_.type_get_type(api_.class_get_type(cls)) == kSzArray) {
            void* element = api_.class_get_element_class(cls);
            void* type = api_.class_get_type(element);
            const size_t size = is_value(type) ? value_size(element) : sizeof(void*);
            const size_t count = api_.array_length(obj);
            if (first >= count) first = count ? (count - 1) / ObjectView::kPage * ObjectView::kPage : 0;
            view.array = true;
            view.first = first;
            view.elements = count;
            for (size_t i = first; i < std::min(count, first + ObjectView::kPage); ++i) {
                FieldInfo f;
                f.name = "[" + number(i) + "]";
                f.offset = static_cast<std::uint32_t>(i);
                f.type = type_name(type);
                view.rows.push_back(make_row(std::move(f), obj + kArrayHeader + i * size, type, false));
            }
            return view;
        }
        for (void* c = cls; c; c = api_.class_get_parent(c))
            for (auto& f : fields(c))
                if (!f.is_static) {
                    const auto* at = obj + f.offset;
                    view.rows.push_back(make_row(std::move(f), at));
                }
        view.destroyed = is_destroyed(obj);
        view.properties = properties_of(cls);
        if (view.destroyed) return view;
        for (auto& p : view.properties)
            if (p.automatic) read(obj, p);
        if (derives_from(cls, "GameObject")) view.components = components(obj, view.components_error);
        return view;
    }

    Row read_field(const ObjectPtr& object, const FieldInfo& field, std::string& error) override {
        const hook::Hub::Quiet guard;
        if (field.is_static) return make_row(field, read_static(field.handle).data());
        if (const auto* obj = static_cast<const std::uint8_t*>(target(object))) {
            if (field.handle) return make_row(field, obj + field.offset);
            void* type = nullptr;
            if (const void* at = element(object, field.offset, type)) return make_row(field, static_cast<const std::uint8_t*>(at), type, false);
            error = tr("Index out of range", "下标越界");
        } else {
            error = tr("The object no longer exists", "对象已被回收");
        }
        return {};
    }

    Property read_property(const ObjectPtr& object, const Property& property) override {
        const hook::Hub::Quiet guard;
        Property out = property;
        if (void* obj = target(object)) read(obj, out);
        else fail(out, tr("The object no longer exists", "对象已被回收"));
        return out;
    }

    std::string write_property(const ObjectPtr& object, const Property& property, const Argument& value) override {
        if (!property.setter) return tr("This property is read-only", "这个属性是只读的");
        MethodInfo setter = describe_method(property.setter);
        const InvokeResult r = invoke(object, setter, std::vector<Argument>{value});
        return r.ok ? "" : r.text;
    }

    std::vector<Instance> instances(const ClassInfo& cls, std::string& error) override {
        if (!derives_from_unity_object(cls.handle)) {
            error = tr("Only classes derived from UnityEngine.Object can be listed; reach other objects through field references", "只有继承自 UnityEngine.Object 的类才能直接列出实例；其他对象请从字段引用进入");
            return {};
        }
        void* finder = find_method("Object", "FindObjectsOfType");
        if (!finder) finder = find_method("Resources", "FindObjectsOfTypeAll");
        if (!finder) {
            error = tr("The game was built without the function that finds objects", "游戏裁剪掉了查找对象的函数");
            return {};
        }
        void* args[] = {api_.type_get_object(api_.class_get_type(cls.handle))};
        void* exc = nullptr;
        void* array = api_.runtime_invoke(finder, nullptr, args, &exc);
        if (exc || !array) {
            error = exc ? exception_text(exc) : tr("No result", "没有结果");
            return {};
        }
        // Take weak handles first: reading names allocates and must not race the array's lifetime.
        std::vector<Instance> out;
        auto** items = reinterpret_cast<void**>(static_cast<std::uint8_t*>(array) + kArrayHeader);
        const std::uint32_t n = api_.array_length(array);
        for (std::uint32_t i = 0; i < n; ++i)
            if (items[i]) out.push_back({make_ref(items[i]), {}});
        for (auto& instance : out)
            if (void* obj = target(instance.object)) {
                instance.cls = api_.object_get_class(obj);
                instance.label = describe_object(obj);
            }
        return out;
    }

    std::string write(const ObjectPtr& object, const FieldInfo& field, const Argument& from) override {
        if (field.is_literal) return tr("Constants cannot be changed", "常量不能修改");
        void* obj = nullptr;
        if (!field.is_static && !(obj = target(object))) return tr("The object no longer exists", "对象已被回收");
        void *type = nullptr, *at = nullptr;
        if (field.handle) type = api_.field_get_type(field.handle);
        else if (!(at = element(object, field.offset, type))) return tr("Index out of range", "下标越界");
        std::vector<std::uint8_t> buffer;
        std::string error;
        void* value = parse(type, from, buffer, error);
        if (!error.empty()) return error;
        if (at) {
            if (is_value(type)) std::memcpy(at, value, size_of(type));
            else store_reference(obj, at, value);
            return {};
        }
        if (field.is_static) api_.field_static_set_value(field.handle, value);
        else api_.field_set_value(obj, field.handle, value);
        return {};
    }

    InvokeResult invoke(const ObjectPtr& object, const MethodInfo& method, const std::vector<Argument>& args) override {
        void* m = method.handle;
        void* obj = nullptr;
        if (!method.is_static) {
            if (!(obj = target(object))) return {false, tr("A live instance is required", "需要一个存活的实例"), nullptr, {}};
            if (api_.method_get_flags(m, nullptr) & kVirtual) m = api_.object_get_virtual_method(obj, m);
        }
        if (!m || !engine_->has_code(m)) return {false, tr("This method has no executable code", "该方法没有可执行的代码"), nullptr, {}};
        if (args.size() != method.params.size() || args.size() > 32) return {false, tr("Wrong number of arguments", "参数数量不对"), nullptr, {}};

        std::vector<std::vector<std::uint8_t>> buffers(args.size());
        void* values[32] = {};  // on the stack so the GC sees freshly created strings
        Variables variables;
        for (size_t i = 0; i < args.size(); ++i) {
            const auto refuse = [&](const std::string& why) { return InvokeResult{false, method.params[i].name + tr(": ", "：") + why, nullptr, {}}; };
            void* type = api_.method_get_param(m, static_cast<std::uint32_t>(i));
            const auto pass = method.params[i].pass;
            std::string error;
            if (pass != ParamInfo::Out) values[i] = parse(type, args[i], buffers[i], error, pass != ParamInfo::ByValue);
            if (!error.empty()) return refuse(error);
            if (pass == ParamInfo::ByValue) continue;
            const size_t size = size_of(type);
            void* place = variables.take(size);
            if (!place) return refuse(tr("too large", "太大"));
            if (pass != ParamInfo::Out && is_value(type)) std::memcpy(place, values[i], size);
            else if (pass != ParamInfo::Out) std::memcpy(place, &values[i], sizeof(void*));
            values[i] = place;
        }
        void* exc = nullptr;
        void* result = api_.runtime_invoke(m, obj, values, &exc);
        if (exc) return {false, exception_text(exc), nullptr, {}};

        InvokeResult out{true, "null", nullptr, {}};
        void* type = api_.method_get_return_type(m);
        if (api_.type_get_type(type) == kVoid) out.text = tr("Done", "已执行");
        else if (result && is_value(type)) out.text = format_value(api_.object_get_class(result), api_.object_unbox(result));
        else if (result) out.text = describe_object(result), out.ref = make_ref(result);
        for (size_t i = 0; i < args.size(); ++i)
            if (const auto pass = method.params[i].pass; pass == ParamInfo::Ref || pass == ParamInfo::Out) {
                FieldInfo named;
                named.name = method.params[i].name;
                named.type = method.params[i].type;
                out.outs.push_back(make_row(std::move(named), static_cast<const std::uint8_t*>(values[i]), api_.method_get_param(m, static_cast<std::uint32_t>(i))));
            }
        return out;
    }

    std::vector<Handle> object_params(const MethodInfo& method) override {
        std::vector<Handle> out;
        for (size_t i = 0; i < method.params.size(); ++i) {
            void* type = api_.method_get_param(method.handle, static_cast<std::uint32_t>(i));
            out.push_back(object_class(type));
        }
        return out;
    }

    bool accepts(Handle cls, const ObjectPtr& object) override {
        void* obj = target(object);
        return obj && cls && api_.class_is_assignable_from(cls, api_.object_get_class(obj));
    }

    Life life_of(const ObjectPtr& object) override {
        void* obj = target(object);
        if (!obj) return Life::Gone;
        const int at = engine_pointer(api_.object_get_class(obj));
        if (at < 0) return Life::Plain;
        return load<void*>(static_cast<const std::uint8_t*>(obj) + at) ? Life::Unity : Life::Destroyed;
    }

    // ---- scripting ----
    // A nested class can be given as "Outer.Inner", "Outer+Inner" or "Outer/Inner".
    ClassInfo find_class(const std::string& full_name) override {
        const auto dotted = [](std::string name) {
            for (char& c : name)
                if (c == '+' || c == '/') c = '.';
            return name;
        };
        const std::string wanted = dotted(full_name), last = wanted.substr(wanted.find_last_of('.') + 1);
        ClassInfo nested;
        for (void* image : engine_->images()) {
            const size_t n = api_.image_get_class_count(image);
            for (size_t j = 0; j < n; ++j) {
                void* cls = api_.image_get_class(image, j);
                if (!cls || !std::string_view(api_.class_get_name(cls)).ends_with(last)) continue;
                ClassInfo info = describe(cls);
                const std::string path = dotted(type_name(api_.class_get_type(cls)));
                if (info.full_name() == wanted && path == wanted) return info;
                if (!nested.handle && (info.full_name() == wanted || path == wanted)) nested = std::move(info);
            }
        }
        if (!nested.handle && wanted == kImageConversion && load_image()) return class_info(&left_out_class_);
        return nested;
    }

    // Few games load pictures from files, so this is often left out, and there is no other way to read a PNG or JPG.
    std::vector<MethodInfo> left_out_methods(const ClassInfo& cls) override {
        if (cls.full_name() == kCollider) return left_out_surface(cls);
        if (cls.full_name() != kImageConversion || !load_image()) return {};
        if (!left_out(cls.handle))
            for (const auto& m : methods(cls))
                if (m.name == "LoadImage" && m.has_code) return {};
        MethodInfo two, three;
        two.handle = &left_out_method_;
        two.has_code = two.is_static = true;
        two.name = "LoadImage";
        two.return_type = "System.Boolean";
        two.params = {{"tex", "UnityEngine.Texture2D"}, {"data", "System.Byte[]"}};
        three = two;
        three.params.push_back({"markNonReadable", "System.Boolean"});
        return {two, three};
    }
    bool left_out(Handle cls) override { return cls == &left_out_class_; }

    std::string script_name(const ClassInfo& cls) override {
        std::string path = type_name(api_.class_get_type(cls.handle));
        for (char& c : path)
            if (c == '+' || c == '/') c = '.';
        return path.empty() || path.find('<') != path.npos ? cls.full_name() : path;  // generic classes are found by "List`1"
    }
    ClassInfo class_info(Handle cls) override {
        if (left_out(cls)) return {cls, "UnityEngine", "ImageConversion", "UnityEngine.ImageConversionModule.dll"};
        return describe(cls);
    }
    std::vector<FieldInfo> fields(const ClassInfo& cls) override { return left_out(cls.handle) ? std::vector<FieldInfo>{} : fields(cls.handle); }

    CallResult get(const ObjectPtr& object, const FieldInfo& field) override {
        void* type = api_.field_get_type(field.handle);
        if (field.is_static) {
            if (!field.is_literal) api_.runtime_class_init(owner_of(field));
            return {{}, read_value(type, read_static(field.handle).data())};
        }
        const auto* obj = static_cast<const std::uint8_t*>(target(object));
        if (!obj) return {tr("A live instance is required", "需要一个存活的实例"), {}};
        return {{}, read_value(type, obj + field.offset)};
    }

    std::string set(const ObjectPtr& object, const FieldInfo& field, const Value& value) override {
        if (field.is_literal) return tr("Constants cannot be changed", "常量不能修改");
        void* obj = nullptr;
        if (!field.is_static && !(obj = target(object))) return tr("A live instance is required", "需要一个存活的实例");
        Converted c;
        if (!convert(api_.field_get_type(field.handle), value, c)) return c.error;
        if (field.is_static) {
            api_.runtime_class_init(owner_of(field));
            api_.field_static_set_value(field.handle, c.pass());
        } else {
            api_.field_set_value(obj, field.handle, c.pass());
        }
        return {};
    }

    static std::string wrong_count(const MethodInfo& method) {
        std::string error = tr("Wrong number of arguments", "参数数量不对");
        if (method.given() != method.params.size()) error += tr("; out parameters are not passed, they are returned", "；out 参数不用传，会作为返回值给出");
        return error;
    }

    int fit(const MethodInfo& method, const std::vector<Value>& args, std::string& error) override {
        if (args.size() != method.given()) {
            error = wrong_count(method);
            return 0;
        }
        if (method.handle == &left_out_method_) return picture_arguments(args, error) ? 1 : 0;
        if (method.handle == &left_out_surface_) return surface_argument(args, error) ? 1 : 0;
        int total = 1;
        for (size_t i = 0, next = 0; i < method.params.size(); ++i) {
            const auto pass = method.params[i].pass;
            if (pass == ParamInfo::Out) continue;
            Converted c;
            const Value* given = &args[next++];
            Value start;  // the first few items of a long list tell as much
            if (given->is_list() && given->fields.size() > 64) {
                start.kind = Value::Kind::Struct;
                start.fields.assign(given->fields.begin(), given->fields.begin() + 8);
                given = &start;
            }
            const int score = convert(api_.method_get_param(method.handle, static_cast<std::uint32_t>(i)), *given, c, pass != ParamInfo::ByValue);
            if (!score) {
                error = method.params[i].name + ": " + c.error;
                return 0;
            }
            total += score;
        }
        // Of two that suit equally well, the one that gives less back.
        return total * 8 - static_cast<int>(std::min<size_t>(method.returned(), 7));
    }

    CallResult call(const ObjectPtr& object, const MethodInfo& method, const std::vector<Value>& args) override {
        if (method.handle == &left_out_method_) return load_picture(args);
        if (method.handle == &left_out_surface_) return set_surface(object, args);
        void* m = method.handle;
        void* obj = nullptr;
        if (!method.is_static) {
            if (!(obj = target(object))) return {tr("A live instance is required", "需要一个存活的实例"), {}};
            if (api_.method_get_flags(m, nullptr) & kVirtual) m = api_.object_get_virtual_method(obj, m);
        }
        if (!m || !engine_->has_code(m)) return {tr("This method has no executable code", "该方法没有可执行的代码"), {}};
        const size_t count = method.params.size();
        if (args.size() != method.given() || count > 32) return {wrong_count(method), {}};
        std::vector<Converted> converted(count);
        void* values[32] = {};
        Variables variables;
        for (size_t i = 0, next = 0; i < count; ++i) {
            void* type = api_.method_get_param(m, static_cast<std::uint32_t>(i));
            const auto pass = method.params[i].pass;
            if (pass != ParamInfo::Out && !convert(type, args[next++], converted[i], pass != ParamInfo::ByValue))
                return {method.params[i].name + ": " + converted[i].error, {}};
            if (pass == ParamInfo::ByValue) {
                values[i] = converted[i].pass();
                continue;
            }
            const size_t size = size_of(type);
            if (!(values[i] = variables.take(size))) return {method.params[i].name + ": " + tr("too large", "太大"), {}};
            if (pass != ParamInfo::Out) converted[i].copy_to(values[i], size);
        }
        void* exc = nullptr;
        void* result = api_.runtime_invoke(m, obj, values, &exc);
        if (exc) return {exception_text(exc), {}};
        CallResult out;
        if (result && api_.type_get_type(api_.method_get_return_type(m)) != kVoid) out.value = wrap(result);
        for (size_t i = 0; i < count; ++i)
            if (const auto pass = method.params[i].pass; pass == ParamInfo::Ref || pass == ParamInfo::Out)
                out.outs.push_back(read_value(api_.method_get_param(m, static_cast<std::uint32_t>(i)), values[i]));
        return out;
    }

    CallResult allocate(const ClassInfo& cls) override {
        if (left_out(cls.handle)) return {tr("Only classes can be created with new", "new 只能用于类"), {}};
        void* type = api_.class_get_type(cls.handle);
        if (is_value(type) || kind(type) == kString || kind(type) == kSzArray)
            return {tr("Only classes can be created with new", "new 只能用于类"), {}};
        api_.runtime_class_init(cls.handle);
        void* obj = api_.object_new(cls.handle);
        if (!obj) return {tr("The object cannot be created", "无法创建对象"), {}};
        return {{}, wrap(obj)};
    }

    CallResult type_object(const ClassInfo& cls) override {
        if (left_out(cls.handle)) return {is_left_out(), {}};
        return {{}, wrap(api_.type_get_object(api_.class_get_type(cls.handle)))};
    }

    CallResult objects(const ClassInfo& cls, std::vector<Value>& out) override {
        if (left_out(cls.handle)) return {is_left_out(), {}};
        std::string error;
        for (const auto& instance : instances(cls, error))
            if (void* obj = target(instance.object)) out.push_back(wrap(obj));
        return {error, {}};
    }

    Handle class_of(const ObjectPtr& object) override {
        void* obj = target(object);
        return obj ? api_.object_get_class(obj) : nullptr;
    }

    CallResult make_array(const ClassInfo& element, std::size_t count) override {
        void* array = element.handle ? api_.array_new(element.handle, count) : nullptr;
        if (!array) return {tr("The array cannot be created", "无法创建数组"), {}};
        return {{}, wrap(array)};
    }

    std::string fill_array(const ObjectPtr& array, const void* data, std::size_t bytes) override {
        void* type = nullptr;
        void* at = element(array, 0, type);
        if (!at || !is_value(type) || bytes > array_length(array) * value_size(api_.class_from_type(type))) return tr("The data does not fit the array", "数据和数组不匹配");
        std::memcpy(at, data, bytes);
        return {};
    }

    std::string read_array(const ObjectPtr& array, std::string& out) override {
        out.clear();
        void* type = nullptr;
        const void* at = element(array, 0, type);
        if (!at) return target(array) ? "" : tr("The object no longer exists", "对象已被回收");
        if (!is_plain(type)) return tr("Not an array of numbers", "不是数字的数组");
        const std::size_t bytes = array_length(array) * value_size(api_.class_from_type(type));
        if (bytes > Value::kMostBytes) return tr("too large", "太大");
        out.assign(static_cast<const char*>(at), bytes);
        return {};
    }

    bool call_engine(const char* name, const ObjectPtr& object, bool native, void* out) override {
        void* self = target(object);
        void* function = self ? engine_->engine_function(name) : nullptr;
        if (!function) return false;
        if (native) {
            void* field = nullptr;
            for (void* c = api_.object_get_class(self); c && !field; c = api_.class_get_parent(c)) {
                void* iter = nullptr;
                while (void* f = api_.class_get_fields(c, &iter))
                    if (std::string_view(api_.field_get_name(f)) == "m_CachedPtr") field = f;
            }
            if (!field) return false;
            self = *reinterpret_cast<void**>(static_cast<char*>(self) + api_.field_get_offset(field));
            if (!self) return false;  // destroyed
        }
        return call_guarded(reinterpret_cast<void (*)(void*, void*)>(function), self, out);
    }

    bool is_array(Handle cls) override { return kind(api_.class_get_type(cls)) == kSzArray; }
    std::size_t array_length(const ObjectPtr& array) override {
        void* obj = target(array);
        return obj ? api_.array_length(obj) : 0;
    }

    CallResult get_element(const ObjectPtr& array, std::size_t index) override {
        void* type = nullptr;
        const void* at = element(array, index, type);
        if (!at) return {tr("Index out of range", "下标越界"), {}};
        return {{}, read_value(type, at)};
    }

    std::string set_element(const ObjectPtr& array, std::size_t index, const Value& value) override {
        void* type = nullptr;
        void* at = element(array, index, type);
        if (!at) return tr("Index out of range", "下标越界");
        Converted c;
        if (!convert(type, value, c)) return c.error;
        if (!c.reference) std::memcpy(at, c.bytes.data(), value_size(api_.class_from_type(type)));
        else store_reference(target(array), at, c.object);
        return {};
    }

    std::string text_of(const ObjectPtr& object) override {
        const hook::Hub::Quiet guard;
        void* obj = target(object);
        return obj ? describe_object(obj) : "null";
    }

    std::string observe(const ClassInfo& cls, const MethodInfo& method, std::shared_ptr<CallObserver> observer) override {
        if (method.handle == &left_out_method_ || method.handle == &left_out_surface_) return is_left_out();
        auto listener = std::make_shared<Observed>();
        const std::string problem = make_plan(cls, method, listener->plan);
        if (!problem.empty()) return problem;
        listener->runtime = this;
        listener->observer = observer;
        const std::string error = hub_.attach(listener->plan.code, listener->plan.signature, listener, engine_->detour(method.handle));
        if (!error.empty()) return error;
        std::lock_guard lock(observed_mutex_);
        observed_.push_back(std::move(listener));
        return {};
    }

    void unobserve(const CallObserver* observer) override {
        std::lock_guard lock(observed_mutex_);
        std::erase_if(observed_, [&](const auto& o) {
            if (o->observer.get() != observer) return false;
            hub_.detach(o.get());
            return true;
        });
    }

    // ---- monitoring ----
    std::string watch(const ClassInfo& cls, const MethodInfo& method) override {
        Plan plan;
        const std::string problem = make_plan(cls, method, plan);
        if (!problem.empty()) return problem;
        const auto& [code, signature, params, first, result, owner, instance, on_struct] = plan;
        const bool constructor = method.name == ".ctor";
        main_thread_ = GetCurrentThreadId();
        engine_->prepare_hooks();

        Monitor::Target t;
        t.key = method.handle;
        t.label = cls.name + "." + method.name;
        t.address = code;
        t.signature = signature;
        t.detour = engine_->detour(method.handle);
        if (instance && !on_struct)
            t.hidden = [this](const hook::Frame& f) {
                if (!filtering_) return false;
                const void* self = load<void*>(f.argument(0));
                const auto filter = filter_.load();
                return self && filter && !shows_guarded(*filter, self, api_.object_get_class, api_.class_get_parent);
            };
        t.shared = std::max(0, engine_->methods_at(code) - 1);
        t.enter = [this, params, first, instance, constructor, on_struct, owner](const hook::Frame& f, LogEntry& e) {
            if (on_struct) {  // `this` points at the fields, which a constructor has yet to fill in
                const void* self = load<void*>(f.argument(0));
                e.values.push_back({"this", !self ? "null" : constructor ? "…" : cut(format_value(owner, self), kMaxCallText), nullptr});
            } else if (instance) {
                e.values.push_back({"this", "null", nullptr});
                // An object under construction cannot be asked for its name yet.
                if (void* self = load<void*>(f.argument(0))) {
                    e.values.back() = {"this", brief(self, !constructor), make_ref(self)};
                    e.self = self;
                    e.self_class = api_.object_get_class(self);
                }
            }
            e.text += "(";
            for (size_t i = 0; i < params.size(); ++i) {
                e.values.push_back(decode(params[i].type, f.argument(first + i)));
                e.values.back().name = params[i].name;
                e.text += (i ? ", " : "") + e.values.back().text;
            }
            e.text += ")";
            e.stack = callers(f);
            e.caller = e.stack->front();
        };
        if (t.signature.returns || on_struct)
            t.leave = [this, result, on_struct, owner, returns = t.signature.returns](const hook::Frame& f, LogEntry& e) {
                if (on_struct && !e.values.empty())
                    if (const void* self = load<void*>(f.argument(0))) {
                        std::string after = cut(format_value(owner, self), kMaxCallText);
                        if (after != e.values.front().text) e.values.push_back({tr("this, afterwards", "this（调用后）"), std::move(after), nullptr});
                    }
                if (!returns) return;
                std::uintptr_t scratch = 0;
                e.values.push_back(decode(result, f.returned(scratch)));
                e.values.back().name = tr("returned", "返回值");
                e.text += " = " + e.values.back().text;
            };
        if (instance) t.names = "this";
        for (const auto& p : params) t.names += (t.names.empty() ? "" : ", ") + p.name;
        if (signature.returns) t.names += t.names.empty() ? "return" : ", return";
        const std::string error = monitor_.add(std::move(t));
        if (error.empty()) plans_[method.handle] = std::move(plan);
        return error;
    }

    void unwatch(Handle method) override {
        monitor_.remove(method);
        plans_.erase(method);
    }

    std::string set_condition(Handle method, const std::string& text) override {
        const auto plan = plans_.find(method);
        if (plan == plans_.end()) return tr("This method is not monitored", "这个方法没有在监听");
        std::shared_ptr<const Condition> condition;
        if (!trim(text).empty()) {
            std::string error;
            condition = Condition::parse(text, [&](const std::string& path, Condition::Variable& out, std::string& why) { return resolve(plan->second, path, out, why); }, error);
            if (!condition) return error;
        }
        monitor_.set_condition(method, std::move(condition));
        return {};
    }
    std::vector<WatchInfo> watches() override { return monitor_.list(); }
    void set_filter(const InstanceFilter& filter) override {
        filter_ = std::make_shared<const InstanceFilter>(filter);
        filtering_ = !filter.empty();
    }
    InstanceFilter::Parent parent_of() const override { return api_.class_get_parent; }
    void take_log(std::vector<LogEntry>& out) override { monitor_.take(out); }
    void set_log_sink(std::function<void(const LogEntry&)> sink) override { monitor_.set_sink(std::move(sink)); }
    void write_log(LogKind kind, LogSource source, std::string text) override {
        LogEntry entry;
        entry.kind = kind;
        entry.source = source;
        entry.text = std::move(text);
        monitor_.write(std::move(entry));
    }
    bool stop_watching() override {
        monitor_.stop();
        return hub_.stop();
    }

    // Debug.Log and friends end in these two methods. They are reached through an interface, so the
    // compiler cannot inline them, unlike the Internal_Log functions they call.
    std::string capture_game_log() override {
        void* cls = find_class("UnityEngine", "DebugLogHandler");
        void* iter = nullptr;
        int hooked = 0;
        std::string error;
        while (void* m = cls ? api_.class_get_methods(cls, &iter) : nullptr) {
            const std::string name = str(api_.method_get_name(m));
            const std::uint32_t count = api_.method_get_param_count(m);
            const bool format = name == "LogFormat" && count == 4, exception = name == "LogException" && count == 2;
            if ((!format && !exception) || !engine_->has_code(m)) continue;
            Monitor::Target t;
            t.key = m;
            Plan plan;
            error = make_plan(describe(cls), describe_method(m), plan);
            if (!error.empty()) continue;
            t.address = plan.code;
            t.signature = plan.signature;
            t.detour = engine_->detour(m);
            t.internal = true;
            if (format)  // (LogType type, Object context, string format, object[] args)
                t.enter = [this](const hook::Frame& f, LogEntry& e) {
                    const int type = load<std::int32_t>(f.argument(1));  // Error, Assert, Warning, Log, Exception
                    e.kind = type == 3 ? LogKind::Info : type == 2 ? LogKind::Warning : LogKind::Error;
                    e.text = cut(format_message(load<void*>(f.argument(3)), load<void*>(f.argument(4))), kMaxMessage);
                };
            else  // (Exception exception, Object context)
                t.enter = [this](const hook::Frame& f, LogEntry& e) {
                    e.kind = LogKind::Error;
                    void* exc = load<void*>(f.argument(1));
                    e.text = exc ? exception_text(exc) : "null";
                };
            const std::string problem = monitor_.add(std::move(t));
            if (problem.empty()) ++hooked;
            else error = problem;
        }
        return hooked ? "" : error.empty() ? tr("this game has no Debug.Log handler", "这个游戏没有 Debug.Log 处理函数") : error;
    }

private:
    // How to read the calls of one method.
    struct Parameter { std::string name; void* type; };
    struct Plan {
        void* code{};
        hook::Signature signature;
        std::vector<Parameter> params;
        size_t first{};  // position of the first parameter among the native arguments
        void* result{};  // type of the return value
        void* owner{};
        bool instance{}, on_struct{};
    };

    std::string make_plan(const ClassInfo& cls, const MethodInfo& method, Plan& p) {
        std::string error;
        p.code = engine_->code(method.handle, error);
        if (!p.code) return error;
        p.owner = cls.handle;
        p.instance = !method.is_static;
        p.on_struct = p.instance && api_.class_is_valuetype(cls.handle);
        if (p.instance || engine_->static_takes_this()) p.signature.args.push_back({});
        p.first = p.signature.args.size();
        for (size_t i = 0; i < method.params.size(); ++i) {
            p.params.push_back({method.params[i].name, api_.method_get_param(method.handle, static_cast<std::uint32_t>(i))});
            p.signature.args.push_back(shape(p.params.back().type));
        }
        if (engine_->passes_method()) p.signature.args.push_back({});
        p.result = api_.method_get_return_type(method.handle);
        p.signature.returns = kind(p.result) != kVoid;
        if (p.signature.returns) p.signature.result = shape(p.result);
        return {};
    }

    // ---- conditions ----
    // Finds what a name in a condition stands for: a parameter, `this` or `return`, and fields inside it.
    bool resolve(const Plan& plan, const std::string& path, Condition::Variable& out, std::string& error) {
        std::vector<std::string> parts(1);
        for (const char c : path)
            if (c == '.') parts.emplace_back();
            else parts.back() += c;
        enum { Self, Argument, Result } root = Argument;
        size_t index = 0;
        void* type = nullptr;
        for (size_t i = 0; i < plan.params.size() && !type; ++i)
            if (plan.params[i].name == parts[0]) index = plan.first + i, type = plan.params[i].type;
        if (!type && parts[0] == "this" && plan.instance) root = Self, type = api_.class_get_type(plan.owner);
        if (!type && parts[0] == "return" && plan.signature.returns) root = Result, type = plan.result;
        if (!type) {
            error = tr("No such parameter: ", "没有这个参数：") + parts[0];
            return false;
        }
        const bool indirect = root == Self ? plan.on_struct : by_reference(type);  // the native argument points at the variable
        struct Step { bool object; std::uint32_t offset; };
        std::vector<Step> steps;
        for (size_t i = 1; i < parts.size(); ++i) {
            void* cls = is_pointer(kind(type)) ? nullptr : api_.class_from_type(type);
            void* found = nullptr;
            for (void* c = cls; c && !found; c = api_.class_get_parent(c)) {
                void* iter = nullptr;
                while (void* f = api_.class_get_fields(c, &iter)) {
                    const std::string name = str(api_.field_get_name(f));
                    if (!(api_.field_get_flags(f) & kStatic) && (name == parts[i] || name == "<" + parts[i] + ">k__BackingField")) found = f;
                }
            }
            if (!found) {
                error = type_name(type) + tr(" has no field ", " 没有字段 ") + parts[i] + tr(" (properties that run code cannot be used)", "（会执行代码的属性不能用）");
                return false;
            }
            const auto offset = static_cast<std::uint32_t>(api_.field_get_offset(found));
            const bool object = !is_value(type);
            steps.push_back({object, object ? offset : offset - static_cast<std::uint32_t>(kObjectHeader)});
            type = api_.field_get_type(found);
        }
        int k = kind(type);
        using Type = Condition::Type;
        if (is_pointer(k)) {
            error = path + tr(" is a pointer", " 是指针，不能用");
            return false;
        }
        if (is_value(type)) {
            void* cls = api_.class_from_type(type);
            out.type = Type::Number;
            if (api_.class_is_enum(cls)) {
                out.type = Type::Enum;
                out.member = [this, cls](const std::string& name) -> std::optional<std::int64_t> {
                    for (const auto& [value, member] : enum_names(cls)) {
                        std::int64_t n = 0;
                        if (member == name && std::from_chars(value.data(), value.data() + value.size(), n).ec == std::errc{}) return n;
                    }
                    return std::nullopt;
                };
                cls = api_.class_from_type(api_.class_enum_basetype(cls));
            }
            k = kind(api_.class_get_type(cls));
            if (k == kBool) out.type = Type::Bool;
            const bool plain = (k >= kBool && k <= kR8) || k == kIntPtr || k == kUIntPtr;
            if (!plain) {
                std::string fields;
                for (void* f : struct_fields(cls)) fields += (fields.empty() ? "" : ", ") + path + "." + str(api_.field_get_name(f));
                error = path + tr(" has several values; choose one: ", " 包含多个值，请选其中一个：") + fields;
                return false;
            }
        } else {
            out.type = k == kString ? Type::Text : Type::Object;
        }
        out.late = root == Result;
        out.read = [this, root, index, indirect, steps, k, reference = !is_value(type)](const hook::Frame& f) -> Scalar {
            std::uintptr_t scratch = 0;
            const void* at = root == Result ? f.returned(scratch) : f.argument(root == Self ? 0 : index);
            if (indirect) at = load<void*>(at);
            for (const auto& step : steps) {
                if (at && step.object) at = load<void*>(at);
                if (!at) return {};
                at = static_cast<const std::uint8_t*>(at) + step.offset;
            }
            if (!at) return {};
            if (!reference) return scalar(k, at);
            void* obj = load<void*>(at);
            if (obj && k == kString) return Scalar::of(string_text(obj));
            return Scalar::of(static_cast<const void*>(obj));
        };
        return true;
    }

    static Scalar scalar(int k, const void* p) {
        const auto whole = [](auto v) { return std::in_range<std::int64_t>(v) ? Scalar::of(static_cast<std::int64_t>(v)) : Scalar::of(static_cast<double>(v)); };
        switch (k) {
            case kBool: return Scalar::of(load<std::uint8_t>(p) != 0);
            case kChar: case kU2: return whole(load<std::uint16_t>(p));
            case kI1: return whole(load<std::int8_t>(p));
            case kU1: return whole(load<std::uint8_t>(p));
            case kI2: return whole(load<std::int16_t>(p));
            case kI4: return whole(load<std::int32_t>(p));
            case kU4: return whole(load<std::uint32_t>(p));
            case kI8: return whole(load<std::int64_t>(p));
            case kU8: return whole(load<std::uint64_t>(p));
            case kR4: {  // as the panel shows it: a float of 0.1 is equal to 0.1, not to 0.10000000149
                const std::string text = number(load<float>(p));
                double v = 0;
                std::from_chars(text.data(), text.data() + text.size(), v);
                return Scalar::of(v);
            }
            case kR8: return Scalar::of(load<double>(p));
            default: return whole(load<std::uintptr_t>(p));
        }
    }

    // Most calls come from a few places, so that their stacks are described and stored only once.
    std::shared_ptr<const std::vector<std::string>> callers(const hook::Frame& frame) {
        auto raw = engine_->callers(frame);
        {
            std::lock_guard lock(stacks_mutex_);
            if (const auto it = stacks_.find(raw); it != stacks_.end()) return it->second;
        }
        auto text = std::make_shared<const std::vector<std::string>>(engine_->describe_callers(raw));
        std::lock_guard lock(stacks_mutex_);
        if (stacks_.size() >= 5000) stacks_.clear();
        return stacks_.try_emplace(std::move(raw), std::move(text)).first->second;
    }

    // Passes the calls of one method to a script.
    struct Observed final : hook::Hub::Listener {
        ManagedRuntime* runtime{};
        Plan plan;
        std::shared_ptr<CallObserver> observer;
        void enter(const hook::Frame& f) override { ObservedCall call(*runtime, plan, f); observer->enter(call); }
        void leave(const hook::Frame& f) override { ObservedCall call(*runtime, plan, f); observer->leave(call); }
    };

    class ObservedCall final : public Call {
    public:
        ObservedCall(ManagedRuntime& rt, const Plan& plan, const hook::Frame& frame) : rt_(rt), p_(plan), f_(frame) {}
        const void* id() const override { return f_.slots; }
        bool has_self() const override { return p_.instance; }
        std::size_t argument_count() const override { return p_.params.size(); }
        bool returns() const override { return p_.signature.returns; }
        Value self() override {
            void* self = load<void*>(f_.argument(0));
            if (!self) return {};
            return p_.on_struct ? rt_.read_struct(p_.owner, self) : rt_.wrap(self);
        }
        Value argument(std::size_t i) override {
            void* type = p_.params[i].type;
            const void* data = place(i);
            return data ? rt_.read_value(type, data) : Value{};
        }
        Value result() override {
            std::uintptr_t scratch = 0;
            const void* data = f_.returned(scratch);
            if (rt_.by_reference(p_.result) && !(data = load<void*>(data))) return {};
            return rt_.read_value(p_.result, data);
        }
        std::string set_self(const Value& value) override {
            void* self = load<void*>(f_.argument(0));
            if (!p_.on_struct || !self) return tr("The object of a call cannot be replaced", "不能替换调用所在的对象");
            Converted c;
            if (!rt_.convert(rt_.api_.class_get_type(p_.owner), value, c)) return c.error;
            std::memcpy(self, c.bytes.data(), rt_.value_size(p_.owner));
            return {};
        }
        std::string set_argument(std::size_t i, const Value& value) override {
            void* data = place(i);
            if (!data) return tr("This reference points nowhere", "这个引用没有指向任何变量");
            Converted c;
            if (!rt_.convert(p_.params[i].type, value, c, true)) return c.error;
            c.copy_to(data, rt_.size_of(p_.params[i].type));
            return {};
        }
        std::string set_result(const Value& value) override {
            if (rt_.by_reference(p_.result)) return tr("A returned reference cannot be replaced", "不能替换返回的引用");
            Converted c;
            if (!rt_.convert(p_.result, value, c)) return c.error;
            if (c.reference) f_.set_returned(&c.object);
            else f_.set_returned(c.bytes.data());
            return {};
        }

    private:
        void* place(std::size_t i) const {
            void* data = f_.argument(p_.first + i);
            return rt_.by_reference(p_.params[i].type) ? load<void*>(data) : data;
        }
        ManagedRuntime& rt_;
        const Plan& p_;
        const hook::Frame& f_;
    };

    // A value from a script in the form the runtime wants.
    struct Converted {
        std::string error;
        bool reference = false;
        void* object = nullptr;
        std::vector<std::uint8_t> bytes;
        std::vector<ObjectPtr> roots;  // the collector does not look into `bytes`
        void* pass() { return reference ? object : bytes.data(); }
        void copy_to(void* to, size_t size) const {
            if (reference) std::memcpy(to, &object, sizeof(object));
            else std::memcpy(to, bytes.data(), size);
        }
    };

    // For ref and out parameters. Has to be on the stack because the collector looks for objects there.
    struct Variables {
        alignas(16) std::uint8_t bytes[4096] = {};
        size_t used = 0;
        void* take(size_t size) {
            if (size > sizeof(bytes) - used) return nullptr;
            void* at = bytes + used;
            used = std::min(sizeof(bytes), (used + size + 15) & ~size_t{15});
            return at;
        }
    };

    // The class of the objects a variable can hold; null for values and strings, which are given as text.
    void* object_class(void* type) { return is_value(type) || kind(type) == kString ? nullptr : api_.class_from_type(type); }

    size_t size_of(void* type) { return is_pointer(kind(type)) || !is_value(type) ? sizeof(void*) : value_size(api_.class_from_type(type)); }

    // The class that declares a static field, whose constructor has to run first.
    void* owner_of(const FieldInfo& field) { return api_.field_get_parent(field.handle); }

    ObjectPtr hold(void* obj) { return std::make_shared<GcRef>(api_.gchandle_new(obj, false), obj, bin_); }

    void* element(const ObjectPtr& array, std::size_t index, void*& type) {
        auto* obj = static_cast<std::uint8_t*>(target(array));
        if (!obj || index >= api_.array_length(obj)) return nullptr;
        type = api_.class_get_type(api_.class_get_element_class(api_.object_get_class(obj)));
        return obj + kArrayHeader + index * size_of(type);
    }

    void store_reference(void* owner, void* at, void* value) {
        engine_->store_reference(owner, static_cast<void**>(at), value);
    }

    // Strings and boxed values turn into plain ones.
    Value wrap(void* obj) {
        void* cls = api_.object_get_class(obj);
        void* type = api_.class_get_type(cls);
        if (kind(type) == kString) return Value::of(string_text(obj));
        if (api_.class_is_valuetype(cls)) return read_value(type, api_.object_unbox(obj));
        Value v;
        v.kind = Value::Kind::Object;
        v.object = hold(obj);
        v.cls = cls;
        return v;
    }

    // `data` points at the value itself, also for ref parameters.
    Value read_value(void* type, const void* data) {
        if (is_pointer(kind(type))) return Value::of(static_cast<std::uint64_t>(load<std::uintptr_t>(data)));
        if (!is_value(type)) {
            void* obj = load<void*>(data);
            return obj ? wrap(obj) : Value{};
        }
        void* cls = api_.class_from_type(type);
        if (api_.class_is_enum(cls)) cls = api_.class_from_type(api_.class_enum_basetype(cls));
        switch (kind(api_.class_get_type(cls))) {
            case kBool: return Value::of(load<std::uint8_t>(data) != 0);
            case kChar: case kU2: return Value::of(static_cast<std::int64_t>(load<std::uint16_t>(data)));
            case kI1: return Value::of(static_cast<std::int64_t>(load<std::int8_t>(data)));
            case kU1: return Value::of(static_cast<std::int64_t>(load<std::uint8_t>(data)));
            case kI2: return Value::of(static_cast<std::int64_t>(load<std::int16_t>(data)));
            case kI4: return Value::of(static_cast<std::int64_t>(load<std::int32_t>(data)));
            case kU4: return Value::of(static_cast<std::int64_t>(load<std::uint32_t>(data)));
            case kI8: return Value::of(load<std::int64_t>(data));
            case kU8: return Value::of(load<std::uint64_t>(data));
            case kR4: return Value::of(static_cast<double>(load<float>(data)), true);
            case kR8: return Value::of(load<double>(data));
            case kIntPtr: case kUIntPtr: return Value::of(static_cast<std::uint64_t>(load<std::uintptr_t>(data)));
            default: return read_struct(cls, data);
        }
    }

    Value read_struct(void* cls, const void* data) {
        Value v;
        v.kind = Value::Kind::Struct;
        for (void* f : struct_fields(cls))
            v.fields.emplace_back(str(api_.field_get_name(f)),
                                  read_value(api_.field_get_type(f), static_cast<const std::uint8_t*>(data) + api_.field_get_offset(f) - kObjectHeader));
        return v;
    }

    // Returns how well the value suits the type, or 0 and an error.
    int convert(void* type, const Value& v, Converted& c, bool ref_target = false) {
        const auto refuse = [&](const char* why = nullptr) {
            c.error = why ? why : std::string(tr("Cannot convert to ", "无法转换为 ")) + type_name(type);
            return 0;
        };
        if ((by_reference(type) && !ref_target) || is_pointer(kind(type)))
            return refuse(tr("Pointers and ref/out types are not supported yet", "暂不支持指针和 ref/out 类型"));
        if (is_value(type)) {
            void* cls = api_.class_from_type(type);
            c.bytes.assign(std::max<size_t>(16, value_size(cls)), 0);
            const int score = fill(cls, v, c.bytes.data(), c);
            return score || !c.error.empty() ? score : refuse();
        }
        c.reference = true;
        if (v.kind == Value::Kind::Null) return 2;
        void* cls = api_.class_from_type(type);
        if (v.kind == Value::Kind::Object) {
            c.object = target(v.object);
            c.roots.push_back(v.object);
            if (!c.object || !api_.class_is_assignable_from(cls, v.cls)) return refuse();
            return cls == v.cls ? 4 : 3;
        }
        if (v.kind == Value::Kind::Text) {
            if (kind(type) == kSzArray && is_plain(api_.class_get_type(api_.class_get_element_class(cls)))) return array_of_bytes(cls, v.text, c);
            void* text = api_.string_new(v.text.c_str());
            c.roots.push_back(hold(text));
            if (!api_.class_is_assignable_from(cls, api_.object_get_class(text))) return refuse();
            c.object = text;
            return kind(type) == kString ? 4 : 1;
        }
        if (kind(type) == kSzArray && v.is_list()) return new_array(cls, v, c);
        // A plain value where any object will do.
        const char* boxed = v.kind == Value::Kind::Bool ? "Boolean" : v.kind == Value::Kind::Real ? "Double" : v.kind == Value::Kind::Int ? "Int32" : nullptr;
        if (v.kind == Value::Kind::Int && (v.integer < INT32_MIN || v.integer > INT32_MAX)) boxed = "Int64";
        void* box = boxed ? api_.class_from_name(api_.get_corlib(), "System", boxed) : nullptr;
        std::uint8_t data[16] = {};
        if (!box || !api_.class_is_assignable_from(cls, box) || !fill(box, v, data, c)) return refuse();
        c.object = api_.value_box(box, data);
        c.roots.push_back(hold(c.object));
        return 1;
    }

    // Numbers, or structs with nothing else.
    bool is_plain(void* type) {
        void* cls = api_.class_from_type(type);
        if (!is_value(type)) return false;
        if (api_.class_is_enum(cls)) return true;
        switch (kind(type)) {
            case kI1: case kU1: case kI2: case kU2: case kI4: case kU4: case kI8: case kU8: case kR4: case kR8: return true;
            case kBool: case kChar: case kIntPtr: case kUIntPtr: return false;
            default: break;
        }
        const auto members = struct_fields(cls);
        return !members.empty() && std::all_of(members.begin(), members.end(), [&](void* f) { return is_plain(api_.field_get_type(f)); });
    }

    int array_of_bytes(void* cls, const std::string& bytes, Converted& c) {
        void* type = api_.class_get_type(api_.class_get_element_class(cls));
        const size_t size = size_of(type);
        if (bytes.size() > Value::kMostBytes || bytes.size() % size) {
            c.error = tr("The number of bytes must be a multiple of ", "字节数必须是这个数的倍数：") + std::to_string(size);
            return 0;
        }
        void* array = api_.array_new(api_.class_from_type(type), bytes.size() / size);
        if (!array) {
            c.error = tr("The array cannot be created", "无法创建数组");
            return 0;
        }
        c.roots.push_back(hold(array));
        std::memcpy(static_cast<std::uint8_t*>(array) + kArrayHeader, bytes.data(), bytes.size());
        c.object = array;
        return 2;
    }

    // An array for a list of values.
    int new_array(void* cls, const Value& v, Converted& c) {
        void* type = api_.class_get_type(api_.class_get_element_class(cls));
        void* array = v.fields.size() <= Value::kLongestList ? api_.array_new(api_.class_from_type(type), v.fields.size()) : nullptr;
        if (!array) {
            c.error = tr("The array cannot be created", "无法创建数组");
            return 0;
        }
        c.roots.push_back(hold(array));
        const size_t size = size_of(type);
        auto* at = static_cast<std::uint8_t*>(array) + kArrayHeader;
        int least = 2;
        for (size_t i = 0; i < v.fields.size(); ++i, at += size) {
            Converted item;
            const int score = convert(type, v.fields[i].second, item);
            if (!score) {
                c.error = "[" + std::to_string(i) + "] " + item.error;
                return 0;
            }
            least = std::min(least, score);
            if (item.reference) store_reference(array, at, item.object);
            else std::memcpy(at, item.bytes.data(), size);
        }
        c.object = array;
        return least;
    }

    template <class T> static int fill_integer(const Value& v, std::uint8_t* out, int score) {
        T n{};
        if (v.kind == Value::Kind::Int && std::in_range<T>(v.integer)) n = static_cast<T>(v.integer);
        else if (v.kind == Value::Kind::Uint && std::in_range<T>(v.natural)) n = static_cast<T>(v.natural);
        // In Lua 10 / 2 is 5.0. Overloads that take a real number are still preferred.
        else if (v.kind == Value::Kind::Real && std::abs(v.real) < 9e18 && v.real == std::trunc(v.real) && std::in_range<T>(static_cast<std::int64_t>(v.real))) {
            n = static_cast<T>(static_cast<std::int64_t>(v.real));
            score = 1;
        } else return 0;
        std::memcpy(out, &n, sizeof(n));
        return score;
    }

    template <class T> static int fill_real(const Value& v, std::uint8_t* out) {
        T n{};
        if (v.kind == Value::Kind::Real) n = static_cast<T>(v.real);
        else if (v.kind == Value::Kind::Int) n = static_cast<T>(v.integer);
        else if (v.kind == Value::Kind::Uint) n = static_cast<T>(v.natural);
        else return 0;
        std::memcpy(out, &n, sizeof(n));
        return v.kind == Value::Kind::Real ? 4 : 2;
    }

    int fill(void* cls, const Value& v, std::uint8_t* out, Converted& c) {
        if (api_.class_is_enum(cls)) {
            if (v.kind == Value::Kind::Text) {
                for (const auto& [number, name] : enum_names(cls))
                    if (name == v.text) {
                        std::vector<std::string_view> tokens{number};
                        return parse_value(cls, tokens, out) ? 4 : 0;
                    }
                c.error = "'" + v.text + "'" + tr(" is not a member of ", " 不是这个枚举的成员：") + type_name(api_.class_get_type(cls));
                return 0;
            }
            cls = api_.class_from_type(api_.class_enum_basetype(cls));
        }
        switch (kind(api_.class_get_type(cls))) {
            case kBool:
                if (v.kind != Value::Kind::Bool) return 0;
                *out = v.truth;
                return 4;
            case kChar: {
                wchar_t wide[4] = {};
                if (v.kind == Value::Kind::Text) {  // exactly one UTF-16 unit
                    if (MultiByteToWideChar(CP_UTF8, 0, v.text.data(), static_cast<int>(v.text.size()), wide, 4) != 1) return 0;
                    std::memcpy(out, wide, 2);
                    return 3;
                }
                return fill_integer<std::uint16_t>(v, out, 1);
            }
            case kI1: return fill_integer<std::int8_t>(v, out, 3);
            case kU1: return fill_integer<std::uint8_t>(v, out, 3);
            case kI2: return fill_integer<std::int16_t>(v, out, 3);
            case kU2: return fill_integer<std::uint16_t>(v, out, 3);
            case kI4: return fill_integer<std::int32_t>(v, out, 4);
            case kU4: return fill_integer<std::uint32_t>(v, out, 3);
            case kI8: return fill_integer<std::int64_t>(v, out, 3);
            case kU8: return fill_integer<std::uint64_t>(v, out, 3);
            case kR4: return fill_real<float>(v, out);
            case kR8: return fill_real<double>(v, out);
            case kIntPtr: return fill_integer<std::uintptr_t>(v, out, 2);
            case kUIntPtr: return fill_integer<std::uintptr_t>(v, out, 2);
            default: break;
        }
        if (v.kind != Value::Kind::Struct) return 0;
        const auto members = struct_fields(cls);
        // Tables in Lua cannot hold nil, so an empty reference is missing from those that scripts were given.
        static const Value null;
        const auto given = [&](size_t i) -> const Value* {
            const std::string name = str(api_.field_get_name(members[i]));
            for (const auto& [n, x] : v.fields)
                if (n == name) return &x;
            if (v.is_list()) return i < v.fields.size() ? &v.fields[i].second : nullptr;
            return is_value(api_.field_get_type(members[i])) ? nullptr : &null;
        };
        size_t found = 0;
        for (size_t i = 0; i < members.size(); ++i) {
            const Value* x = given(i);
            found += x && x != &null;
        }
        if (found != v.fields.size() || (v.is_list() && members.size() != found)) {
            c.error = type_name(api_.class_get_type(cls)) + tr(" needs exactly these fields:", " 需要且只需要这些字段：");
            for (void* f : members) c.error += " " + str(api_.field_get_name(f));
            return 0;
        }
        for (size_t i = 0; i < members.size(); ++i) {
            const std::string name = str(api_.field_get_name(members[i]));
            const Value* member = given(i);
            if (!member) {
                c.error = tr("Missing field ", "缺少字段 ") + name;
                return 0;
            }
            void* type = api_.field_get_type(members[i]);
            Converted inner;
            if (!convert(type, *member, inner)) {
                c.error = name + ": " + inner.error;
                return 0;
            }
            inner.copy_to(out + api_.field_get_offset(members[i]) - kObjectHeader, size_of(type));
            c.roots.insert(c.roots.end(), inner.roots.begin(), inner.roots.end());
        }
        return 3;
    }

    static std::string cut(std::string text, size_t limit) {
        if (text.size() <= limit) return text;
        while (limit && (text[limit] & 0xC0) == 0x80) --limit;  // not inside a UTF-8 sequence
        return text.substr(0, limit) + "…";
    }

    // string.Format(format, args). Plain Debug.Log(x) arrives as "{0}" with one string.
    std::string format_message(void* format, void* args) {
        if (!format) return "null";
        const std::string pattern = string_text(format);
        if (!args) return pattern;
        void* first = api_.array_length(args) == 1 ? load<void*>(static_cast<std::uint8_t*>(args) + kArrayHeader) : nullptr;
        if (first && pattern == "{0}" && kind(api_.class_get_type(api_.object_get_class(first))) == kString) return string_text(first);
        void* iter = nullptr;
        while (void* m = api_.class_get_methods(api_.object_get_class(format), &iter)) {
            if (str(api_.method_get_name(m)) != "Format" || api_.method_get_param_count(m) != 2) continue;
            if (type_name(api_.method_get_param(m, 0)) != "System.String" || type_name(api_.method_get_param(m, 1)) != "System.Object[]") continue;
            void* values[] = {format, args};
            void* exc = nullptr;
            void* text = api_.runtime_invoke(m, nullptr, values, &exc);
            return text && !exc ? string_text(text) : pattern;
        }
        return pattern;
    }

    bool by_reference(void* type) { return type_name(type).ends_with("&"); }

    hook::Shape shape(void* type) {
        const int k = kind(type);
        if (by_reference(type) || !is_value(type) || is_pointer(k)) return {};
        return {value_size(api_.class_from_type(type)), k == kR4 || k == kR8};
    }

    // Asking for an object's name runs Unity code that only works on the main thread.
    std::string brief(void* obj, bool may_ask_name = true) {
        if (may_ask_name && GetCurrentThreadId() == main_thread_) return cut(describe_object(obj), kMaxCallText);
        void* type = api_.class_get_type(api_.object_get_class(obj));
        return kind(type) == kString ? cut(string_text(obj), kMaxCallText) : type_name(type);
    }

    LogEntry::Value decode(void* type, const void* data) {
        if (by_reference(type)) data = load<void*>(data);
        if (!data) return {"", "null", nullptr};
        if (is_pointer(kind(type))) return {"", hex(load<std::uintptr_t>(data)), nullptr};
        if (is_value(type)) return {"", format_value(api_.class_from_type(type), data), nullptr};
        void* obj = load<void*>(data);
        if (!obj) return {"", "null", nullptr};
        if (kind(type) == kString) return {"", "\"" + brief(obj) + "\"", make_ref(obj)};
        return {"", brief(obj), make_ref(obj)};
    }

    ParamInfo::Pass pass_of(void* type) {
        if (!by_reference(type)) return ParamInfo::ByValue;
        constexpr std::uint32_t kIn = 1, kOut = 2;
        const std::uint32_t attributes = engine_->type_attributes(type) & (kIn | kOut);
        return attributes == kIn ? ParamInfo::In : attributes == kOut ? ParamInfo::Out : ParamInfo::Ref;
    }

    MethodInfo describe_method(void* m) {
        MethodInfo info;
        info.handle = m;
        info.has_code = engine_->has_code(m);
        info.address = engine_->known_code(m);
        info.name = str(api_.method_get_name(m));
        info.return_type = type_name(api_.method_get_return_type(m));
        info.is_static = (api_.method_get_flags(m, nullptr) & kStatic) != 0;
        const std::uint32_t n = api_.method_get_param_count(m);
        for (std::uint32_t i = 0; i < n; ++i)
            info.params.push_back({str(api_.method_get_param_name(m, i)), type_name(api_.method_get_param(m, i)), pass_of(api_.method_get_param(m, i))});
        return info;
    }

    // ---- metadata ----
    ClassInfo describe(void* cls) {
        return {cls, str(api_.class_get_namespace(cls)), str(api_.class_get_name(cls)),
                str(api_.image_get_name(api_.class_get_image(cls)))};
    }

    std::vector<FieldInfo> fields(void* cls) {
        std::vector<FieldInfo> out;
        void* iter = nullptr;
        while (void* f = api_.class_get_fields(cls, &iter)) out.push_back(describe_field(f));
        return out;
    }

    FieldInfo describe_field(void* f) {
        const int flags = api_.field_get_flags(f);
        return {f, str(api_.field_get_name(f)), type_name(api_.field_get_type(f)),
                static_cast<std::uint32_t>(api_.field_get_offset(f)), (flags & kStatic) != 0, (flags & kLiteral) != 0};
    }

    std::string type_name(void* type) {
        char* raw = type ? api_.type_get_name(type) : nullptr;  // caller owns the buffer
        std::string name = str(raw);
        if (raw) api_.free(raw);
        return name;
    }

    int kind(void* type) { return api_.type_get_type(type); }
    bool is_pointer(int k) { return k == kPtr || k == kFnPtr; }
    bool is_value(void* type) { return is_pointer(kind(type)) || api_.class_is_valuetype(api_.class_from_type(type)); }
    size_t value_size(void* cls) {
        std::uint32_t align = 0;
        return static_cast<size_t>(std::max(0, api_.class_value_size(cls, &align)));
    }

    bool derives_from_unity_object(void* cls) { return derives_from(cls, "Object"); }

    void* find_class(const char* ns, const char* name) {
        for (void* image : engine_->images()) {
            if (!str(api_.image_get_name(image)).starts_with("UnityEngine")) continue;
            const size_t n = api_.image_get_class_count(image);
            for (size_t j = 0; j < n; ++j) {
                void* cls = api_.image_get_class(image, j);
                if (cls && str(api_.class_get_name(cls)) == name && str(api_.class_get_namespace(cls)) == ns) return cls;
            }
        }
        return nullptr;
    }

    // ---- properties and components ----
    static void fail(Property& p, std::string why) {
        p.read = p.failed = true;
        p.row.text = why.substr(0, why.find_first_of("\r\n"));
        p.row.ref.reset();
        p.row.writable = false;
        p.row.accepts = nullptr;
    }

    void read(void* obj, Property& p) {
        void* m = p.getter;
        if (api_.method_get_flags(m, nullptr) & kVirtual) m = api_.object_get_virtual_method(obj, m);
        if (!m || !engine_->has_code(m)) return fail(p, tr("This method has no executable code", "该方法没有可执行的代码"));
        void* exc = nullptr;
        void* result = api_.runtime_invoke(m, obj, nullptr, &exc);
        if (exc) return fail(p, exception_text(exc));
        void* type = api_.method_get_return_type(m);
        const bool value = is_value(type);
        p.read = true;
        p.failed = false;
        if (value && !result) {  // an empty Nullable
            p.row.text = "null";
            p.row.writable = false;
            return;
        }
        std::vector<std::uint8_t> nullable;
        if (value && api_.object_get_class(result) != api_.class_from_type(type)) {  // a Nullable is boxed as its content
            nullable = pack_nullable(api_.class_from_type(type), result);
            p.row = make_row(std::move(p.row.field), nullable.data(), type, !p.setter);
            return;
        }
        // References are read through a pointer to them, as if from a field.
        p.row = make_row(std::move(p.row.field), static_cast<const std::uint8_t*>(value ? api_.object_unbox(result) : &result), type, !p.setter);
    }

    // The struct behind `int?`: a flag and the value, in an order that depends on the version.
    std::vector<std::uint8_t> pack_nullable(void* cls, void* boxed) {
        std::vector<std::uint8_t> out(std::max<size_t>(16, value_size(cls)));
        void* const content = api_.object_get_class(boxed);
        for (void* f : struct_fields(cls)) {
            auto* at = out.data() + api_.field_get_offset(f) - kObjectHeader;
            if (str(api_.field_get_name(f)) == "value")
                std::memcpy(at, api_.object_unbox(boxed), value_size(content));
            else *at = 1;
        }
        return out;
    }

    // Everything with a getter, without those whose value is a field that is listed anyway.
    const std::vector<Property>& properties_of(void* cls) {
        const auto [it, fresh] = properties_.try_emplace(cls);
        if (!fresh) return it->second;
        std::vector<Property> rest;
        std::vector<std::string> seen;
        for (void* c = cls; c; c = api_.class_get_parent(c)) {
            const std::string space = str(api_.class_get_namespace(c)), owner = str(api_.class_get_name(c));
            std::vector<std::string> backed;
            for (const auto& f : fields(c)) backed.push_back(f.name);
            std::vector<std::pair<std::string, void*>> setters;
            void* iter = nullptr;
            while (void* m = api_.class_get_methods(c, &iter))
                if (const std::string name = str(api_.method_get_name(m)); name.starts_with("set_") && api_.method_get_param_count(m) == 1)
                    setters.emplace_back(name.substr(4), m);
                else if (name == "SetActive" && is_unity_class(c, "GameObject") && api_.method_get_param_count(m) == 1)
                    setters.emplace_back("activeSelf", m);
            iter = nullptr;
            while (void* m = api_.class_get_methods(c, &iter)) {
                std::string name = str(api_.method_get_name(m));
                if (!name.starts_with("get_") || (api_.method_get_flags(m, nullptr) & kStatic) || api_.method_get_param_count(m)) continue;
                name.erase(0, 4);
                if (std::find(seen.begin(), seen.end(), name) != seen.end()) continue;  // overridden
                seen.push_back(name);
                void* type = api_.method_get_return_type(m);
                if (by_reference(type) || is_pointer(kind(type)) || std::find(backed.begin(), backed.end(), "<" + name + ">k__BackingField") != backed.end()) continue;
                Property p;
                p.row.field.name = name;
                p.row.field.type = type_name(type);
                p.getter = m;
                for (const auto& [n, setter] : setters)
                    if (n == name && type_name(api_.method_get_param(setter, 0)) == p.row.field.type) p.setter = setter;
                p.automatic = space == "UnityEngine" && is_harmless(owner, name);
                (p.automatic ? it->second : rest).push_back(std::move(p));
            }
        }
        it->second.insert(it->second.end(), std::make_move_iterator(rest.begin()), std::make_move_iterator(rest.end()));
        return it->second;
    }

    // Unity objects keep a pointer to the engine's half, which is cleared when they are destroyed.
    bool is_destroyed(void* obj) {
        const int at = engine_pointer(api_.object_get_class(obj));
        return at >= 0 && !load<void*>(static_cast<const std::uint8_t*>(obj) + at);
    }

    // Where that pointer is, or -1 if this is no Unity class.
    int engine_pointer(void* cls) {
        const auto [it, fresh] = engine_pointers_.try_emplace(cls, -1);
        for (void* c = fresh ? cls : nullptr; c; c = api_.class_get_parent(c))
            if (is_unity_class(c, "Object"))
                for (const auto& f : fields(c))
                    if (f.name == "m_CachedPtr") it->second = static_cast<int>(f.offset);
        return it->second;
    }

    std::vector<Component> components(void* object, std::string& error) {
        if (!components_searched_) {
            components_searched_ = true;
            component_class_ = find_class("UnityEngine", "Component");
            void* cls = find_class("UnityEngine", "GameObject");
            void* iter = nullptr;
            while (void* m = cls ? api_.class_get_methods(cls, &iter) : nullptr) {
                const std::string name = str(api_.method_get_name(m));
                const std::uint32_t n = api_.method_get_param_count(m);
                if (!n || !engine_->has_code(m) || type_name(api_.method_get_param(m, 0)) != "System.Type") continue;
                if (name == "GetComponents" && n == 1) get_components_ = m;
                // All variants end up here, so this one is left when the game does not use the plain one.
                if (name == "GetComponentsInternal" && n == 6 && type_name(api_.method_get_param(m, 4)) == "System.Boolean") get_components_internal_ = m;
            }
        }
        void* const m = get_components_ ? get_components_ : get_components_internal_;
        if (!m || !component_class_) {
            error = tr("The game was built without the function that lists components", "游戏裁剪掉了列出组件的函数");
            return {};
        }
        std::uint8_t no = 0, yes = 1;
        // (type, useSearchTypeAsArrayReturnType, recursive, includeInactive, reverse, resultList)
        void* args[] = {api_.type_get_object(api_.class_get_type(component_class_)), &no, &no, &yes, &no, nullptr};
        void* exc = nullptr;
        void* array = api_.runtime_invoke(m, object, args, &exc);
        if (exc || !array) {
            error = exc ? exception_text(exc) : tr("No result", "没有结果");
            return {};
        }
        std::vector<Component> out;
        auto** items = reinterpret_cast<void**>(static_cast<std::uint8_t*>(array) + kArrayHeader);
        for (std::uint32_t i = 0, n = api_.array_length(array); i < n; ++i)
            if (items[i]) out.push_back({type_name(api_.class_get_type(api_.object_get_class(items[i]))), make_ref(items[i])});
        return out;
    }

    bool is_unity_class(void* cls, std::string_view name) {
        return str(api_.class_get_name(cls)) == name && str(api_.class_get_namespace(cls)) == "UnityEngine";
    }
    bool derives_from(void* cls, std::string_view unity_class) {
        for (; cls; cls = api_.class_get_parent(cls))
            if (is_unity_class(cls, unity_class)) return true;
        return false;
    }

    // Matches on the parameter type too: the generic overloads share both name and arity.
    void* find_method(const char* unity_class, const char* name) {
        void* cls = find_class("UnityEngine", unity_class);
        void* iter = nullptr;
        while (void* m = cls ? api_.class_get_methods(cls, &iter) : nullptr)
            if (str(api_.method_get_name(m)) == name && api_.method_get_param_count(m) == 1 &&
                type_name(api_.method_get_param(m, 0)) == "System.Type" && engine_->has_code(m))
                return m;
        return nullptr;
    }

    // ---- what the game was built without ----
    static constexpr const char* kImageConversion = "UnityEngine.ImageConversion";
    static constexpr const char* kCollider = "UnityEngine.Collider";
    static inline char left_out_class_, left_out_method_, left_out_surface_;  // only their addresses matter

    static std::string is_left_out() { return tr("The game was built without this", "游戏编译时去掉了它"); }

    // Null if the engine cannot do it either.
    void* load_image(bool* spans = nullptr) {
        if (void* f = engine_->engine_function("UnityEngine.ImageConversion::LoadImage")) return f;
        if (spans) *spans = true;
        return engine_->engine_function("UnityEngine.ImageConversion::LoadImage_Injected");
    }

    // Collider.sharedMaterial can often be read but not set. Nothing else makes a new object slide or bounce.
    void* surface_setter(bool* native = nullptr) {
        if (void* f = engine_->engine_function("UnityEngine.Collider::set_sharedMaterial")) return f;
        if (native) *native = true;  // newer versions of Unity take the engine's halves of both
        return engine_->engine_function("UnityEngine.Collider::set_sharedMaterial_Injected");
    }
    void* surface_class() {
        void* cls = find_class("UnityEngine", "PhysicsMaterial");
        return cls ? cls : find_class("UnityEngine", "PhysicMaterial");  // its name before Unity 6
    }

    std::vector<MethodInfo> left_out_surface(const ClassInfo& cls) {
        for (const auto& m : methods(cls))
            if (m.name == "set_sharedMaterial" && m.has_code) return {};
        void* surface = surface_class();
        if (!surface || !surface_setter()) return {};
        MethodInfo set;
        set.handle = &left_out_surface_;
        set.has_code = true;
        set.name = "set_sharedMaterial";
        set.return_type = "System.Void";
        set.params = {{"value", describe(surface).full_name()}};
        return {set};
    }

    bool surface_argument(const std::vector<Value>& args, std::string& error) {
        if (args.size() == 1 && args[0].kind == Value::Kind::Null) return true;
        void* value = args.size() == 1 && args[0].kind == Value::Kind::Object ? target(args[0].object) : nullptr;
        void* cls = surface_class();
        if (value && cls && api_.class_is_assignable_from(cls, api_.object_get_class(value))) return true;
        return error = std::string("value: ") + tr("Cannot convert to ", "无法转换为 ") + "UnityEngine.PhysicsMaterial", false;
    }

    CallResult set_surface(const ObjectPtr& object, const std::vector<Value>& args) {
        std::string error;
        if (!surface_argument(args, error)) return {error, {}};
        bool native = false;
        void* function = surface_setter(&native);
        void* self = target(object);
        void* value = args[0].kind == Value::Kind::Object ? target(args[0].object) : nullptr;
        if (!function || !self) return {tr("A live instance is required", "需要一个存活的实例"), {}};
        const auto half = [this](void* o) {
            const int at = engine_pointer(api_.object_get_class(o));
            return at >= 0 ? load<void*>(static_cast<const std::uint8_t*>(o) + at) : nullptr;
        };
        void *const own = half(self), *const other = value ? half(value) : nullptr;
        if (!own || (value && !other)) return {tr("This object was destroyed", "这个对象已被销毁"), {}};
        if (!set_guarded(function, native ? own : self, native ? other : value)) return {tr("The engine could not run it", "引擎无法执行它"), {}};
        return {};
    }

    // An array that the game has, or a new one for a text or a list.
    bool picture_bytes(const Value& given, Converted& c) {
        void* number = api_.class_from_name(api_.get_corlib(), "System", "Byte");
        void* empty = number ? api_.array_new(number, 0) : nullptr;
        if (empty && given.kind != Value::Kind::Null && convert(api_.class_get_type(api_.object_get_class(empty)), given, c)) return true;
        if (c.error.empty()) c.error = std::string(tr("Cannot convert to ", "无法转换为 ")) + "System.Byte[]";
        return false;
    }

    bool picture_arguments(const std::vector<Value>& args, std::string& error) {
        void* texture = args[0].kind == Value::Kind::Object ? target(args[0].object) : nullptr;
        void* cls = find_class("UnityEngine", "Texture2D");
        if (!texture || !cls || !api_.class_is_assignable_from(cls, api_.object_get_class(texture))) return error = std::string("tex: ") + tr("Cannot convert to ", "无法转换为 ") + "UnityEngine.Texture2D", false;
        Converted bytes;
        if (!picture_bytes(args[1], bytes)) return error = "data: " + bytes.error, false;
        if (args.size() > 2 && args[2].kind != Value::Kind::Bool) return error = std::string("markNonReadable: ") + tr("Cannot convert to ", "无法转换为 ") + "System.Boolean", false;
        return true;
    }

    CallResult load_picture(const std::vector<Value>& args) {
        std::string error;
        if (args.size() < 2 || !picture_arguments(args, error)) return {error, {}};
        bool spans = false, loaded = false;
        void* function = load_image(&spans);
        void* texture = target(args[0].object);
        Converted given;  // keeps a new array alive
        if (!picture_bytes(args[1], given)) return {"data: " + given.error, {}};
        void* array = given.object;
        const int at = engine_pointer(api_.object_get_class(texture));
        void* native = at >= 0 ? load<void*>(static_cast<const std::uint8_t*>(texture) + at) : nullptr;
        if (!native) return {tr("This object was destroyed", "这个对象已被销毁"), {}};
        const Span bytes{static_cast<std::uint8_t*>(array) + kArrayHeader, static_cast<std::int32_t>(api_.array_length(array))};
        if (!load_image_guarded(function, spans, texture, native, array, bytes, args.size() > 2 && args[2].truth, loaded)) return {tr("The engine could not run it", "引擎无法执行它"), {}};
        return {{}, Value::of(loaded)};
    }

    // ---- objects ----
    ObjectPtr make_ref(void* obj) { return std::make_shared<GcRef>(api_.gchandle_new_weakref(obj, false), obj, bin_); }
    void* target(const ObjectPtr& ref) {
        return ref ? api_.gchandle_get_target(static_cast<GcRef&>(*ref).handle) : nullptr;
    }

    std::string string_text(void* s) { return to_utf8(api_.string_chars(s), api_.string_length(s)); }

    std::string exception_text(void* exc) {
        char buffer[1024] = {};
        api_.format_exception(exc, buffer, sizeof(buffer) - 1);
        return buffer;
    }

    std::string describe_object(void* obj) {
        void* cls = api_.object_get_class(obj);
        void* type = api_.class_get_type(cls);
        if (kind(type) == kString) return string_text(obj);
        if (kind(type) == kSzArray) return type_name(type) + " (" + number(api_.array_length(obj)) + ")";
        std::string text = type_name(type);
        if (derives_from_unity_object(cls)) {
            // Object.name throws for destroyed objects, which is worth showing.
            void* unity = find_unity_name();
            void* exc = nullptr;
            void* name = unity ? api_.runtime_invoke(unity, obj, nullptr, &exc) : nullptr;
            if (exc) text += tr(" (destroyed)", " (已销毁)");
            else if (name) text = string_text(name) + " : " + text;
        }
        return text;
    }

    void* find_unity_name() {
        if (!unity_name_) {
            void* iter = nullptr;
            void* cls = find_class("UnityEngine", "Object");
            while (void* m = cls ? api_.class_get_methods(cls, &iter) : nullptr)
                if (str(api_.method_get_name(m)) == "get_name") unity_name_ = m;
        }
        return unity_name_;
    }

    // ---- values ----
    std::vector<std::uint8_t> read_static(void* field) {
        void* type = api_.field_get_type(field);
        const bool pointer = is_pointer(kind(type)) || !is_value(type);
        std::vector<std::uint8_t> buffer(std::max<size_t>(16, pointer ? sizeof(void*) : value_size(api_.class_from_type(type))));
        api_.field_static_get_value(field, buffer.data());
        return buffer;
    }

    // Without a type, `field` is a real field. `fixed`: something else that cannot be written.
    Row make_row(FieldInfo field, const std::uint8_t* data, void* type = nullptr, bool fixed = true) {
        fixed = type ? fixed : field.is_literal;
        if (!type) type = api_.field_get_type(field.handle);
        Row row;
        if (is_value(type)) {
            row.text = is_pointer(kind(type)) ? hex(load<std::uintptr_t>(data)) : format_value(api_.class_from_type(type), data);
            std::vector<std::uint8_t> scratch;
            std::string error;
            parse(type, row.text, scratch, error);  // writable exactly when we can parse our own output
            row.writable = error.empty();
        } else if (void* obj = load<void*>(data)) {
            row.text = describe_object(obj);
            row.writable = kind(type) == kString;
            if (!row.writable) row.ref = make_ref(obj);
        } else {
            row.text = "null";
            row.writable = kind(type) == kString;
        }
        if (fixed) row.writable = false;
        else row.accepts = object_class(type);
        row.field = std::move(field);
        return row;
    }

    // Enum member names by numeric text.
    const std::unordered_map<std::string, std::string>& enum_names(void* cls) {
        std::lock_guard lock(enums_mutex_);  // monitored calls arrive on any thread
        auto [it, fresh] = enums_.try_emplace(cls);
        if (fresh) {
            void* base = api_.class_enum_basetype(cls);
            void* iter = nullptr;
            while (void* f = api_.class_get_fields(cls, &iter))
                if (api_.field_get_flags(f) & kLiteral) {
                    std::uint8_t data[16] = {};
                    api_.field_static_get_value(f, data);
                    it->second.emplace(primitive(kind(base), data).value_or("?"), str(api_.field_get_name(f)));
                }
        }
        return it->second;
    }

    static std::optional<std::string> primitive(int k, const void* p) {
        switch (k) {
            case kBool: return load<std::uint8_t>(p) ? "true" : "false";
            case kChar: case kU2: return number(load<std::uint16_t>(p));
            case kI1: return number(static_cast<int>(load<std::int8_t>(p)));
            case kU1: return number(static_cast<int>(load<std::uint8_t>(p)));
            case kI2: return number(load<std::int16_t>(p));
            case kI4: return number(load<std::int32_t>(p));
            case kU4: return number(load<std::uint32_t>(p));
            case kI8: return number(load<std::int64_t>(p));
            case kU8: return number(load<std::uint64_t>(p));
            case kR4: return number(load<float>(p));
            case kR8: return number(load<double>(p));
            case kIntPtr: case kUIntPtr: return hex(load<std::uintptr_t>(p));
            default: return std::nullopt;
        }
    }

    // Structs print as "(a, b, c)"; members we cannot edit print as "…", which parse() rejects.
    std::string format_value(void* cls, const void* data) {
        if (api_.class_is_enum(cls)) {
            const std::string v = primitive(kind(api_.class_enum_basetype(cls)), data).value_or("?");
            const auto& names = enum_names(cls);
            const auto it = names.find(v);
            return it == names.end() ? v : v + " " + it->second;
        }
        if (auto v = primitive(kind(api_.class_get_type(cls)), data)) return *v;
        std::string out;
        for (void* f : struct_fields(cls)) {
            void* type = api_.field_get_type(f);
            const auto* at = static_cast<const std::uint8_t*>(data) + api_.field_get_offset(f) - kObjectHeader;
            if (!out.empty()) out += ", ";
            out += is_value(type) && !is_pointer(kind(type)) ? format_value(api_.class_from_type(type), at) : "…";
        }
        return "(" + out + ")";
    }

    std::vector<void*> struct_fields(void* cls) {
        std::vector<void*> out;
        void* iter = nullptr;
        while (void* f = api_.class_get_fields(cls, &iter))
            if (!(api_.field_get_flags(f) & kStatic)) out.push_back(f);
        return out;
    }

    // Consumes one comma-separated token per primitive, so nested structs flatten naturally.
    bool parse_value(void* cls, std::vector<std::string_view>& tokens, std::uint8_t* out) {
        int k = kind(api_.class_get_type(cls));
        const bool is_enum = api_.class_is_enum(cls);
        if (is_enum) k = kind(api_.class_enum_basetype(cls));
        else if (!((k >= kBool && k <= kR8) || k == kIntPtr || k == kUIntPtr)) {
            const auto members = struct_fields(cls);
            if (members.empty()) return false;
            for (void* f : members) {
                void* type = api_.field_get_type(f);
                if (!is_value(type) || is_pointer(kind(type))) return false;
                if (!parse_value(api_.class_from_type(type), tokens, out + api_.field_get_offset(f) - kObjectHeader)) return false;
            }
            return true;
        }
        if (tokens.empty()) return false;
        std::string token(trim(tokens.front()));
        tokens.erase(tokens.begin());
        if (is_enum) {  // accept "15", "Ground" and our own "15 Ground"
            for (const auto& [value, name] : enum_names(cls))
                if (token == name) { token = value; break; }
            token = token.substr(0, token.find(' '));
        }
        switch (k) {
            case kBool:
                if (token != "true" && token != "false" && token != "1" && token != "0") return false;
                *out = token == "true" || token == "1";
                return true;
            case kChar: case kU2: return store<std::uint16_t>(token, out);
            case kI1: { int v; std::uint8_t t[4]; if (!store<std::int32_t>(token, t)) return false; v = load<int>(t); if (v < -128 || v > 127) return false; *out = static_cast<std::uint8_t>(v); return true; }
            case kU1: { int v; std::uint8_t t[4]; if (!store<std::int32_t>(token, t)) return false; v = load<int>(t); if (v < 0 || v > 255) return false; *out = static_cast<std::uint8_t>(v); return true; }
            case kI2: return store<std::int16_t>(token, out);
            case kI4: return store<std::int32_t>(token, out);
            case kU4: return store<std::uint32_t>(token, out);
            case kI8: return store<std::int64_t>(token, out);
            case kU8: return store<std::uint64_t>(token, out);
            case kR4: return store<float>(token, out);
            case kR8: return store<double>(token, out);
            case kIntPtr: case kUIntPtr: return store<std::uintptr_t>(token, out);
            default: return false;
        }
    }

    // Returns what the runtime expects for this type: a pointer to the value, or the reference itself.
    // `variable`: the type is a reference to a variable of the type that is wanted.
    void* parse(void* type, const Argument& from, std::vector<std::uint8_t>& buffer, std::string& error, bool variable = false) {
        const std::string& text = from.text;
        const int k = kind(type);
        if ((by_reference(type) && !variable) || is_pointer(k)) {
            error = tr("Pointers and ref/out types are not supported yet", "暂不支持指针和 ref/out 类型");
            return nullptr;
        }
        const auto refuse = [&] {
            error = tr("Cannot convert to ", "无法转换为 ") + type_name(type);
            return nullptr;
        };
        if (from.object) {
            void* obj = target(from.object);
            if (!obj) error = tr("The chosen object no longer exists", "选中的对象已被回收");
            else if (is_value(type) || !accepts(api_.class_from_type(type), from.object)) return refuse();
            return obj;
        }
        if (!is_value(type)) {
            if (text == "null") return nullptr;
            if (k == kString) return api_.string_new(text.c_str());
            error = tr("Choose an object, or null", "请选择一个对象，或填 null");
            return nullptr;
        }
        void* cls = api_.class_from_type(type);
        buffer.assign(std::max<size_t>(16, value_size(cls)), 0);
        std::string flat;
        for (const char c : text) if (c != '(' && c != ')') flat += c;
        std::vector<std::string_view> tokens;
        for (size_t start = 0;;) {
            const size_t comma = flat.find(',', start);
            tokens.push_back(std::string_view(flat).substr(start, comma - start));
            if (comma == flat.npos) break;
            start = comma + 1;
        }
        if (!parse_value(cls, tokens, buffer.data()) || !tokens.empty()) return refuse();
        return buffer.data();
    }

    Api api_;
    std::unique_ptr<Engine> engine_;
    std::shared_ptr<HandleBin> bin_ = std::make_shared<HandleBin>();
    std::unordered_map<void*, std::unordered_map<std::string, std::string>> enums_;
    std::mutex enums_mutex_;
    DWORD main_thread_ = 0;
    std::atomic<std::shared_ptr<const InstanceFilter>> filter_;  // read by monitored calls
    std::atomic<bool> filtering_{false};
    hook::Hub hub_;
    Monitor monitor_{hub_};
    std::unordered_map<Handle, Plan> plans_;  // of monitored methods; main thread only
    std::mutex stacks_mutex_;
    std::map<std::vector<const void*>, std::shared_ptr<const std::vector<std::string>>> stacks_;
    std::mutex observed_mutex_;
    std::vector<std::shared_ptr<Observed>> observed_;
    void* unity_name_ = nullptr;
    std::unordered_map<void*, std::vector<Property>> properties_;  // by class, unread
    std::unordered_map<void*, int> engine_pointers_;               // see engine_pointer()
    bool components_searched_ = false;
    void *component_class_ = nullptr, *get_components_ = nullptr, *get_components_internal_ = nullptr;
};

}  // namespace

std::unique_ptr<IRuntime> create_runtime(std::string& error) {
    if (GetModuleHandleW(L"GameAssembly.dll")) return create_il2cpp_runtime(error);
    if (auto mono = create_mono_runtime(error)) return mono;
    std::string problem;
    auto unreal = create_unreal_runtime(problem);
    if (unreal) error.clear();
    else if (!problem.empty()) error = std::move(problem);
    return unreal;
}

std::unique_ptr<IRuntime> make_managed_runtime(const Api& api, std::unique_ptr<Engine> engine) {
    return std::make_unique<ManagedRuntime>(api, std::move(engine));
}

}  // namespace lens
