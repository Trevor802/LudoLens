#include "agent/ai_tools.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <fstream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <tuple>

#include "agent/folder_tree.h"
#include "agent/game_pause.h"
#include "agent/main_thread.h"
#include "agent/requests.h"
#include "script/files.h"
#include "script/folders.h"

// Texts here are for the AI, so they are in English only.
namespace lens {
namespace {

namespace fs = std::filesystem;
using State = script::ScriptInfo::State;
constexpr std::size_t kLongest = 60000;  // characters in an answer
constexpr std::size_t kMostObjects = 20000;

[[noreturn]] void fail(const std::string& text) { throw std::runtime_error(text); }

const char* name_of(State s) {
    switch (s) {
        case State::Running: return "running";
        case State::Starting: return "starting";
        case State::Failed: return "failed";
        case State::Stuck: return "stuck inside the game";
        default: return "stopped";
    }
}

std::string shorten(std::string text, std::size_t most) {
    if (text.size() <= most) return text;
    while (most && (static_cast<unsigned char>(text[most]) & 0xC0) == 0x80) --most;
    text.resize(most);
    return text + "...";
}

std::string signature(const MethodInfo& m) {
    std::string out = (m.is_static ? "static " : "") + m.name + "(";
    for (const auto& p : m.params) {
        if (&p != &m.params.front()) out += ", ";
        out += p.pass == ParamInfo::Out ? "out " : p.pass == ParamInfo::Ref ? "ref " : p.pass == ParamInfo::In ? "in " : "";
        out += p.type + " " + p.name;
    }
    return out + ") : " + (m.return_type.empty() ? "void" : m.return_type) + (m.has_code ? "" : "   [cannot be called]");
}

std::string line_of(const FieldInfo& f) { return std::string(f.is_literal ? "const " : f.is_static ? "static " : "") + f.name + " : " + f.type; }

bool contains(const std::string& text, const std::string& part) { return part.empty() || match_rank(text, part) >= 0; }

}  // namespace

struct AiTools::Job {
    const Json& arguments;
    const std::atomic<bool>& stop;
    Answer& answer;  // for a picture

