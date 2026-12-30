#include "agent/favorites.h"

#include <algorithm>
#include <map>

#include "common/settings.h"

namespace lens {

Favorites::Favorites(std::filesystem::path shared, std::filesystem::path own) : shared_(std::move(shared)), own_(std::move(own)) { load(); }

Favorites::Entry Favorites::entry_of(const ClassInfo& cls) const {
    // Which file the engine keeps a class in depends on its version.
    if (cls.image.starts_with("UnityEngine")) return {"", cls.full_name()};
    return {cls.image, cls.full_name()};
}

void Favorites::load() {
    entries_.clear();
    const Json shared = settings::read(shared_), own = settings::read(own_);
    if (!shared.find("favorites")) entries_ = {{"", "UnityEngine.GameObject"}, {"", "UnityEngine.Transform"}, {"", "UnityEngine.Camera"}};
    for (std::string& name : shared.texts_of("favorites")) entries_.push_back({"", std::move(name)});
    if (const Json* list = own.find("favorites"))
        for (const Json& e : list->items)
            if (std::string name = e.text_of("class"); !name.empty()) entries_.push_back({e.text_of("assembly"), std::move(name)});
}

bool Favorites::contains(const ClassInfo& cls) const { return std::find(entries_.begin(), entries_.end(), entry_of(cls)) != entries_.end(); }

bool Favorites::toggle(const ClassInfo& cls) {
    const Entry entry = entry_of(cls);
    const bool remove = contains(cls);
    load();  // another game may have changed the shared ones
    std::vector<Entry> changed = entries_;
    std::erase(changed, entry);
    if (!remove) changed.push_back(entry);
    Json list;
    list.kind = Json::Kind::List;
    for (const auto& e : changed) {
        if (e.image.empty() != entry.image.empty()) continue;
        Json& item = list.items.emplace_back(Json::of(e.name));
        if (e.image.empty()) continue;
        item = {};
        item.at("class") = Json::of(e.name);
        item.at("assembly") = Json::of(e.image);
    }
    // An empty shared list stays, or else the common ones would come back.
    if (!settings::update(entry.image.empty() ? shared_ : own_, [&](Json& json) { entry.image.empty() ? void(json.at("favorites") = list) : json.put("favorites", list); })) return false;
    entries_ = std::move(changed);
    return true;
}

std::vector<ClassInfo> Favorites::among(const std::vector<ClassInfo>& classes) const {
    std::map<std::string, std::vector<const ClassInfo*>> by_name;
    for (const auto& e : entries_) by_name[e.name];
    for (const auto& c : classes)
        if (const auto at = by_name.find(c.full_name()); at != by_name.end()) at->second.push_back(&c);
    std::vector<ClassInfo> out;
    for (const auto& e : entries_)
        for (const ClassInfo* c : by_name[e.name])
            if (entry_of(*c) == e) {
                out.push_back(*c);
                break;
            }
    return out;
}

}  // namespace lens
