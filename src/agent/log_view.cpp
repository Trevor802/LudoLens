#include "agent/log_view.h"

#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <cstdio>
#include <string_view>

#include "agent/log_file.h"
#include "agent/style.h"
#include "common/language.h"
#include "common/settings.h"
#include "imgui_internal.h"
#include "misc/cpp/imgui_stdlib.h"

namespace lens {
namespace {

constexpr size_t kUsual = 5000, kFewest = 100;
// A call can take a kilobyte, and a 32-bit game has little room to spare.
constexpr size_t kLargest = sizeof(void*) == 8 ? 100000 : 20000;
constexpr size_t kReading = 20000;  // at least so many while the user looks at older ones

}  // namespace

LogView::LogView(IRuntime& rt, LogTap& tap, std::shared_ptr<WatchMemory> memory) : rt_(rt), tap_(tap), memory_(std::move(memory)) {
    const Json shared = settings::read(settings::shared());
    const Json* log = shared.find("log");
    const Json* lines = log ? log->find("lines") : nullptr;
    const bool usable = lines && lines->kind == Json::Kind::Number && lines->number > 0;
    set_most(usable ? static_cast<size_t>(std::min(lines->number, static_cast<double>(kLargest))) : kUsual);
}

void LogView::set_most(size_t lines) {
    most_ = std::clamp(lines, kFewest, kLargest);
    tap_.keep(most_);
}

void LogView::drop_old() {
    // Dropping old entries moves the list, so put it off while the user is reading.
    const size_t limit = selected_ || !follow_ ? std::max(most_, kReading) : most_;
    if (entries_.size() <= limit && groups_.size() <= limit) return;
    dirty_ = true;
    while (entries_.size() > limit) entries_.pop_front();
    if (groups_.size() > limit) drop_old_groups(limit - limit / 10);
}

void LogView::update() {
    watches_ = rt_.watches();
    waiting_ = memory_->waiting(watches_);
    if (Applied a; condition_job_.take(a)) {
        refused_method_ = a.error.empty() ? nullptr : a.method;
        refused_ = std::move(a.text);
        refused_why_ = std::move(a.error);
    }
    if (paused_) return;  // the newest entries are kept meanwhile
    std::vector<LogEntry> fresh;
    tap_.take(fresh);
    if (fresh.empty()) return drop_old();  // the limit may have changed
    dirty_ = true;
    for (auto& entry : fresh) {
        if (entry.kind == LogKind::Error) ++errors_;
        count_entry(entry);
        // An outer call completes after the calls it made, but belongs before them.
        auto at = entries_.end();
        while (at != entries_.begin() && std::prev(at)->id > entry.id) --at;
        entries_.insert(at, std::move(entry));
    }
    drop_old();
}

void LogView::filter_changed() {
    rt_.set_filter(filter_);
    dirty_ = true;
}

void LogView::show(const Instance& instance, bool shown) {
    filter_.show(instance.object->identity(), instance.cls, shown, rt_.parent_of());
    filter_changed();
}

void LogView::show_each(const std::vector<Instance>& instances, bool shown) {
    for (const auto& i : instances)
        if (shows(i) != shown) filter_.show(i.object->identity(), i.cls, shown, rt_.parent_of());
    filter_changed();
}

void LogView::show_all(Handle cls, const std::vector<Instance>& instances, bool shown) {
    filter_.show_class(cls, shown, rt_.parent_of());
    for (const auto& i : instances)  // chosen earlier under another class
        if (shows(i) != shown) filter_.show(i.object->identity(), i.cls, shown, rt_.parent_of());
    filter_changed();
}

void LogView::count_entry(const LogEntry& entry) {
    const auto [at, fresh] = group_index_.try_emplace({entry.kind, entry.self, entry.text});
    if (fresh) {
        at->second = groups_.insert(groups_.end(), {entry, 1});
        return;
    }
    Group& group = *at->second;
    ++group.count;
    if (entry.id > group.latest.id) group.latest = entry;
}

// Drops the groups that were not seen for longest.
void LogView::drop_old_groups(size_t limit) {
    std::vector<std::uint64_t> ids;
    for (const auto& g : groups_) ids.push_back(g.latest.id);
    const auto oldest_kept = ids.end() - static_cast<std::ptrdiff_t>(limit);
    std::nth_element(ids.begin(), oldest_kept, ids.end());
    const std::uint64_t first = *oldest_kept;
    for (auto g = groups_.begin(); g != groups_.end();) {
        if (g->latest.id >= first) {
            ++g;
            continue;
        }
        group_index_.erase({g->latest.kind, g->latest.self, g->latest.text});
        g = groups_.erase(g);
    }
}

bool LogView::visible(const LogEntry& e) const {
    if (e.self && !filter_.empty() && !filter_.shows(e.self, e.self_class, rt_.parent_of())) return false;
    return (e.source == LogSource::Call ? calls_ : e.source == LogSource::Game ? messages_ : scripts_) && (search_.empty() || contains(e.text, search_));
}

// Nesting says nothing about a line that stands for calls from different places.
std::string LogView::text_of(const Line& line) const {
    const LogEntry& e = *line.entry;
    return clock_text(e.time) + "  " + std::string(collapse_ ? 0 : 2 * static_cast<size_t>(e.depth), ' ') + e.text;
}

bool LogView::is_selected(const Line& line) const {
    if (!selected_) return false;
    return collapse_ ? line.entry->kind == selected_kind_ && line.entry->text == selected_text_ : line.entry->id == selected_;
}

void LogView::collect_lines() {
    dirty_ = false;
    shown_.clear();
    if (collapse_) {
        std::map<std::pair<LogKind, std::string_view>, size_t> lines;  // equal calls on different objects share a line
        for (const auto& g : groups_) {
            if (!visible(g.latest)) continue;
            const auto [at, fresh] = lines.try_emplace({g.latest.kind, g.latest.text}, shown_.size());
            if (fresh) {
                shown_.push_back({&g.latest, g.count});
                continue;
            }
            Line& line = shown_[at->second];
            line.count += g.count;
            if (g.latest.id > line.entry->id) line.entry = &g.latest;
        }
    } else {
        for (const auto& e : entries_)
            if (visible(e)) shown_.push_back({&e, 1});
    }
}

// Keeps the newest line in view until the user scrolls up, and again once they are back at the end.
// Called inside the list. Only the user's own scrolling counts: resizing changes the range as well.
void LogView::follow_end() {
    const bool dragging = GImGui->ActiveId && GImGui->ActiveId == ImGui::GetWindowScrollbarID(ImGui::GetCurrentWindow(), ImGuiAxis_Y);
    const float wheel = ImGui::IsWindowHovered() && !ImGui::GetIO().KeyShift ? ImGui::GetIO().MouseWheel : 0;
    const bool at_end = ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 1;
    if (ImGui::GetScrollMaxY() <= 0) follow_ = true;
    else if (wheel > 0) follow_ = false;
    else if (dragging || dragged_) follow_ = at_end;
    else if (at_end) follow_ = true;
    dragged_ = dragging;
    if (follow_ && !dragging) ImGui::SetScrollY(1e9f);  // clamped to the end
}

void LogView::condition_box(const WatchInfo& w, float width) {
    ImGui::BeginGroup();
    const ImGuiID id = ImGui::GetID("##condition");
    const bool refused = refused_method_ == w.method;
    std::string shown = refused ? refused_ : w.condition;
    std::string& text = typing_ == id ? condition_ : shown;
    if (refused) ImGui::PushStyleColor(ImGuiCol_Text, kBad);
    ImGui::SetNextItemWidth(width);
    const std::string hint = tr("Condition, uses: ", "条件，可用：") + (w.names.empty() ? tr("nothing here", "（无）") : w.names);
    ImGui::InputTextWithHint("##condition", hint.c_str(), &text);
    if (refused) ImGui::PopStyleColor();
    if (ImGui::IsItemActive()) {
        if (typing_ != id) condition_ = shown;
        typing_ = id;
    }
    ImGui::SetItemTooltip("%s", tr("Only calls that meet it are logged. Examples:\n"
                                   "  damage > 10 && this.hp < 50\n"
                                   "  target != null || !(name ~ \"boss\")\n"
                                   "  return == false\n"
                                   "~ means \"contains\". Values are those at the start of the call.",
                                   "只记录符合条件的调用。例如：\n"
                                   "  damage > 10 && this.hp < 50\n"
                                   "  target != null || !(name ~ \"boss\")\n"
                                   "  return == false\n"
                                   "~ 表示“包含”。比较的是调用开始时的值。"));
    if (typing_ == id && ImGui::IsItemDeactivated()) {
        typing_ = 0;
        if (ImGui::IsItemDeactivatedAfterEdit() && condition_ != shown) {
            refused_method_ = nullptr;
            condition_job_.start([&rt = rt_, memory = memory_, m = w.method, t = condition_] {
                Applied a{m, t, rt.set_condition(m, t)};
                if (a.error.empty()) memory->set_condition(m, t);
                return a;
            });
        }
    }
    if (refused) {
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
        ImGui::TextColored(kBad, "%s", refused_why_.c_str());
        ImGui::PopTextWrapPos();
    }
    ImGui::EndGroup();
}

// Those of the last time that are not monitored now, because their class is not loaded or something else is in the way.
void LogView::draw_waiting() {
    const auto forget = [this](std::vector<std::size_t> ids) { main_thread::post([memory = memory_, ids = std::move(ids)] { memory->forget(ids); }); };
    ImGui::SeparatorText(tr("From the last time", "上次的监听"));
    if (memory_->held_back()) {
        ImGui::TextColored(kWarn, "%s", tr("Not restored, because the game ended right after that the last time", "上次恢复后游戏很快就结束了，所以没有自动恢复"));
        if (ImGui::Button(tr("Restore now", "现在恢复"))) {
            memory_->allow();
            main_thread::post([memory = memory_] { memory->restore(); });
        }
        ImGui::SameLine();
    }
    if (ImGui::Button(tr("Forget all", "全部忘记"))) {
        std::vector<std::size_t> ids;
        for (const auto& w : waiting_) ids.push_back(w.id);
        forget(std::move(ids));
    }
    if (!ImGui::BeginTable("waiting", 4, ImGuiTableFlags_SizingFixedFit)) return;
    for (const auto& w : waiting_) {
        ImGui::PushID(static_cast<int>(w.id));
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        if (ImGui::SmallButton(tr("Forget", "忘记"))) forget({w.id});
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(w.label.c_str());
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(w.condition.c_str());
        ImGui::TableNextColumn();
        if (!w.problem.empty()) ImGui::TextColored(kBad, "%s", w.problem.c_str());
        else if (!memory_->held_back()) ImGui::TextColored(kDim, "%s", tr("starts once its class is loaded", "等它的类加载后自动开始"));
        ImGui::PopID();
    }
    ImGui::EndTable();
}

void LogView::draw_watches() {
    if (watches_.empty()) {
        ImGui::TextColored(kDim, "%s", tr("Tick a method in the Methods tab to monitor it", "在“方法”页勾选一个方法即可监听"));
        return;
    }
    if (ImGui::Button(tr("Stop all", "全部停止")))
        for (const auto& w : watches_) unwatch_.push_back(w.method);
    if (!ImGui::BeginTable("watches", 5, ImGuiTableFlags_SizingFixedFit)) return;
    for (const auto& w : watches_) {
        ImGui::PushID(w.method);
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        if (ImGui::SmallButton(tr("Stop", "停止"))) unwatch_.push_back(w.method);
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(w.label.c_str());
        ImGui::TableNextColumn();
        condition_box(w, ImGui::GetFontSize() * 18);
        ImGui::TableNextColumn();
        ImGui::Text(tr("%llu calls", "%llu 次"), static_cast<unsigned long long>(w.calls));
        ImGui::TableNextColumn();
        if (!w.condition.empty()) {
            ImGui::TextColored(kDim, tr("%llu did not meet the condition", "%llu 次不符合条件"), static_cast<unsigned long long>(w.unmatched));
            if (w.skipped || w.shared) ImGui::SameLine();
        }
        if (w.skipped) {
            ImGui::TextColored(kDim, tr("%llu not logged", "%llu 次未记录"), static_cast<unsigned long long>(w.skipped));
            ImGui::SetItemTooltip("%s", tr("Called too often: at most 100 calls per second are logged, all are counted",
                                           "调用太频繁：每秒最多记录 100 次，但次数全部计入"));
        }
        if (w.shared) {
            if (w.skipped) ImGui::SameLine();
            ImGui::TextColored(kWarn, tr("shares code with %d others", "与另外 %d 个方法共用代码"), w.shared);
            ImGui::SetItemTooltip("%s", tr("The compiler merged identical methods, so calls of the others show up here too",
                                           "编译器合并了内容相同的方法，所以其他方法的调用也会出现在这里"));
        }
        ImGui::PopID();
    }
    ImGui::EndTable();
}

void LogView::draw_toolbar() {
    if (ImGui::Checkbox(tr("Calls", "调用"), &calls_)) dirty_ = true;
    ImGui::SameLine();
    if (ImGui::Checkbox(tr("Game log", "游戏日志"), &messages_)) dirty_ = true;
    ImGui::SameLine();
    if (ImGui::Checkbox(tr("Scripts", "脚本"), &scripts_)) dirty_ = true;
    ImGui::SameLine();
    char label[96];
    if (waiting_.empty()) std::snprintf(label, sizeof(label), tr("Monitoring: %zu###watches", "监听中：%zu###watches"), watches_.size());
    else std::snprintf(label, sizeof(label), tr("Monitoring: %zu, waiting: %zu###watches", "监听中：%zu，等待：%zu###watches"), watches_.size(), waiting_.size());
    if (ImGui::Button(label)) ImGui::OpenPopup("watch list");
    ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0), ImVec2(FLT_MAX, ImGui::GetFontSize() * 20));
    if (ImGui::BeginPopup("watch list")) {
        draw_watches();
        if (!waiting_.empty()) draw_waiting();
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    ImGui::Checkbox(tr("Pause", "暂停"), &paused_);
    ImGui::SameLine();
    if (ImGui::Checkbox(tr("Collapse", "折叠"), &collapse_)) dirty_ = true;
    ImGui::SetItemTooltip("%s", tr("Show equal lines once, with their number", "相同内容只显示一行，并标出次数"));
    ImGui::SameLine();
    if (!filter_.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, kWarn);
        if (ImGui::Button(tr("Show all instances", "显示全部实例"))) {
            filter_.clear();
            filter_changed();
        }
        ImGui::PopStyleColor();
        ImGui::SetItemTooltip("%s", tr("Some instances are unticked in the Instances tab. Click to tick them all again", "“实例”页里有实例没有打勾。点击恢复全部打勾"));
        ImGui::SameLine();
    }
    if (ImGui::Button(tr("Clear", "清空"))) {
        entries_.clear();
        groups_.clear();
        group_index_.clear();
        selected_ = 0;
        errors_ = 0;
        dirty_ = true;
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("Copy", "复制"))) {
        std::string all;
        for (const auto& l : shown_) all += (collapse_ ? std::to_string(l.count) + "x  " : "") + text_of(l) + "\r\n";
        ImGui::SetClipboardText(all.c_str());
    }
    ImGui::SetItemTooltip("%s", tr("Copies every line shown", "复制显示的所有行"));
    ImGui::SameLine();
    if (ImGui::Button(tr("Options", "选项"))) ImGui::OpenPopup("log options");
    ImGui::SetItemTooltip("%s", tr("The log file, and how many lines this list keeps", "日志文件，以及这个列表保留多少行"));
    if (ImGui::BeginPopup("log options")) {
        draw_options();
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(follow_);
    if (ImGui::Button(tr("Latest", "最新"))) follow_ = true;
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("%s", tr("Go back to the newest line and stay there", "回到最新一行并保持跟随"));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-1);
    if (ImGui::InputTextWithHint("##filter", tr("Filter…", "筛选…"), &search_)) dirty_ = true;
}