    std::string text(const char* name, bool needed = false) const {
        const Json* j = arguments.find(name);
        if (j && j->kind == Json::Kind::Number) return std::to_string(static_cast<long long>(j->number));
        if (j && j->kind == Json::Kind::Text) return j->text;
        if (j && j->kind != Json::Kind::Null) fail(std::string(name) + " has to be a text");
        if (needed) fail(std::string("The argument ") + name + " is missing");
        return {};
    }
    std::size_t count(const char* name, std::size_t usual, std::size_t most) const {
        const Json* j = arguments.find(name);
        if (!j || j->kind == Json::Kind::Null) return usual;
        if (j->kind != Json::Kind::Number || !(j->number >= 0)) fail(std::string(name) + " has to be a number, 0 or more");
        return j->number >= static_cast<double>(most) ? most : static_cast<std::size_t>(j->number);
    }
    bool flag(const char* name, bool usual) const {
        const Json* j = arguments.find(name);
        if (!j || j->kind == Json::Kind::Null) return usual;
        if (j->kind != Json::Kind::Bool) fail(std::string(name) + " has to be true or false");
        return j->truth;
    }
    // Waits, but not when everything is to end.
    void rest(int milliseconds) const {
        for (; milliseconds > 0 && !stop; milliseconds -= 10) Sleep(10);
        if (stop) fail("LudoLens is being removed from the game");
    }
};

// Runs work on the main thread and returns what it returns; its exceptions arrive here, too. The work may outlive the
// call, when the game hangs, so it must hold copies of what it uses.
template <class F> auto AiTools::on_main(const std::atomic<bool>& stop, F work) {
    using T = decltype(work());
    struct Result {
        std::optional<T> value;
        std::string error;
    };
    const auto dropped = std::make_shared<std::atomic<bool>>(false);
    Async<Result> job;
    job.start([self = shared_from_this(), dropped, work = std::move(work)] {
        Result r;
        if (*dropped) return r;
        try {
            r.value = work();
        } catch (const std::exception& e) {
            r.error = e.what();
        } catch (...) {
            r.error = "The game's own code failed";
        }
        return r;
    });
    Result r;
    const ULONGLONG until = GetTickCount64() + 15000;
    while (!job.take(r)) {
        const bool late = GetTickCount64() > until;
        if (late || stop) *dropped = true;
        if (stop) fail("LudoLens is being removed from the game");
        if (late) fail("The game did not answer within 15 seconds. It may be loading, or hang in a script.");
        Sleep(2);
    }
    if (!r.value) fail(r.error);
    return std::move(*r.value);
}

AiTools::Answer AiTools::run(const std::string& tool, const Json& arguments, const std::atomic<bool>& stop) {
    static const std::map<std::string, std::string (AiTools::*)(const Job&)> kTools{
        {"status", &AiTools::status}, {"window", &AiTools::window}, {"await_line", &AiTools::await_line}, {"search", &AiTools::search}, {"describe_class", &AiTools::describe_class},
        {"find_objects", &AiTools::find_objects}, {"find_assets", &AiTools::find_assets}, {"view_asset", &AiTools::view_asset}, {"hierarchy", &AiTools::hierarchy}, {"inspect", &AiTools::inspect},
        {"run_lua", &AiTools::run_lua}, {"read_log", &AiTools::read_log}, {"list_files", &AiTools::list_files},
        {"search_files", &AiTools::search_files}, {"read_file", &AiTools::read_file}, {"write_file", &AiTools::write_file},
        {"edit_file", &AiTools::edit_file}, {"create_mod", &AiTools::create_mod}, {"set_running", &AiTools::set_running}};
    const auto it = kTools.find(tool);
    if (it == kTools.end()) return {"There is no tool " + tool, true};
    try {
        Answer answer;
        std::string text = (this->*it->second)(Job{arguments, stop, answer});
        if (text.size() > kLongest) text = shorten(std::move(text), kLongest) + "\n(cut here: ask for less at a time)";
        answer.text = std::move(text);
        return answer;
    } catch (const std::exception& e) {
        return {e.what(), true};
    }
}

// ---- classes and objects ----

ClassInfo AiTools::find(const std::string& name) {
    ClassInfo cls = rt_.find_class(name);
    if (!cls.handle) fail("There is no class " + name + " loaded. Use the tool search to find its full name.");
    return cls;
}

std::string AiTools::class_name(const ClassInfo& cls) { return rt_.script_name(cls); }

// Objects are told apart by a number, which stays the same while the object lives.
std::string AiTools::number(const ObjectPtr& object) {
    std::lock_guard lock(mutex_);
    const auto [it, fresh] = numbers_.try_emplace(object->identity(), next_);
    if (fresh) ++next_;
    objects_[it->second] = object;
    const std::string text = "#" + std::to_string(it->second);
    while (objects_.size() > kMostObjects) {
        numbers_.erase(objects_.begin()->second->identity());
        objects_.erase(objects_.begin());
    }
    return text;
}

ObjectPtr AiTools::object(const std::string& number) {
    std::uint64_t n = 0;
    const char* from = number.c_str() + number.starts_with("#");
    const auto end = std::from_chars(from, number.c_str() + number.size(), n);
    std::lock_guard lock(mutex_);
    const auto it = end.ec == std::errc{} ? objects_.find(n) : objects_.end();
    if (it == objects_.end()) fail("There is no object " + number + ". Take a number that find_objects, find_assets, hierarchy or inspect has given.");
    return it->second;
}

std::string AiTools::status(const Job& job) {
    const auto names = script::game_names();
    std::string out = "Game: " + names.front() + "\nEngine: " + (rt_.features().actors ? "Unreal" : "Unity") + " (" + rt_.backend() + ")\n";
    std::string answer;
    try {
        on_main(job.stop, [] { return true; });
        answer = "yes";
    } catch (const std::exception& e) {
        answer = e.what();
    }
    if (const ObjectPtr o = requests::selected()) {
        std::string label;
        try {
            label = on_main(job.stop, [&] { return rt_.text_of(o); });
        } catch (const std::exception&) {}
        out += "Selected in the panel: " + number(o) + " " + label + "\n";
    }
    if (GamePause::paused()) out += "The game stands still, because the user has the panel open and has chosen that. To see something move, ask the user to press Insert.\n";
    out += "The game answers: " + answer + "\nLast line of the log: " + std::to_string(log_.last()) + "\n\nMods:\n";
    std::string scripts;
    bool any = false;
    for (const auto& s : host_.list()) {
        const std::string line = script::shown(s.file) + ": " + name_of(s.state) + (s.error.empty() ? "" : ", " + s.error) + "\n";
        if (!s.mod) {
            if (s.state != State::Stopped) scripts += "  scripts/" + line;
            continue;
        }
        if (!s.mod->is_for(names)) continue;
        any = true;
        out += "  " + line.substr(0, line.size() - 1);
        if (s.mod->id != s.mod->folder) out += " (id " + s.mod->id + ")";
        if (!s.blocked.empty()) out += ", cannot run: " + s.blocked;
        out += "\n";
    }
    if (!any) out += "  none for this game\n";
    if (!scripts.empty()) out += "Running scripts:\n" + scripts;
    return out;
}

std::string AiTools::window(const Job&) { return std::to_string(reinterpret_cast<std::uintptr_t>(main_thread::game_window())) + " " + std::to_string(log_.last()); }

std::string AiTools::await_line(const Job& job) {
    const std::uint64_t after = job.count("after", 0, static_cast<std::size_t>(-1) / 2);
    const std::string text = job.text("text", true);
    for (const ULONGLONG until = GetTickCount64() + job.count("wait", 0, 30) * 1000;; job.rest(10)) {
        // Not the code itself, which the console repeats.
        for (const auto& l : log_.after(after))
            if (!l.text.starts_with("> ") && contains(l.text, text)) return "yes";
        if (GetTickCount64() >= until) return "no";
    }
}

std::string AiTools::search(const Job& job) {
    const std::string text = job.text("text", true), in = job.text("in");
    const std::size_t limit = job.count("limit", 50, 500);
    if (text.empty()) fail("Give a part of the name as text");
    return on_main(job.stop, [=, this] {
        std::string out;
        std::size_t total = 0;
        if (in == "methods") {
            const MethodHits found = rt_.find_methods({text, "", false, limit});
            for (const auto& h : found.hits) out += class_name(h.cls) + "  " + signature(h.method) + "\n";
            total = found.total;
        } else if (in == "fields") {
            const FieldHits found = rt_.find_fields({text, "", false, limit});
            for (const auto& h : found.hits) out += class_name(h.cls) + "  " + line_of(h.field) + "\n";
            total = found.total;
        } else {
            if (!in.empty() && in != "classes") fail("in has to be classes, methods or fields");
            struct Hit {
                int rank;
                std::string name;
                const ClassInfo* cls;
            };
            std::vector<Hit> hits;
            const auto classes = rt_.classes();
            for (const auto& c : classes) {
                int rank = match_rank(c.name, text);
                if (rank < 0 && match_rank(c.full_name(), text) >= 0) rank = 3;
                if (rank >= 0) hits.push_back({rank, c.full_name(), &c});
            }
            std::sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) { return std::tie(a.rank, a.name) < std::tie(b.rank, b.name); });
            total = hits.size();
            if (hits.size() > limit) hits.resize(limit);
            for (const auto& h : hits) out += class_name(*h.cls) + "   (" + h.cls->image + ")\n";
        }
        if (!total) return "Nothing found with " + text + " in its name." + (rt_.features().actors ? " Blueprint classes are only found while they are loaded." : "");
        if (total > limit) out += "(" + std::to_string(total) + " in all; only the best " + std::to_string(limit) + " are listed)\n";
        return out;
    });
}

