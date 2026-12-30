#include "agent/saves_view.h"

#include <windows.h>

#include <shellapi.h>

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <utility>

#include "agent/style.h"
#include "common/language.h"
#include "imgui.h"
#include "misc/cpp/imgui_stdlib.h"
#include "script/files.h"
#include "script/folders.h"

namespace lens {
namespace {

constexpr double kQuiet = 0.4;  // so many seconds without a change, and the game has finished writing

// Runs in the helper script. Each call is answered at least once, or the page would wait forever.
constexpr char kHelper[] = R"lua(
local tell = Lens.saves.tell
local ok, s = pcall(require, 'game-saves')
if not ok then
  local why = tostring(s)
  function saves_look() tell { kind = 'failed', text = why } end
  saves_do = saves_look
  return
end
local last, slots = nil, {}

local function state(reading)
  local where, problem = s.place()
  local files, why
  if where then files, why = Lens.saves.files(where) end
  local key = { where and where.folder or '' }
  for i, f in ipairs(files or {}) do key[i + 1] = f.file .. f.stamp end
  return { kind = 'state', reading = reading, place = where, problem = problem or why, files = files, slots = slots,
           able = s.abilities() }, table.concat(key, '|')
end

local function look(again)
  local now, key = state(true)
  if key == last and not again then
    now.reading = false
    return tell(now)
  end
  last = key
  tell(now)
  s.slots(function(list)
    if list then slots = list else last = nil end
    local fine, then_ = pcall(state, false)
    tell(fine and then_ or { kind = 'failed', text = tostring(then_) })
  end)
end

function saves_look(again)
  local fine, why = pcall(look, again)
  if not fine then tell { kind = 'failed', text = tostring(why) } end
end

function saves_do(what, value)
  local function done(result, note)
    tell { kind = 'done', what = what, ok = result and true or false, text = note and tostring(note) or nil }
    saves_look(true)
  end
  local fine, why = pcall(function()
    if what == 'save' then s.save(done, value)
    elseif what == 'backup' then s.backup(done, value)
    elseif what == 'reload' then s.reload(done)
    elseif what == 'use' then
      last = nil
      done(Lens.saves.use(value))
    elseif what == 'agree' then   -- the place was a guess; the user has just said that it is right
      local set, wrong = Lens.saves.use(s.place())
      if set then s.restore(value, done) else done(nil, wrong or 'the place could not be written to the settings') end
    else s.restore(value, done) end
  end)
  if not fine then done(nil, why) end
end
)lua";

std::string lua_text(const std::string& text) {  // for Lua
    std::string out = "\"";
    for (const char c : text) {
        char code[8];
        std::snprintf(code, sizeof(code), "\\%03u", static_cast<unsigned char>(c));
        if (static_cast<unsigned char>(c) < 32 || c == '"' || c == '\\') out += code;
        else out += c;
    }
    return out + "\"";
}

bool truth(const Json& json, std::string_view name) {
    const Json* field = json.find(name);
    return field && field->kind == Json::Kind::Bool && field->truth;
}
double number(const Json& json, std::string_view name) {
    const Json* field = json.find(name);
    return field && field->kind == Json::Kind::Number ? field->number : 0;
}
const std::vector<Json>& items(const Json& json, std::string_view name) {
    static const std::vector<Json> none;
    const Json* field = json.find(name);
    return field ? field->items : none;
}

std::string plain(const Json& value) {
    if (value.kind == Json::Kind::Text) return value.text;
    if (value.kind == Json::Kind::Bool) return value.truth ? "yes" : "no";
    char text[32];
    std::snprintf(text, sizeof(text), "%.10g", value.number);
    return text;
}

// Scripts only speak English; this is what the ones that come with LudoLens say.
std::string in_words(const std::string& text) {
    static constexpr struct { const char *english, *chinese; } known[] = {
        {"the game has not saved", "游戏没有存档"},
        {"no save is being played", "现在没有在玩任何存档"},
        {"something else is still being done with the saves", "另一个存档操作还没完成"},
        {"the game does not stop writing its saves", "游戏一直在写存档"},
        {"the game did not get there in time", "等了太久，游戏没有完成这一步"},
        {"now load it in the menu of the game", "存档文件已放回，请在游戏菜单里读档"},
    };
    for (const auto& k : known)
        if (text == k.english) return tr(k.english, k.chinese);
    return text;
}

std::string time_text(std::int64_t at) {
    const auto day = [](std::time_t t) {
        std::tm local{};
        localtime_s(&local, &t);
        return local;
    };
    const std::time_t now = std::time(nullptr);
    const std::tm then = day(at), today = day(now), yesterday = day(now - 24 * 3600);
    const auto same = [&](const std::tm& d) { return d.tm_yday == then.tm_yday && d.tm_year == then.tm_year; };
    char text[64];
    std::strftime(text, sizeof(text), same(today) || same(yesterday) ? "%H:%M:%S" : "%Y-%m-%d %H:%M", &then);
    return same(today) ? tr("today ", "今天 ") + std::string(text) : same(yesterday) ? tr("yesterday ", "昨天 ") + std::string(text) : text;
}

std::string size_text(double bytes) {
    char text[32];
    std::snprintf(text, sizeof(text), bytes < 1024 * 1024 ? "%.0f KB" : "%.1f MB", bytes < 1024 * 1024 ? bytes / 1024 : bytes / 1024 / 1024);
    return text;
}

// "Geo 300 · Health 5"
std::string details_text(const Json& slot) {
    std::string out;
    for (const Json& d : items(slot, "details"))
        if (d.items.size() == 2) out += (out.empty() ? "" : "  ·  ") + plain(d.items[0]) + " " + plain(d.items[1]);
    return out;
}

std::string progress_text(const Json& info) {  // of the save that was being played, or else of all
    std::string out;
    const auto& slots = items(info, "slots");
    for (const Json& s : slots)
        if (truth(s, "current")) return details_text(s);
    for (const Json& s : slots) out += (out.empty() ? "" : "\n") + (slots.size() > 1 ? plain(*s.find("slot")) + ":  " : "") + details_text(s);
    return out;
}

void dim(const char* text) {
    ImGui::PushTextWrapPos(0);
    ImGui::TextColored(kDim, "%s", text);
    ImGui::PopTextWrapPos();
}

void why(const char* text) {  // also on a button that is greyed out
    if (*text && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", text);
}

void open_folder(const std::filesystem::path& folder) { ShellExecuteW(nullptr, L"open", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL); }

}  // namespace

SavesView::SavesView(IRuntime& rt, script::ScriptHost& host) : rt_(rt), host_(host), folder_(host.folder().parent_path() / "saves" / script::from_utf8(script::game_names().front())) {}

void SavesView::draw() {
    watch();
    poll();
    draw_actions();
    ImGui::Separator();
    draw_current();
    ImGui::Separator();
    draw_backups();
}

void SavesView::poll() {
    // What the game says about its saves, such as which one is played, can only have changed while the panel was away.
    const int frame = ImGui::GetFrameCount();
    opened_ |= drawn_ < frame - 1;
    drawn_ = frame;
    for (const Json& answer : host_.answers()) hear(answer);
    {
        std::lock_guard lock(shared_->mutex);
        if (std::exchange(shared_->listed, false)) backups_ = shared_->backups, listed_ = true;
        if (!shared_->error.empty()) tell(std::exchange(shared_->error, {}), true);
    }
    if (!begun_) {
        begun_ = true;
        host_.ask(kHelper);
        std::error_code ignored;
        std::filesystem::create_directories(folder_, ignored);  // to be told of changes in it
        backups_watch_.on({folder_, {"*", "*/backup.json"}, {}});
    }
    if (looking_) return;
    if (!waiting_.empty()) {
        host_.ask(std::exchange(waiting_, {}));
        looking_ = true;  // it looks again when it is done
        return;
    }
    if (busy_) return;
    if (std::exchange(opened_, false)) {
        host_.ask("saves_look(true)");
        looking_ = true;
        changed_ = -1;
        list();
    } else if (changed_ >= 0 && ImGui::GetTime() - changed_ > kQuiet) {
        host_.ask("saves_look()");
        looking_ = true;
        changed_ = -1;
    }
}

void SavesView::watch() {
    if (watch_.changed()) changed_ = ImGui::GetTime();
    if (backups_watch_.changed()) backups_changed_ = ImGui::GetTime();  // scripts make backups, too
    if (backups_changed_ >= 0 && ImGui::GetTime() - backups_changed_ > kQuiet) {
        backups_changed_ = -1;
        list();
    }
}

void SavesView::hear(const Json& answer) {
    const std::string kind = answer.text_of("kind");
    if (kind == "state") {
        state_ = answer;
        looking_ = truth(answer, "reading");
        if (const Json* place = state_.find("place")) watch_.on({script::from_utf8(place->text_of("folder")).make_preferred(), place->texts_of("files"), {}});
        return;
    }
    if (kind == "failed") {
        looking_ = false;
        busy_ = false;
        tell(answer.text_of("text"), true);
        return;
    }
    const std::string what = answer.text_of("what"), text = in_words(answer.text_of("text"));
    const bool bad = !truth(answer, "ok");
    busy_ = false;
    if (bad || !text.empty()) tell(text, bad);
    else if (what != "use") tell(what == "save" ? tr("Saved, and backed up", "已存档并备份") : what == "backup" ? tr("Backed up", "已备份")
                  : what == "reload" ? tr("The game has loaded its save", "游戏已重新读取存档") : tr("The backup is back, and the game has loaded it", "已还原，游戏也已读取"));
    if (!bad && (what == "save" || what == "backup")) name_.clear();
    list();
}

void SavesView::tell(const std::string& text, bool bad) { rt_.write_log(bad ? LogKind::Error : LogKind::Info, LogSource::Script, tr("[Saves] ", "[存档] ") + text); }

void SavesView::act(const char* what, const std::string& value, const char* doing) {
    waiting_ = "saves_do('" + std::string(what) + "', " + lua_text(value) + ")";
    busy_ = true;
    tell(doing);
}

void SavesView::list() { change({}); }

void SavesView::change(std::function<void(saves::Store&)> work) {
    host_.run([to = shared_, folder = folder_, work = std::move(work)] {
        saves::Store store(folder);
        std::string error;
        try {
            if (work) work(store);
        } catch (const std::exception& e) {
            error = e.what();
        }
        auto all = store.list();
        std::lock_guard lock(to->mutex);
        to->backups = std::move(all);
        to->listed = true;
        if (!error.empty()) to->error = std::move(error);
    });
}

void SavesView::start_again() {
    host_.reset_helper();
    begun_ = looking_ = false;
    drawn_ = -10;
}

void SavesView::draw_actions() {
    const Json* able = state_.find("able");
    const bool known = able != nullptr, place = state_.find("place") != nullptr;
    const bool saves = known && truth(*able, "save"), loads = known && truth(*able, "load");
    ImGui::BeginDisabled(busy_ || !place);
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 13);
    ImGui::InputTextWithHint("##name", tr("Name of the backup (optional)", "备份的名字（可不填）"), &name_);
    ImGui::SameLine();
    ImGui::BeginDisabled(!saves);
    if (ImGui::Button(tr("Save and back up", "存档并备份"))) act("save", name_, tr("The game is saving…", "游戏正在存档…"));
    ImGui::EndDisabled();
    why(saves ? tr("Lets the game save now, also where it would not, and keeps a copy", "让游戏现在就存档，并备份一份；在它自己不能存档的地方也可以") : tr("LudoLens does not know how this game saves", "LudoLens 不知道这个游戏怎么存档"));
    ImGui::SameLine();
    if (ImGui::Button(tr("Only back up", "只备份"))) act("backup", name_, tr("Backing up…", "正在备份…"));
    why(tr("Copies the saves as they are now", "复制现在已有的存档文件，不让游戏存档"));
    ImGui::SameLine();
    ImGui::BeginDisabled(!loads || items(state_, "slots").empty());
    if (ImGui::Button(tr("Load the last save", "重新读取"))) ImGui::OpenPopup("reload");
    ImGui::EndDisabled();
    why(loads ? tr("Goes back to what the game saved last", "回到游戏上次存档的状态") : tr("LudoLens does not know how this game loads", "LudoLens 不知道这个游戏怎么读档"));
    if (ImGui::BeginPopup("reload")) {
        ImGui::TextUnformatted(tr("What you have done since the last save will be lost.", "上次存档之后的进度会丢失。"));
        if (ImGui::Button(tr("Load###go", "读取###go"))) {
            act("reload", "", tr("The game is loading…", "游戏正在读档…"));
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button(tr("Cancel", "取消"))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    ImGui::EndDisabled();
    if (known && !loads && place)
        dim(tr("LudoLens does not know how this game saves and loads. Backups work all the same, but you have to load in the menu of the game yourself. A small script can teach it, see “Saves” in docs/scripting.md.",
               "LudoLens 不知道这个游戏怎么存档和读档。备份和还原照样能用，但要自己在游戏菜单里读档。写一个小脚本就能支持，见 docs/scripting.zh-CN.md 的“存档”。"));
}

void SavesView::draw_current() {
    const Json* place = state_.find("place");
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(tr("Saves of the game", "游戏里的存档"));
    if (!place) {
        if (state_.kind == Json::Kind::Table) dim(tr("Not found. Save once in the game and refresh, or say where they are.", "没有找到。先在游戏里存一次档再刷新，或指定它们的位置。"));
        else {
            ImGui::SameLine();
            ImGui::TextColored(kDim, "%s", tr("Searching…", "查找中…"));
        }
        draw_place();
        return;
    }
    const auto& files = items(state_, "files");
    double newest = 0;
    for (const Json& f : files) newest = std::max(newest, number(f, "time"));
    ImGui::SameLine();
    if (newest > 0) ImGui::TextColored(kDim, tr("last written %s", "最后写入：%s"), time_text(static_cast<std::int64_t>(newest)).c_str());
    draw_place();
    for (const Json& s : items(state_, "slots")) {
        const Json* slot = s.find("slot");
        ImGui::Bullet();
        ImGui::Text(tr("Slot %s", "存档 %s"), slot ? plain(*slot).c_str() : "?");
        if (truth(s, "current")) {
            ImGui::SameLine();
            ImGui::TextColored(kGood, "%s", tr("being played", "正在玩"));
        }
        ImGui::SameLine();
        ImGui::PushTextWrapPos(0);
        ImGui::TextColored(kDim, "%s", details_text(s).c_str());
        ImGui::PopTextWrapPos();
    }
    if (const std::string problem = state_.text_of("problem"); !problem.empty()) {
        ImGui::PushTextWrapPos(0);
        ImGui::TextColored(kBad, "%s", problem.c_str());
        ImGui::PopTextWrapPos();
    }
    char label[64];
    std::snprintf(label, sizeof(label), tr("Files (%zu)###files", "文件（%zu）###files"), files.size());
    if (!ImGui::TreeNodeEx(label, ImGuiTreeNodeFlags_SpanAvailWidth)) return;
    if (ImGui::BeginTable("files", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingFixedFit, ImVec2(0, ImGui::GetTextLineHeightWithSpacing() * static_cast<float>(std::min<std::size_t>(files.size(), 8)) + ImGui::GetStyle().CellPadding.y * 2))) {
        ImGui::TableSetupColumn("file", ImGuiTableColumnFlags_WidthStretch);
        for (const Json& f : files) {
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(f.text_of("file").c_str());
            ImGui::TableNextColumn();
            ImGui::TextColored(kDim, "%s", time_text(static_cast<std::int64_t>(number(f, "time"))).c_str());
            ImGui::TableNextColumn();
            ImGui::TextColored(kDim, "%s", size_text(number(f, "size")).c_str());
        }
        ImGui::EndTable();
    }
    ImGui::TreePop();
}

// The buttons about where the saves are, on the line of the title.
void SavesView::draw_place() {
    const Json* place = state_.find("place");
    const std::string folder = place ? place->text_of("folder") : "";
    if (place) ImGui::SameLine();
    ImGui::BeginDisabled(busy_);
    if (ImGui::SmallButton(tr("Refresh###again", "刷新###again"))) start_again();
    why(tr("Looks again, and loads the script for this game anew", "重新查找，并重新加载这个游戏的存档脚本"));
    ImGui::SameLine();
    if (place && ImGui::SmallButton(tr("Open folder###open", "打开文件夹###open"))) open_folder(script::from_utf8(folder).make_preferred());
    if (place) why(folder.c_str()), ImGui::SameLine();
    if (ImGui::SmallButton(tr("Change…###place", "更改位置…###place"))) {
        place_ = folder;
        patterns_.clear();
        if (place)
            for (const auto& p : place->texts_of("files")) patterns_ += (patterns_.empty() ? "" : "; ") + p;
        ImGui::OpenPopup("place");
    }
    ImGui::EndDisabled();
    if (!ImGui::BeginPopup("place")) return;
    const float width = ImGui::GetFontSize() * 28;
    ImGui::TextUnformatted(tr("Folder with the saves", "存档所在的文件夹"));
    ImGui::SetNextItemWidth(width);
    ImGui::InputText("##folder", &place_);
    ImGui::TextUnformatted(tr("Which files are saves (empty: all of them)", "哪些文件是存档（留空表示全部）"));
    ImGui::SetNextItemWidth(width);
    ImGui::InputTextWithHint("##files", "*.sav; !*_old.sav", &patterns_);
    ImGui::TextColored(kDim, "%s", tr("Put a ; between several. ! leaves files out.", "多个之间用 ; 分隔，! 表示排除。"));
    if (ImGui::Button(tr("Use this###use", "使用###use"))) {
        std::string code = "{ folder = " + lua_text(place_) + ", files = {";
        for (std::size_t from = 0; from <= patterns_.size();) {
            const std::size_t end = std::min(patterns_.find(';', from), patterns_.size());
            const std::string one = patterns_.substr(from, end - from);
            if (const auto a = one.find_first_not_of(' '); a != one.npos) code += lua_text(one.substr(a, one.find_last_not_of(' ') + 1 - a)) + ",";
            from = end + 1;
        }
        waiting_ = "saves_do('use', " + code + "} })";
        busy_ = true;
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("Find it automatically###auto", "自动查找###auto"))) {
        waiting_ = "saves_do('use')";
        busy_ = true;
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("Cancel", "取消"))) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

void SavesView::draw_backups() {
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(tr("Backups", "备份"));
    if (backups_.empty()) {
        if (listed_) dim(tr("None yet. Before each restore, LudoLens makes one by itself.", "还没有。每次还原之前，LudoLens 会自动备份一份。"));
        return;
    }
    ImGui::SameLine();
    if (ImGui::SmallButton(tr("Open folder###backups", "打开文件夹###backups"))) open_folder(folder_);
    if (!ImGui::BeginTable("backups", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY)) return;
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn(tr("Name", "名字"), ImGuiTableColumnFlags_WidthStretch, 1.2f);
    ImGui::TableSetupColumn(tr("Made", "备份时间"), ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("yesterday 00:00:00").x);
    ImGui::TableSetupColumn(tr("Progress", "进度"), ImGuiTableColumnFlags_WidthStretch, 2);
    const ImGuiStyle& style = ImGui::GetStyle();
    ImGui::TableSetupColumn("##actions", ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_NoResize, ImGui::CalcTextSize(tr("Restore", "还原")).x + ImGui::CalcTextSize("...").x + style.FramePadding.x * 4 + style.ItemSpacing.x);
    ImGui::TableHeadersRow();
    for (const auto& b : backups_) draw_backup(b);
    ImGui::EndTable();
}

void SavesView::draw_backup(const saves::Backup& b) {
    ImGui::PushID(b.id.c_str());
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    if (b.automatic) ImGui::TextColored(kDim, "%s", tr("before a restore", "还原前自动备份"));
    else if (b.name.empty()) ImGui::TextColored(kDim, "%s", tr("no name", "未命名"));
    else ImGui::TextUnformatted(b.name.c_str());
    if (ImGui::BeginItemTooltip()) {
        if (!b.name.empty()) ImGui::TextUnformatted(b.name.c_str());
        ImGui::Text(tr("%zu files, %s; the game wrote them %s", "%zu 个文件，%s；游戏写入于 %s"), b.count, size_text(static_cast<double>(b.size)).c_str(), time_text(b.saved).c_str());
        ImGui::EndTooltip();
    }
    ImGui::TableNextColumn();
    ImGui::TextUnformatted(time_text(b.made).c_str());
    ImGui::TableNextColumn();
    const std::string progress = progress_text(b.info);
    ImGui::TextColored(kDim, "%s", progress.c_str());
    if (!progress.empty()) ImGui::SetItemTooltip("%s", progress.c_str());
    ImGui::TableNextColumn();
    const Json* place = state_.find("place");
    ImGui::BeginDisabled(busy_ || !place);
    if (ImGui::SmallButton(tr("Restore", "还原"))) ImGui::OpenPopup("restore");
    ImGui::SameLine();
    if (ImGui::SmallButton("...")) ImGui::OpenPopup("menu");
    ImGui::EndDisabled();

    if (place && ImGui::BeginPopup("restore")) {
        const std::string source = place->text_of("source");
        const bool guessed = source == "steam" || source == "engine";
        const Json* able = state_.find("able");
        ImGui::Text(tr("All saves of the game go back to %s, not only one slot.", "游戏的所有存档都会回到 %s 的状态，不只是其中一个。"), time_text(b.made).c_str());
        ImGui::TextUnformatted(tr("What is there now is backed up first.", "现在的存档会先自动备份。"));
        if (!able || !truth(*able, "load")) ImGui::TextColored(kWarn, "%s", tr("Go to the main menu of the game first, and load the save there afterwards.", "请先回到游戏的主菜单，还原后再在那里读档。"));
        if (guessed) {
            ImGui::TextColored(kWarn, "%s", tr("LudoLens believes that the saves are here. Only go on if that is right:", "LudoLens 推测存档在这里，确认正确再继续："));
            ImGui::TextUnformatted(place->text_of("folder").c_str());
        }
        if (ImGui::Button(guessed ? tr("That is right, restore###go", "位置正确，还原###go") : tr("Restore###go", "还原###go"))) {
            act(guessed ? "agree" : "restore", b.id, tr("Restoring…", "正在还原…"));
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button(tr("Cancel", "取消"))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    bool rename = false, remove = false;
    if (ImGui::BeginPopup("menu")) {
        rename = ImGui::MenuItem(b.automatic ? tr("Name and keep…", "命名并保留…") : tr("Rename…", "改名…"));
        if (b.automatic) ImGui::SetItemTooltip(tr("Only the newest %zu automatic ones are kept", "自动备份只保留最近 %zu 份"), saves::Store::kAutomatic);
        if (ImGui::MenuItem(tr("Open folder", "打开文件夹"))) open_folder(folder_ / script::from_utf8(b.id));
        remove = ImGui::MenuItem(tr("Delete…", "删除…"));
        ImGui::EndPopup();
    }
    if (rename) new_name_ = b.name, ImGui::OpenPopup("rename");
    if (remove) ImGui::OpenPopup("delete");
    if (ImGui::BeginPopup("rename")) {
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);
        bool done = ImGui::InputText("##name", &new_name_, ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::SameLine();
        done |= ImGui::Button(tr("OK", "确定"));
        if (done) {
            change([id = b.id, name = new_name_](saves::Store& store) { store.rename(id, name); });
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    if (ImGui::BeginPopup("delete")) {
        ImGui::TextUnformatted(tr("Move this backup to the recycle bin?", "把这份备份移到回收站？"));
        if (ImGui::Button(tr("Delete###go", "删除###go"))) {
            change([id = b.id](saves::Store& store) { store.remove(id); });
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button(tr("Cancel", "取消"))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    ImGui::PopID();
}

}  // namespace lens