void LogView::draw_options() {
    LogFile& file = log_file();
    const std::filesystem::path path = file.path();
    if (path.empty()) ImGui::TextColored(kBad, "%s", tr("The file could not be written", "文件无法写入"));
    if (ImGui::MenuItem(tr("Open the log file", "打开日志文件"), nullptr, false, !path.empty())) ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    if (ImGui::MenuItem(tr("Open folder", "打开文件夹"))) ShellExecuteW(nullptr, L"open", file.folder().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    if (bool calls = file.calls(); ImGui::MenuItem(tr("Write monitored calls to the file, too", "监听到的调用也写进文件"), nullptr, &calls)) {
        file.set_calls(calls);
        settings::update(settings::shared(), [calls](Json& json) { json.at("log").at("calls") = Json::of(calls); });
    }
    ImGui::Separator();
    if (ImGui::BeginMenu((tr("Lines kept in this list: ", "列表保留行数：") + std::to_string(most_) + "###lines").c_str())) {
        for (const size_t lines : {size_t{1000}, kUsual, size_t{20000}, size_t{50000}, size_t{100000}}) {
            if (lines > kLargest || !ImGui::MenuItem(std::to_string(lines).c_str(), nullptr, lines == most_)) continue;
            set_most(lines);
            settings::update(settings::shared(), [lines](Json& json) {
                Json& to = json.at("log").at("lines");
                to = {};
                to.kind = Json::Kind::Number;
                to.number = static_cast<double>(lines);
            });
        }
        ImGui::Separator();  // no tooltip, as that would cover the numbers
        ImGui::TextColored(kDim, "%s", tr("Older lines stay in the file.\nMore lines take more of the\ngame's memory.", "更早的行在文件里还有。\n行数越多，占用游戏的\n内存越多。"));
        ImGui::EndMenu();
    }
}

ObjectPtr LogView::draw_details(const LogEntry& e) {
    ObjectPtr follow;
    ImGui::PushTextWrapPos(0);
    ImGui::TextUnformatted(e.text.c_str());
    if (!e.caller.empty()) {
        if (!e.stack || e.stack->size() < 2) ImGui::TextColored(kDim, tr("called from %s", "调用者：%s"), e.caller.c_str());
        ImGui::TextColored(kDim, tr("%.3f ms, thread %u", "耗时 %.3f 毫秒，线程 %u"), e.milliseconds, e.thread);
    }
    if (e.stack && e.stack->size() > 1 && ImGui::TreeNodeEx("stack", ImGuiTreeNodeFlags_DefaultOpen, tr("Call stack (%zu)", "调用栈（%zu 层）"), e.stack->size())) {
        for (const auto& name : *e.stack) ImGui::TextUnformatted(name.c_str());
        if (ImGui::SmallButton(tr("Copy call stack", "复制调用栈"))) {
            std::string all = e.text + "\r\n";
            for (const auto& name : *e.stack) all += "  " + name + "\r\n";
            ImGui::SetClipboardText(all.c_str());
        }
        ImGui::TreePop();
    }
    ImGui::PopTextWrapPos();
    if (!e.values.empty() && ImGui::BeginTable("values", 2, ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn("name", ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableSetupColumn("value", ImGuiTableColumnFlags_WidthStretch);
        int row = 0;
        for (const auto& v : e.values) {
            ImGui::PushID(row++);  // stays the same when a collapsed line moves on to its next entry
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextColored(kDim, "%s", v.name.c_str());
            ImGui::TableNextColumn();
            if (v.ref) {
                if (ImGui::TextLink(v.text.c_str())) follow = v.ref;
            } else ImGui::TextWrapped("%s", v.text.c_str());
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    return follow;
}

ObjectPtr LogView::draw(bool look_only) {
    if (dirty_) collect_lines();  // copying needs current lines
    if (!look_only) draw_toolbar();
    if (dirty_) collect_lines();
    errors_ = 0;  // they are on screen now
    const auto chosen = std::find_if(shown_.begin(), shown_.end(), [this](const Line& l) { return is_selected(l); });
    const bool details = chosen != shown_.end() && !look_only;
    if (details != beside_) {  // a different child window: keep the scroll position
        beside_ = details;
        ImGui::SetNextWindowContentSize(ImVec2(0, static_cast<float>(shown_.size()) * ImGui::GetTextLineHeightWithSpacing()));
        ImGui::SetNextWindowScroll(ImVec2(0, scroll_));
    }
    ImGui::BeginChild(details ? "lines beside" : "lines", ImVec2(details ? ImGui::GetContentRegionAvail().x * 0.62f : 0, 0),
                      details ? ImGuiChildFlags_ResizeX : ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar);
    if (shown_.empty()) ImGui::TextColored(kDim, "%s", entries_.empty() ? tr("Nothing logged yet", "还没有记录") : tr("Everything is filtered out", "记录都被筛选掉了"));
    const float number_width = ImGui::GetFontSize() * 3;
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(shown_.size()));
    while (clipper.Step())
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
            const LogEntry& e = *shown_[i].entry;
            std::string text = text_of(shown_[i]);
            if (const size_t end = text.find_first_of("\r\n"); end != text.npos) text = text.substr(0, end) + " …";
            const ImVec4 colour = e.kind == LogKind::Error ? kBad : e.kind == LogKind::Warning ? kWarn : ImGui::GetStyleColorVec4(ImGuiCol_Text);
            if (collapse_) ImGui::PushID(i);
            else ImGui::PushID(reinterpret_cast<const void*>(static_cast<std::uintptr_t>(e.id)));
            ImGui::PushStyleColor(ImGuiCol_Text, colour);
            const bool selected = is_selected(shown_[i]);
            ImGui::Selectable("##line", selected);
            // On press, not release: new lines may have scrolled this one away by then.
            if (ImGui::IsItemClicked()) {
                selected_ = selected ? 0 : e.id;
                selected_kind_ = e.kind;
                selected_text_ = e.text;
            }
            ImGui::SameLine(0, 0);
            if (collapse_) {
                const float x = ImGui::GetCursorPosX();
                ImGui::TextColored(kGood, "%zu", shown_[i].count);
                ImGui::SameLine(x + number_width);
            }
            ImGui::TextUnformatted(text.c_str());
            ImGui::PopStyleColor();
            ImGui::PopID();
        }
    scroll_ = ImGui::GetScrollY();
    follow_end();
    ImGui::EndChild();
    if (!details) return nullptr;
    ImGui::SameLine();
    ImGui::BeginChild("details", ImVec2(0, 0), ImGuiChildFlags_Borders);
    const ObjectPtr follow = draw_details(*chosen->entry);
    ImGui::EndChild();
    return follow;
}

}  // namespace lens