std::string AiTools::describe_class(const Job& job) {
    const std::string name = job.text("name", true), filter = job.text("filter");
    const bool inherited = job.flag("inherited", false);
    return on_main(job.stop, [=, this] {
        const ClassInfo cls = find(name);
        const auto parent = rt_.parent_of();
        std::vector<ClassInfo> line;
        for (Handle c = cls.handle; c && line.size() < 50; c = parent(c)) line.push_back(rt_.class_info(c));
        std::string out;
        for (const auto& c : line) out += (out.empty() ? "" : " < ") + class_name(c);
        out += "\n";
        for (const auto& c : line) {
            std::string fields, methods;
            for (const auto& f : rt_.fields(c))
                if (contains(f.name, filter)) fields += "  " + line_of(f) + "\n";
            for (const auto& m : rt_.methods(c))
                if (contains(m.name, filter)) methods += "  " + signature(m) + "\n";
            for (const auto& m : rt_.left_out_methods(c))
                if (contains(m.name, filter)) methods += "  " + signature(m) + "   [cannot be hooked]\n";
            if (!fields.empty()) out += "\nFields of " + class_name(c) + ":\n" + fields;
            if (!methods.empty()) out += "\nMethods of " + class_name(c) + ":\n" + methods;
            if (!inherited) break;
        }
        if (!inherited && line.size() > 1) out += "\n(without inherited members; set inherited to true for them)\n";
        return out;
    });
}

std::string AiTools::find_objects(const Job& job) {
    const std::string name = job.text("class", true);
    const std::size_t limit = job.count("limit", 30, 1000);
    return on_main(job.stop, [=, this] {
        std::string error, out;
        const auto all = rt_.instances(find(name), error);
        if (!error.empty()) fail(error);
        out = std::to_string(all.size()) + " objects\n";
        for (std::size_t i = 0; i < all.size() && i < limit; ++i) out += number(all[i].object) + "  " + all[i].label + "   (" + class_name(rt_.class_info(all[i].cls)) + ")\n";
        if (all.size() > limit) out += "...\n";
        return out;
    });
}

