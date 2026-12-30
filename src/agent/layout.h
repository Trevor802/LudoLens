#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

#include "common/json.h"

namespace lens {

// The parts of the panel that can be taken out into a window of their own.
enum class Pane { Files, Editor, Ai, Log, Console, Variables };
inline constexpr std::size_t kPanes = 6;

// How the user has arranged the panel, kept in the settings of each game. Places are parts of the game's picture and
// lengths are multiples of the font size, so that both still fit when the picture has another size.
struct Layout {
    struct Place {
        float x = 0, y = 0, w = 0, h = 0;
        bool known() const { return w > 0 && h > 0; }
        bool operator==(const Place&) const = default;
    };
    enum class Page { Inspect, Files, GameAssets, Saves };
    enum class Files { Scripts, Mods, Assets };

    Place main;  // unknown until the user has moved it, like the others
    std::array<Place, kPanes> places;
    std::array<bool, kPanes> out{};  // it has a window of its own, which also stays in view during play
    bool tacked = false;             // the main window stays in view as well
    Page page = Page::Inspect;
    Files files = Files::Scripts;
    bool ai = false, bottom = true;
    Pane bottom_pane = Pane::Log;
    float ai_width = 25, files_width = 24, bottom_height = 15;
    float widened = 0;  // by how much the main window grew for the AI, as a part of the picture
    int opacity = 85;
    bool pause = false;  // the game stands still while the panel is open

    bool is_out(Pane p) const { return out[static_cast<std::size_t>(p)]; }
    bool operator==(const Layout&) const = default;

    Json write() const {
        const Layout usual;
        Json json;
        json.kind = Json::Kind::Table;
        const auto number = [&](const char* name, float value, float normal) {
            if (value != normal) json.at(name) = of(value);
        };
        const auto flag = [&](const char* name, bool value, bool normal) {
            if (value != normal) json.at(name) = Json::of(value);
        };
        if (main.known()) json.at("main") = of(main);
        for (std::size_t i = 0; i < kPanes; ++i)
            if (places[i].known()) json.at("places").at(kNames[i]) = of(places[i]);
        for (std::size_t i = 0; i < kPanes; ++i)
            if (out[i]) json.at("pinned").at(kNames[i]) = Json::of(true);
        flag("main_pinned", tacked, usual.tacked);
        if (page != usual.page) json.at("page") = Json::of(kPages[static_cast<std::size_t>(page)]);
        if (files != usual.files) json.at("files") = Json::of(kFiles[static_cast<std::size_t>(files)]);
        flag("ai", ai, usual.ai);
        flag("bottom", bottom, usual.bottom);
        if (bottom_pane != usual.bottom_pane) json.at("bottom_pane") = Json::of(kNames[static_cast<std::size_t>(bottom_pane)]);
        number("ai_width", ai_width, usual.ai_width);
        number("files_width", files_width, usual.files_width);
        number("bottom_height", bottom_height, usual.bottom_height);
        number("widened", widened, usual.widened);
        number("opacity", static_cast<float>(opacity), static_cast<float>(usual.opacity));
        flag("pause", pause, usual.pause);
        return json;
    }

    // What is missing or makes no sense is as usual: people may edit the file.
    static Layout read(const Json* json) {
        Layout l;
        if (!json) return l;
        const auto number = [&](const char* name, float& value, float least, float most) {
            if (const Json* j = json->find(name); j && j->kind == Json::Kind::Number && std::isfinite(j->number)) value = std::clamp(static_cast<float>(j->number), least, most);
        };
        const auto flag = [&](const char* name, bool& value) {
            if (const Json* j = json->find(name); j && j->kind == Json::Kind::Bool) value = j->truth;
        };
        l.main = place(json->find("main"));
        const Json *places = json->find("places"), *pinned = json->find("pinned");
        const std::string bottom = json->text_of("bottom_pane"), files = json->text_of("files");
        for (std::size_t i = 0; i < kPanes; ++i) {
            if (places) l.places[i] = place(places->find(kNames[i]));
            const Json* on = pinned ? pinned->find(kNames[i]) : nullptr;
            l.out[i] = on && on->truth;
            if (bottom == kNames[i] && i >= static_cast<std::size_t>(Pane::Log)) l.bottom_pane = static_cast<Pane>(i);
        }
        flag("main_pinned", l.tacked);
        for (std::size_t i = 0; i < std::size(kPages); ++i)
            if (json->text_of("page") == kPages[i]) l.page = static_cast<Page>(i);
        for (std::size_t i = 0; i < std::size(kFiles); ++i)
            if (files == kFiles[i]) l.files = static_cast<Files>(i);
        flag("ai", l.ai);
        flag("bottom", l.bottom);
        if (l.is_out(Pane::Ai)) l.ai = false;
        if (l.is_out(l.bottom_pane)) l.bottom = false;
        number("ai_width", l.ai_width, 10, 200);
        number("files_width", l.files_width, 10, 200);
        number("bottom_height", l.bottom_height, 4, 200);
        number("widened", l.widened, 0, 1);
        float opacity = static_cast<float>(l.opacity);
        number("opacity", opacity, 10, 100);
        l.opacity = static_cast<int>(opacity);
        flag("pause", l.pause);
        return l;
    }

private:
    static constexpr const char* kNames[kPanes] = {"files", "editor", "ai", "log", "console", "variables"};
    static constexpr const char* kPages[] = {"inspect", "files", "game_assets", "saves"};
    static constexpr const char* kFiles[] = {"scripts", "mods", "assets"};

    static Json of(float value) {
        Json out;
        out.kind = Json::Kind::Number;
        out.number = std::round(static_cast<double>(value) * 10000) / 10000;
        return out;
    }
    static Json of(const Place& p) {
        Json out;
        out.kind = Json::Kind::List;
        for (const float v : {p.x, p.y, p.w, p.h}) out.items.push_back(of(v));
        return out;
    }
    static Place place(const Json* json) {
        if (!json || json->items.size() != 4) return {};
        float v[4];
        for (std::size_t i = 0; i < 4; ++i) {
            const Json& item = json->items[i];
            if (item.kind != Json::Kind::Number || !std::isfinite(item.number)) return {};
            v[i] = std::clamp(static_cast<float>(item.number), i < 2 ? -1.0f : 0.02f, 1.0f);
        }
        return {v[0], v[1], v[2], v[3]};
    }
};

}  // namespace lens
