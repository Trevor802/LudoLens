#pragma once
#include <map>

namespace lens {

// Which objects' calls the user wants to see. Everything is shown unless told otherwise.
// A choice about one object counts most, then the choice for its class or the nearest base class.
class InstanceFilter {
public:
    using Parent = void* (*)(void* cls);

    bool empty() const { return objects_.empty() && classes_.empty(); }
    void clear() {
        objects_.clear();
        classes_.clear();
    }

    bool shows(const void* object, void* cls, Parent parent) const {
        const auto it = objects_.find(object);
        return it != objects_.end() ? it->second.shown : shows_class(cls, parent);
    }

    void show(const void* object, void* cls, bool shown, Parent parent) {
        if (shows_class(cls, parent) == shown) objects_.erase(object);
        else objects_[object] = {shown, cls};
    }

    // Also covers derived classes and objects that are created later.
    void show_class(void* cls, bool shown, Parent parent) {
        std::erase_if(objects_, [&](const auto& o) { return derives(o.second.cls, cls, parent); });
        std::erase_if(classes_, [&](const auto& c) { return derives(c.first, cls, parent); });
        if (shows_class(cls, parent) != shown) classes_[cls] = shown;
    }

private:
    struct Choice {
        bool shown;
        void* cls;
    };

    bool shows_class(void* cls, Parent parent) const {
        if (!classes_.empty())
            for (; cls; cls = parent(cls))
                if (const auto it = classes_.find(cls); it != classes_.end()) return it->second;
        return true;
    }
    static bool derives(void* cls, void* base, Parent parent) {
        while (cls && cls != base) cls = parent(cls);
        return cls != nullptr;
    }

    std::map<const void*, Choice> objects_;
    std::map<void*, bool> classes_;
};

}  // namespace lens