std::string AiTools::find_assets(const Job& job) {
    const std::string text = job.text("text"), kind = job.text("kind");
    std::string folder = job.text("folder");
    const bool only_loaded = job.flag("loaded", false), unreal = rt_.features().actors;
    const std::size_t limit = job.count("limit", 40, 500);
    const auto& kinds = assets_->kinds();
    std::vector<std::size_t> wanted;
    std::string names;
    for (std::size_t i = 0; i < kinds.size(); ++i) {
        std::string name = kinds[i].english;
        for (char& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        names += (i ? ", " : "") + name;
        if (kind.empty() || match_rank(name, kind) == 0) wanted.push_back(i);
    }
    if (wanted.empty()) fail("There is no kind " + kind + " in this game. It has " + names + ".");
    if (!folder.empty()) {
        if (!unreal) fail("Unity does not keep the folders of assets, so leave out folder");
        while (folder.ends_with('/')) folder.pop_back();
        if (!folder.empty() && !folder.starts_with('/')) folder.insert(0, "/");
    }
    const std::string within = FolderTree::key_of(folder);
    std::vector<std::string> words;
    std::istringstream split(text);
    for (std::string w; split >> w;) words.push_back(w);

    struct Hit {
        int rank;
        GameAsset asset;
    };
    std::vector<Hit> hits;
    std::map<std::pair<std::string, std::string>, int> same;  // Unity: how many share a class and a name
    std::string errors;
    std::size_t total = 0;
    bool whole = true;
    {
        std::lock_guard one(listing_);
        const ULONGLONG until = GetTickCount64() + 40000;
        for (const std::size_t k : wanted) {
            for (bool restart = true;; restart = false) {  // the work is spread over several frames
                AssetPart part = on_main(job.stop, [assets = assets_, k, restart] { return assets->list(k, restart); });
                total += part.assets.size();
                for (auto& a : part.assets) {
                    if (!unreal) ++same[{a.cls, a.name}];
                    if (only_loaded && !a.object) continue;
                    if (!folder.empty() && !FolderTree::within(FolderTree::key_of(FolderTree::folder_of(a.path)), within)) continue;
                    // First what has the text in its name just so, then all words in the name, then in the path.
                    int rank = words.empty() ? 0 : match_rank(a.name, text);
                    if (rank < 0) {
                        const auto all_in = [&](const std::string& s) { return std::all_of(words.begin(), words.end(), [&](const std::string& w) { return match_rank(s, w) >= 0; }); };
                        rank = all_in(a.name) ? 3 : all_in(a.path) ? 4 : -1;
                    }
                    if (rank >= 0) hits.push_back({rank, std::move(a)});
                }
                if (!part.error.empty()) errors += std::string(kinds[k].english) + ": " + part.error + "\n";
                if (part.done) break;
                if (GetTickCount64() > until) {
                    whole = false;
                    break;
                }
            }
            if (!whole) break;
        }
    }
    const std::size_t found = hits.size(), shown = std::min(limit, found);
    // Of equal ones those that are loaded.
    const auto order = [](const Hit& h) { return std::tuple(h.rank, !h.asset.object, std::string_view(h.asset.name), std::string_view(h.asset.path)); };
    std::partial_sort(hits.begin(), hits.begin() + static_cast<std::ptrdiff_t>(shown), hits.end(), [&](const Hit& a, const Hit& b) { return order(a) < order(b); });
    std::string out = errors;
    if (!whole) out += "This took too long, so not everything was searched. Give a kind.\n";
    if (!found) {
        out += "None of " + std::to_string(total) + " assets fits.";
        if (!unreal) out += " Unity only has those that are loaded now; others may come with another level.";
        return out + "\n";
    }
    out += std::to_string(found) + " assets" + (shown < found ? ", the best " + std::to_string(shown) + " are listed; ask for more words or a higher limit" : "") + "\n";
    bool twins = false;
    for (std::size_t i = 0; i < shown; ++i) {
        const GameAsset& a = hits[i].asset;
        out += (a.object ? number(a.object) : "not loaded") + "  " + (a.name.empty() ? "(no name)" : a.name) + (a.type.empty() ? "" : "   (" + a.type + ")");
        if (const auto it = same.find({a.cls, a.name}); it != same.end() && it->second > 1) out += "   one of " + std::to_string(it->second) + " with this name", twins = true;
        out += "\n    " + lua_code(a) + "\n";
    }
    if (twins)
        out += "Where several have the same name, that Lua gives any of them. Tell them apart with view_asset and give find() more to go by, such as find(class, name, {width = 512, height = 512}), "
               "or take all of them with all(class, name). The order and the numbers here are different after the next start.\n";
    return out;
}

std::string AiTools::view_asset(const Job& job) {
    constexpr unsigned kMost = 1024, kLeast = 256;  // pixels along the longer side
    constexpr int kGround = 128;                    // the grey behind transparent parts
    const std::string name = job.text("asset", true);
    struct Seen {
        std::string text;
        ObjectPtr object;
        bool wait = false;
        AssetPicture picture;
    };
    std::lock_guard one(viewing_);
    Seen seen = on_main(job.stop, [=, this] {
        Seen s;
        GameAsset a;
        if (name.starts_with("/")) {
            std::string error;
            a = assets_->load(name, error);
            if (!a.object) fail(error);
        } else a.object = object(name);
        const AssetDetails details = assets_->details(a.object);
        if (!details.alive) fail(name + " does not exist any more");
        s.text = number(a.object) + "  " + rt_.text_of(a.object) + "\n";
        for (const auto& [what, value] : details.facts) s.text += what + ": " + value + "\n";
        s.object = a.object;
        s.wait = assets_->full_detail(a.object, true);
        return s;
    });
    if (seen.wait) job.rest(500);
    seen.picture = on_main(job.stop, [assets = assets_, object = seen.object, wait = seen.wait] {
        AssetPicture p = assets->picture(object, kMost, false);
        if (wait) assets->full_detail(object, false);
        return p;
    });
    AssetPicture& p = seen.picture;
    if (p.pixels.empty() || p.pixels.size() != std::size_t{4} * p.width * p.height) fail(seen.text + "There is no picture: " + (p.error.empty() ? "the engine gave none" : p.error));
    if (!p.from.empty()) seen.text += "The picture is its texture " + p.from + "\n";
    const bool solid = all_clear(p);
    bool clear = false;
    // Tiny ones are hard to make out.
    const unsigned times = std::max(1u, kLeast / std::max(p.width, p.height));
    Answer& out = job.answer;
    out.width = p.width * times, out.height = p.height * times;
    out.pixels.reserve(std::size_t{3} * out.width * out.height);
    for (unsigned y = 0; y < out.height; ++y)
        for (unsigned x = 0; x < out.width; ++x) {
            const std::uint8_t* c = p.pixels.data() + 4 * (std::size_t{y / times} * p.width + x / times);
            const int alpha = solid ? 255 : c[3];
            clear |= alpha < 255;
            for (const int i : {2, 1, 0}) out.pixels += static_cast<char>((c[i] * alpha + kGround * (255 - alpha)) / 255);
        }
    if (times > 1) seen.text += "Shown " + std::to_string(times) + " times as large\n";
    if (clear) seen.text += "Transparent parts are shown in grey\n";
    return seen.text;
}

std::string AiTools::hierarchy(const Job& job) {
    const std::string search = job.text("search"), under = job.text("under");
    const std::size_t limit = job.count("limit", 200, 2000);
    if (!search.empty() && !under.empty()) fail("Give either search or under");
    std::lock_guard one(walk_);
    SceneRequest request;
    request.revision = ++revision_;
    request.rescan = true;
    request.search = search;
    ObjectPtr top;
    if (!under.empty()) {
        const auto path = on_main(job.stop, [=, this] { return tree_.path_to(object(under)); });
        if (path.empty()) fail(under + " is not in the hierarchy");
        for (const auto& o : path) request.open.insert(o->identity());
        top = path.back();
    }
    SceneTree tree;
    for (const ULONGLONG until = GetTickCount64() + 20000;;) {  // the work is spread over several frames
        tree = on_main(job.stop, [=, this] { return tree_.walk(request); });
        if (tree.done || !tree.error.empty()) break;
        request.rescan = false;
        if (GetTickCount64() > until) fail("Reading the hierarchy takes too long");
        job.rest(10);
    }
    if (!tree.error.empty()) fail(tree.error);
    std::string out;
    std::size_t listed = 0;
    int base = 0;
    bool inside = !top;
    for (const auto& r : tree.rows) {
        if (top && r.object && r.object->identity() == top->identity()) inside = true, base = r.depth;
        else if (top && inside && r.depth <= base) break;
        if (!inside) continue;
        if (listed++ >= limit) {
            out += "...\n";
            break;
        }
        out += std::string(static_cast<std::size_t>(r.depth - base) * 2, ' ') + (r.object ? number(r.object) + "  " : "") + r.name;
        if (r.object && !r.active) out += "  [off]";
        if (r.children && !r.open) out += "  (" + std::to_string(r.children) + " inside)";
        out += "\n";
    }
    if (tree.cut) out += "(there are more matches than are listed)\n";
    return out.empty() ? "Nothing found" : out;
}

std::string AiTools::inspect(const Job& job) {
    const ObjectPtr o = object(job.text("object", true));
    const std::size_t first = job.count("first", 0, 1u << 30);
    const std::string filter = job.text("filter");
    return on_main(job.stop, [=, this] {
        const ObjectView view = rt_.inspect(o, first);
        if (!view.alive) fail("This object is gone");
        std::string out = number(o) + "  " + view.label + "\nClass: " + class_name(view.cls) + "\n";
        if (view.destroyed) out += "The engine has destroyed it; only its fields are left.\n";
        const auto add = [&](const Row& r) {
            if (contains(r.field.name, filter)) out += "  " + line_of(r.field) + " = " + shorten(r.text, 300) + (r.ref ? "   " + number(r.ref) : "") + "\n";
        };
        if (view.array) out += "Elements: " + std::to_string(view.elements) + ", from number " + std::to_string(view.first) + "\n";
        else if (std::any_of(view.rows.begin(), view.rows.end(), [&](const Row& r) { return contains(r.field.name, filter); })) out += "Fields:\n";
        for (const auto& r : view.rows) add(r);
        std::string unread;
        bool title = false;
        for (const auto& p : view.properties) {
            if (!p.read) {
                if (contains(p.row.field.name, filter)) unread += (unread.empty() ? "" : ", ") + p.row.field.name;
                continue;
            }
            if (!std::exchange(title, true)) out += "Properties:\n";
            add(p.row);
        }
        if (!unread.empty()) out += "Properties that were not read, as that runs code of the game: " + unread + "\n";
        if (!view.components.empty()) out += "Components:\n";
        for (const auto& c : view.components) out += "  " + (c.object ? number(c.object) + "  " : "") + c.type + (c.name.empty() ? "" : "  " + c.name) + "\n";
        if (!view.components_error.empty()) out += "Components could not be read: " + view.components_error + "\n";
        return out;
    });
}

// ---- running code ----

std::string AiTools::log_since(std::uint64_t number, const std::string& but) {
    std::string out;
    for (const auto& l : log_.after(number)) {
        if (l.source == LogSource::Script && l.text == but) continue;
        out += (l.kind == LogKind::Error ? "ERROR " : l.kind == LogKind::Warning ? "WARNING " : "") + l.text + "\n";
    }
    return out;
}

std::string AiTools::run_lua(const Job& job) {
    const std::string code = job.text("code", true);
    const std::size_t seconds = std::max<std::size_t>(1, job.count("seconds", 10, 60));
    std::lock_guard one(console_);
    if (host_.console().state == State::Stuck) fail("The console is stuck inside the game. Only starting the game again helps.");
    const std::uint64_t from = log_.last();
    const auto done = std::make_shared<std::atomic<bool>>(false);
    host_.evaluate(code, [done] { *done = true; });
    for (const ULONGLONG until = GetTickCount64() + seconds * 1000; !*done; job.rest(10)) {
        if (GetTickCount64() < until) continue;
        host_.reset_console();
        for (int i = 0; i < 300 && host_.console().state != State::Stopped; ++i) job.rest(10);
        fail("The code did not end within " + std::to_string(seconds) + " seconds, so the console was reset: its variables, hooks and timers are gone. It wrote:\n" + log_since(from, "> " + code));
    }
    // Only what the console wrote; the rest is for read_log.
    std::string out;
    bool failed = false;
    for (const auto& l : log_.after(from)) {
        if (l.source != LogSource::Script || !l.text.starts_with("[console] ")) continue;
        failed |= l.kind == LogKind::Error;
        out += (l.kind == LogKind::Error ? "ERROR " : l.kind == LogKind::Warning ? "WARNING " : "") + l.text.substr(10) + "\n";
    }
    if (failed) fail(out);
    return out.empty() ? "Done; it wrote nothing" : out;
}

std::string AiTools::read_log(const Job& job) {
    const std::uint64_t after = job.count("after", 0, static_cast<std::size_t>(-1) / 2);
    const std::size_t limit = std::max<std::size_t>(1, job.count("limit", 100, 1000)), wait = job.count("wait", 0, 30);
    const std::string from = job.text("from"), text = job.text("text");
    if (!from.empty() && from != "scripts" && from != "game" && from != "calls" && from != "errors") fail("from has to be scripts, game, calls or errors");
    std::vector<LogTap::Line> lines;
    std::uint64_t last = 0;
    for (const ULONGLONG until = GetTickCount64() + wait * 1000;;) {
        lines = log_.after(after);
        last = lines.empty() ? log_.last() : lines.back().number;
        std::erase_if(lines, [&](const LogTap::Line& l) {
            if (from == "errors" && l.kind != LogKind::Error) return true;
            if (from == "scripts" && l.source != LogSource::Script) return true;
            if (from == "game" && l.source != LogSource::Game) return true;
            if (from == "calls" && l.source != LogSource::Call) return true;
            return !contains(l.text, text);
        });
        if (!lines.empty() || GetTickCount64() >= until) break;
        job.rest(50);
    }
    std::string out;
    if (lines.size() > limit) {
        out = "(" + std::to_string(lines.size() - limit) + " older lines left out)\n";
        lines.erase(lines.begin(), lines.end() - static_cast<std::ptrdiff_t>(limit));
    }
    for (const auto& l : lines) out += std::to_string(l.number) + "  " + (l.kind == LogKind::Error ? "ERROR " : l.kind == LogKind::Warning ? "WARNING " : "") + shorten(l.text, 2000) + "\n";
    return (out.empty() ? "Nothing new\n" : out) + "(to go on from here: after = " + std::to_string(last) + ")";
}

// ---- files ----

// Paths begin with one of the folders of LudoLens, and never lead out of them.
AiTools::Place AiTools::place(const std::string& path, bool write) {
    std::string name = path;
    std::replace(name.begin(), name.end(), '\\', '/');
    while (name.ends_with('/')) name.pop_back();
    std::vector<std::string> parts;
    std::istringstream in(name);
    for (std::string part; std::getline(in, part, '/');) {
        if (!script::is_file_name(part) || part == "." || part == "..") fail("This is not a path that can be used here: " + path);
        parts.push_back(part);
    }
    if (parts.empty() || (parts[0] != "mods" && parts[0] != "scripts" && parts[0] != "assets" && parts[0] != "docs"))
        fail("Paths begin with mods/, scripts/, assets/ or docs/");
    if (write) {
        const std::string kind = parts.back().substr(std::min(parts.back().size(), parts.back().rfind('.')));
        if (!(parts[0] == "mods" && parts.size() >= 3) && !(parts[0] == "scripts" && parts.size() >= 2))
            fail("Only scripts, scripts/<folder>/<file>, and files of a mod, mods/<name of the mod>/<file>, can be written. Make a mod with create_mod.");
        if (kind != ".lua" && kind != ".json" && kind != ".txt" && kind != ".md") fail("Only .lua, .json, .txt and .md files can be written");
        std::error_code ignored;
        if (parts[0] == "mods" && !fs::is_directory(host_.mods_folder() / script::from_utf8(parts[1]), ignored)) fail("There is no mod " + parts[1] + ". Make it with create_mod.");
    }
    fs::path at = parts[0] == "mods" ? host_.mods_folder() : parts[0] == "scripts" ? host_.folder() : parts[0] == "assets" ? script::assets_beside(host_.folder())
                                                                                                                              : host_.folder().parent_path() / "docs";
    std::string rest;
    for (std::size_t i = 1; i < parts.size(); ++i) at /= script::from_utf8(parts[i]), rest += (i > 1 ? "/" : "") + parts[i];
    // A link inside could lead anywhere.
    std::error_code error;
    const fs::path root = fs::weakly_canonical(parts[0] == "mods" ? host_.mods_folder() : host_.folder().parent_path(), error);
    const fs::path real = fs::weakly_canonical(at, error);
    if (error || std::mismatch(root.begin(), root.end(), real.begin(), real.end()).first != root.end()) fail("This path leads out of the folders of LudoLens: " + path);
    return {at, name, parts[0] == "scripts" ? rest : "../mods/" + rest};
}

std::string AiTools::list_files(const Job& job) {
    const std::string folder = job.text("folder");
    if (folder.empty()) return "mods/\nscripts/\nassets/\ndocs/";
    const Place at = place(folder, false);
    std::error_code error;
    if (!fs::is_directory(at.path, error)) fail("There is no folder " + at.name);
    std::vector<std::string> files;
    for (fs::recursive_directory_iterator it(at.path, error), end; !error && it != end; it.increment(error)) {
        std::error_code ignored;
        if (!it->is_regular_file(ignored) || it->path().filename() == ".shipped") continue;
        files.push_back(at.name + "/" + script::slashed(it->path().lexically_relative(at.path)) + "   " + std::to_string(it->file_size(ignored)) + " bytes");
        if (files.size() >= 2000) break;
    }
    std::sort(files.begin(), files.end());
    std::string out;
    for (const auto& f : files) out += f + "\n";
    return out.empty() ? "The folder is empty" : out;
}

std::string AiTools::search_files(const Job& job) {
    const std::string text = job.text("text", true), folder = job.text("folder");
    const std::size_t limit = std::max<std::size_t>(1, job.count("limit", 60, 500));
    if (text.empty()) fail("Give the text to look for");
    std::string out;
    std::size_t hits = 0;
    for (const std::string& root : folder.empty() ? std::vector<std::string>{"docs", "scripts", "mods"} : std::vector<std::string>{folder}) {
        const Place at = place(root, false);
        std::vector<fs::path> files;
        std::error_code error;
        if (fs::is_regular_file(at.path, error)) files.push_back(at.path);
        else
            for (fs::recursive_directory_iterator it(at.path, error), end; !error && it != end; it.increment(error)) {
                const std::string kind = script::utf8(it->path().extension());
                if (kind == ".lua" || kind == ".json" || kind == ".md" || kind == ".txt") files.push_back(it->path());
            }
        std::sort(files.begin(), files.end());
        const bool ascii = std::all_of(text.begin(), text.end(), [](unsigned char c) { return c < 128; });
        for (const auto& file : files) {
            // The Chinese page has the same code: every hit would come twice.
            if (ascii && file != at.path && script::utf8(file.filename()).ends_with(".zh-CN.md")) continue;
            std::string content;
            if (job.stop || fs::file_size(file, error) > 4 << 20 || !script::read_file(file, content)) continue;
            std::istringstream in(content);
            int number = 0;
            const std::string name = file == at.path ? at.name : at.name + "/" + script::slashed(file.lexically_relative(at.path));
            for (std::string line; std::getline(in, line);) {
                ++number;
                if (!contains(line, text)) continue;
                if (hits++ >= limit) return out + "(there are more; look for something longer, or in one folder)";
                out += name + ":" + std::to_string(number) + ": " + shorten(line, 300) + "\n";
            }
        }
    }
    return out.empty() ? "Not found" : out;
}

std::string AiTools::read_file(const Job& job) {
    const Place at = place(job.text("path", true), false);
    const std::size_t first = std::max<std::size_t>(1, job.count("first", 1, 1u << 30)), lines = job.count("lines", 400, 5000);
    std::string content;
    std::error_code error;
    if (!fs::is_regular_file(at.path, error)) fail("There is no file " + at.name);
    if (fs::file_size(at.path, error) > 4 << 20) fail(at.name + " is too large");
    if (!script::read_file(at.path, content)) fail(at.name + " cannot be read");
    if (content.find('\0') != content.npos) fail(at.name + " is not a text");
    std::istringstream in(content);
    std::string out;
    std::size_t number = 0, given = 0;
    for (std::string line; std::getline(in, line);) {
        if (++number < first || given >= lines || out.size() + line.size() + 1 > kLongest - 200) continue;
        if (given + first != number) continue;  // a line was too long to fit: nothing after it
        if (line.ends_with('\r')) line.pop_back();
        out += line + "\n";
        ++given;
    }
    if (first > 1 || given < number) out += "(lines " + std::to_string(first) + " to " + std::to_string(first + given - 1) + " of " + std::to_string(number) + ")";
    return out;
}

script::ScriptInfo AiTools::info(const std::string& file) {
    for (auto& s : host_.list())
        if (s.file == file) return s;
    return {};
}

std::string AiTools::mod_of(const Place& place) {
    const std::string start = place.script.substr(0, place.script.find('/', 8) + 1);  // after "../mods/"
    for (const auto& s : host_.list())
        if (s.mod && s.file.starts_with(start)) return s.file;
    return {};
}

std::string AiTools::outcome(const Job& job, const std::string& file, std::uint64_t log, int reloads, bool wanted) {
    const std::string start = "[" + script::shown(file) + "] ";
    const auto complained = [&] {
        for (const auto& l : log_.after(log))
            if (l.kind == LogKind::Error && l.text.starts_with(start)) return true;
        return false;
    };
    script::ScriptInfo now;
    bool settled = false;
    for (int i = 0; i < 1000 && !settled; ++i) {
        job.rest(10);
        now = info(file);
        if (now.state == State::Stuck) settled = true;
        else if (!wanted) settled = now.state == State::Stopped;
        else if (now.state == State::Stopped && !now.blocked.empty()) settled = true;
        else settled = now.state != State::Starting && now.state != State::Stopped && (reloads < 0 || now.reloads != reloads || complained());
    }
    if (settled && wanted) {  // what it does first often shows a mistake
        job.rest(500);
        now = info(file);
    }
    std::string out = script::shown(file) + " is " + (settled ? "" : "still ") + name_of(now.state);
    if (!now.error.empty()) out += now.state == State::Running ? ", but in its previous version, as the new one was not loaded: " + now.error : ": " + now.error;
    if (wanted && !now.blocked.empty()) out += ": " + now.blocked;
    const std::string said = log_since(log);
    if ((wanted && !now.blocked.empty()) || now.state == State::Failed || now.state == State::Stuck || !settled) fail(out + (said.empty() ? "" : "\nThe log since then:\n" + said));
    return out + (said.empty() ? "" : "\nThe log since then:\n" + shorten(said, 20000));
}

std::string AiTools::save(const Job& job, const Place& at, const std::string& content) {
    const bool mod = at.name.starts_with("mods/");
    const std::string main = mod ? mod_of(at) : at.script;
    const auto before = info(main);
    const std::uint64_t log = log_.last();
    std::error_code error;
    fs::create_directories(at.path.parent_path(), error);
    // First under another name, so that the game never loads half a file.
    const fs::path fresh = at.path.parent_path() / (at.path.filename().wstring() + L".new");
    {
        std::ofstream out(fresh, std::ios::binary);
        out << content;
        out.close();
        if (!out) fail(at.name + " cannot be written");
    }
    if (!MoveFileExW(fresh.c_str(), at.path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(fresh.c_str());
        fail(at.name + " cannot be replaced");
    }
    const std::string done = "Saved " + at.name + ". ";
    const std::string kind = script::utf8(at.path.extension());
    if (!mod) {
        if (kind != ".lua") return done;
        if (("/" + at.script).find("/lib/") != std::string::npos) return done + "It is a module: what uses it loads the new version when that is saved or started again.";
        for (int i = 0; i < 300 && info(main).file.empty(); ++i) job.rest(10);  // a new one has to be found first
        if (!before.wanted) return done + "The script is not on; start it with set_running.";
        return done + outcome(job, main, log, before.reloads, true);
    }
    const bool code = (kind == ".lua" || at.path.filename() == "mod.json") && !at.name.starts_with(at.name.substr(0, at.name.find('/', 5)) + "/assets/");
    if (!code) return done;
    if (main.empty() || !before.wanted) return done + "The mod is not on; start it with set_running.";
    return done + outcome(job, main, log, before.reloads, true);
}

std::string AiTools::write_file(const Job& job) {
    const Place at = place(job.text("path", true), true);
    const std::string content = job.text("content", true);
    std::lock_guard one(files_);
    return save(job, at, content);
}

std::string AiTools::edit_file(const Job& job) {
    const Place at = place(job.text("path", true), true);
    const std::string from = job.text("old_text", true), to = job.text("new_text", true);
    if (from.empty()) fail("old_text is empty");
    std::lock_guard one(files_);
    std::string content;
    if (!script::read_file(at.path, content)) fail("There is no file " + at.name);
    const bool returns = content.find("\r\n") != content.npos;
    std::erase(content, '\r');
    const auto found = content.find(from);
    if (found == content.npos) fail("old_text is not in " + at.name + ". Read the file again; it has to be the same to the letter.");
    if (content.find(from, found + 1) != content.npos) fail("old_text is more than once in " + at.name + ". Give more of what is around it.");
    content.replace(found, from.size(), to);
    if (returns)
        for (std::size_t i = 0; (i = content.find('\n', i)) != content.npos; i += 2) content.insert(i, 1, '\r');
    return save(job, at, content);
}

std::string AiTools::create_mod(const Job& job) {
    const std::string name = job.text("name", true);
    std::string file;
    std::lock_guard one(files_);
    if (const std::string error = host_.create_mod(name, file); !error.empty()) fail(error);
    for (int i = 0; i < 300 && info(file).file.empty(); ++i) job.rest(10);
    return "Made mods/" + name + "/ with mod.json and main.lua. It is off. Write main.lua, then start it with set_running.";
}

std::string AiTools::set_running(const Job& job) {
    Place at = place(job.text("path", true), false);
    const bool on = job.flag("on", true);
    std::string file = at.script;
    if (at.name.starts_with("mods/")) {
        at.script += "/";
        file = mod_of(at);
    } else if (!at.name.starts_with("scripts/")) fail("Give a mod, mods/<name>, or a script, scripts/<file>");
    const auto before = info(file);
    if (file.empty() || before.file.empty()) fail("There is no script " + at.name);
    if (before.mod && on && !before.mod->is_for(script::game_names())) fail("This mod is for other games; see \"games\" in its mod.json");
    if (before.wanted == on && (before.state == State::Running) == on) return script::shown(file) + " is already " + name_of(before.state);
    const std::uint64_t log = log_.last();
    // One that has failed starts again only after it was off.
    if (on && before.wanted) {
        host_.stop(file);
        for (int i = 0; i < 300 && info(file).wanted; ++i) job.rest(10);
    }
    on ? host_.start(file) : host_.stop(file);
    return outcome(job, file, log, -1, on);
}

}  // namespace lens
