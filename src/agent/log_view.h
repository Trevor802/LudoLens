#pragma once
#include <compare>
#include <deque>
#include <list>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "agent/log_tap.h"
#include "agent/main_thread.h"
#include "agent/watch_memory.h"
#include "imgui.h"
#include "runtime/runtime.h"

namespace lens {

// The log at the bottom of the panel: monitored calls and the game's own messages.
class LogView {
public:
    LogView(IRuntime& rt, LogTap& tap, std::shared_ptr<WatchMemory> memory);

    void update();
    // The log hides calls on instances that are not shown.
    bool shows(const Instance& instance) const { return filter_.shows(instance.object->identity(), instance.cls, rt_.parent_of()); }
    void show(const Instance& instance, bool shown);
    void show_each(const std::vector<Instance>& instances, bool shown);
    // Also decides about instances created later.
    void show_all(Handle cls, const std::vector<Instance>& instances, bool shown);
    // Returns an object the user wants to inspect, or null.
    ObjectPtr draw(bool look_only);  // `look_only`: just the lines, to be seen during play
    // Methods the user wants to stop monitoring since the last call.
    std::vector<Handle> take_unwatched() { return std::exchange(unwatch_, {}); }
    const std::vector<WatchInfo>& watches() const { return watches_; }
    // Where the user types the condition of a monitored method.
    void condition_box(const WatchInfo& watch, float width);
    int unseen_errors() const { return errors_; }

private:
    // One visible line: a single entry, or while collapsed the latest of several equal ones.
    struct Line {
        const LogEntry* entry;
        std::size_t count;
    };

    // Equal entries of one object, counted since the last clear even when entries_ has dropped them.
    struct Group {
        LogEntry latest;
        std::size_t count;
    };

    struct GroupKey {
        LogKind kind;
        const void* self;
        std::string text;
        auto operator<=>(const GroupKey&) const = default;
    };

    void filter_changed();
    void count_entry(const LogEntry& entry);
    void drop_old_groups(std::size_t limit);
    void collect_lines();
    void follow_end();
    bool is_selected(const Line& line) const;
    void draw_toolbar();
    void draw_options();
    void set_most(std::size_t lines);
    void drop_old();
    void draw_watches();
    void draw_waiting();
    ObjectPtr draw_details(const LogEntry& entry);
    bool visible(const LogEntry& entry) const;
    std::string text_of(const Line& line) const;

    IRuntime& rt_;
    LogTap& tap_;
    const std::shared_ptr<WatchMemory> memory_;
    std::vector<WatchMemory::Waiting> waiting_;  // monitored the last time, but not now
    std::deque<LogEntry> entries_;  // sorted by id
    std::list<Group> groups_;       // in order of first appearance
    std::map<GroupKey, std::list<Group>::iterator> group_index_;
    std::vector<Line> shown_;
    std::vector<WatchInfo> watches_;
    std::vector<Handle> unwatch_;
    std::string search_;
    std::string condition_;             // while it is being typed
    ImGuiID typing_ = 0;                // its input box
    Handle refused_method_ = nullptr;   // the last condition that made no sense
    std::string refused_, refused_why_;
    struct Applied { Handle method{}; std::string text, error; };
    Async<Applied> condition_job_;
    InstanceFilter filter_;
    std::uint64_t selected_ = 0;   // id of the entry that was clicked
    LogKind selected_kind_{};      // its kind and text find its line while collapsed
    std::string selected_text_;
    int errors_ = 0;
    std::size_t most_ = 0;  // lines to keep, set by the user
    float scroll_ = 0;
    bool beside_ = false;  // the list was drawn next to the details
    bool collapse_ = false;
    bool follow_ = true;   // keep the newest line in view
    bool dragged_ = false;  // the scroll bar is being dragged
    bool paused_ = false, calls_ = true, messages_ = true, scripts_ = true, dirty_ = true;
};

}  // namespace lens
