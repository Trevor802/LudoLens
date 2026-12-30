#pragma once
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "common/json.h"
#include "common/saves.h"
#include "runtime/runtime.h"
#include "script/host.h"

namespace lens {

// The page with the saves of the game and their backups. What has to do with the game goes through lib/game-saves.lua,
// in the helper script of the host; what is only about the files of backups is done here, on the thread of the host.
class SavesView {
public:
    SavesView(IRuntime& rt, script::ScriptHost& host);
    void draw();
    bool busy() const { return busy_; }  // the game saves or loads, which it may not do while it stands still

private:
    struct Shared {  // with the thread of the host
        std::mutex mutex;
        std::vector<saves::Backup> backups;
        bool listed = false;
        std::string error;
    };

    void poll();
    void hear(const Json& answer);
    void tell(const std::string& text, bool bad = false);  // in the log
    void act(const char* what, const std::string& name_or_id, const char* doing);
    void change(std::function<void(saves::Store&)> work);  // of the backups; lists them again after it
    void list();
    void watch();
    void start_again();
    void draw_actions();
    void draw_current();
    void draw_place();
    void draw_backups();
    void draw_backup(const saves::Backup& b);

    IRuntime& rt_;
    script::ScriptHost& host_;
    const std::filesystem::path folder_;
    const std::shared_ptr<Shared> shared_ = std::make_shared<Shared>();
    std::vector<saves::Backup> backups_;
    bool listed_ = false;

    Json state_;                // the last one the helper told
    bool begun_ = false;        // the helper has its functions
    bool looking_ = false;      // it has not answered yet
    int drawn_ = -10;           // the last frame in which the page was seen
    bool opened_ = false;       // it has just come into view
    double changed_ = -1, backups_changed_ = -1;  // when Windows last told so; the game may still be writing
    saves::Watch watch_, backups_watch_;
    std::string waiting_;       // what to run as soon as it is free
    bool busy_ = false;         // saves, loads or copies
    std::string name_, new_name_, place_, patterns_;
};

}  // namespace lens
