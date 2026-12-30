#pragma once
#include <atomic>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "agent/game_assets.h"
#include "agent/log_tap.h"
#include "agent/scene.h"
#include "common/json.h"
#include "runtime/runtime.h"
#include "script/host.h"

namespace lens {

// What an AI can do with the game: look at classes and objects, run Lua, read the log, and write mods. The names and
// arguments of the tools are described in src/mcp/tools.h. Each call may take seconds, so it belongs on a thread of its own.
class AiTools : public std::enable_shared_from_this<AiTools> {
public:
    struct Answer {
        std::string text;
        bool error = false;
        std::string pixels{};  // a picture, if there is one: blue, green and red of each from the top
        unsigned width = 0, height = 0;
    };
    // The hierarchy, see Scene; both are called on the main thread.
    struct Tree {
        std::function<SceneTree(const SceneRequest&)> walk;
        std::function<std::vector<ObjectPtr>(const ObjectPtr&)> path_to;
    };
    AiTools(IRuntime& rt, script::ScriptHost& host, LogTap& log, Tree tree, std::shared_ptr<GameAssets> assets = nullptr)
        : rt_(rt), host_(host), log_(log), tree_(std::move(tree)), assets_(assets ? std::move(assets) : std::make_shared<GameAssets>(rt)) {}

    // Gives up soon after `stop` was set. Any thread but the main one.
    Answer run(const std::string& tool, const Json& arguments, const std::atomic<bool>& stop);

    // The number that stands for an object in calls.
    std::string mention(const ObjectPtr& object) { return number(object); }

private:
    struct Job;  // one call, with its arguments
    struct Place {
        std::filesystem::path path;
        std::string name;    // with slashes, as the AI writes it
        std::string script;  // as the host knows it
    };

    template <class F> auto on_main(const std::atomic<bool>& stop, F work);
    ClassInfo find(const std::string& name);  // main thread
    std::string class_name(const ClassInfo& cls);
    std::string number(const ObjectPtr& object);
    ObjectPtr object(const std::string& number);
    Place place(const std::string& path, bool write);
    std::string log_since(std::uint64_t number, const std::string& but = {});
    // Waits until a script has started, ended or loaded its new version, and tells what came of it.
    std::string outcome(const Job& job, const std::string& file, std::uint64_t log, int reloads, bool wanted);
    script::ScriptInfo info(const std::string& file);
    std::string mod_of(const Place& place);  // the main script of the mod that a file belongs to

    std::string status(const Job& job);
    // For screenshots, which ludolens-mcp.exe takes itself: the window and the newest number of the log; and whether a
    // line with a text arrives after such a number.
    std::string window(const Job& job);
    std::string await_line(const Job& job);
    std::string search(const Job& job);
    std::string describe_class(const Job& job);
    std::string find_objects(const Job& job);
    std::string find_assets(const Job& job);
    std::string view_asset(const Job& job);
    std::string hierarchy(const Job& job);
    std::string inspect(const Job& job);
    std::string run_lua(const Job& job);
    std::string read_log(const Job& job);
    std::string list_files(const Job& job);
    std::string search_files(const Job& job);
    std::string read_file(const Job& job);
    std::string write_file(const Job& job);
    std::string edit_file(const Job& job);
    std::string save(const Job& job, const Place& place, const std::string& content);
    std::string create_mod(const Job& job);
    std::string set_running(const Job& job);

    IRuntime& rt_;
    script::ScriptHost& host_;
    LogTap& log_;
    const Tree tree_;
    const std::shared_ptr<GameAssets> assets_;  // not the one of the panel, as it remembers where its list is

    std::mutex mutex_;  // of the numbers that stand for objects
    std::map<std::uint64_t, ObjectPtr> objects_;
    std::map<const void*, std::uint64_t> numbers_;
    std::uint64_t next_ = 1;
    std::atomic<std::uint64_t> revision_{0};
    std::mutex console_, files_, walk_, listing_, viewing_;  // one at a time
};

}  // namespace lens
