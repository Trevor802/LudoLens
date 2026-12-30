#include "agent/chat_view.h"

#include <windows.h>

#include <shellapi.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "agent/style.h"
#include "common/language.h"
#include "imgui.h"
#include "misc/cpp/imgui_stdlib.h"
#include "script/files.h"
#include "script/folders.h"

namespace lens {
namespace {

using Kind = AiChat::Entry::Kind;
using Outcome = AiChat::Entry::Outcome;

const char* deed(const std::string& tool) {
    struct Name {
        const char *tool, *english, *chinese;
    };
    static constexpr Name kNames[] = {
        {"status", "Looks at the game", "查看游戏状态"},     {"search", "Searches", "搜索"},
        {"describe_class", "Reads the class", "查看类"},      {"find_objects", "Finds objects of", "查找对象"},
        {"hierarchy", "Looks at the hierarchy", "查看层级"},  {"inspect", "Inspects", "查看对象"},
        {"find_assets", "Finds assets", "查找资源"},          {"view_asset", "Looks at the asset", "查看资源"},
        {"run_lua", "Runs", "执行"},                          {"screenshot", "Takes pictures", "截图"},
        {"read_log", "Reads the log", "读取 Log"},            {"list_files", "Lists files", "列出文件"},
        {"search_files", "Searches the files for", "在文件里搜索"}, {"read_file", "Reads", "读取"},
        {"write_file", "Writes", "写入"},                     {"edit_file", "Changes", "修改"},
        {"commandExecution", "Runs a command", "执行命令"},   {"fileChange", "Changes a file", "修改文件"},
        {"create_mod", "Makes the mod", "新建 mod"},          {"set_running", "Turns on or off", "开关"}};
    for (const auto& n : kNames)
        if (tool == n.tool) return tr(n.english, n.chinese);
    return tool.c_str();
}

std::string first_line(const std::string& text) {
    const std::size_t from = text.find_first_not_of(" \r\n\t");
    if (from == text.npos) return {};
    const std::size_t end = text.find_first_of("\r\n", from);
    return text.substr(from, end - from) + (end == text.npos || text.find_first_not_of(" \r\n\t", end) == text.npos ? "" : " …");
}

// The AI is asked to do without Markdown, but does not always.
std::string plain(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '`') continue;
        if (text.compare(i, 2, "**") == 0) ++i;
        else out += text[i];
    }
    return out;
}

const char* key(AiKind kind) { return kind == AiKind::Codex ? "codex" : "claude"; }

// How hard the AI is to think. Names that are not known here are shown as they are.
std::string effort_name(const std::string& effort) {
    struct Name {
        const char *effort, *english, *chinese;
    };
    static constexpr Name kNames[] = {{"none", "None", "不思考"}, {"minimal", "Minimal", "最低"}, {"low", "Low", "低"}, {"medium", "Medium", "中"}, {"high", "High", "高"}, {"xhigh", "Very high", "很高"}, {"max", "Maximum", "最高"}, {"ultra", "Ultra", "极限"}, {"persistent", "Persistent", "持续"}};
    for (const auto& n : kNames)
        if (effort == n.effort) return tr(n.english, n.chinese);
    return effort;
}

// By its short or its exact name.
const AiModel* model_of(const AiChat::State& now, const std::string& chosen) {
    for (const auto& m : now.models)
        if (m.id == (chosen.empty() ? now.model : chosen)) return &m;
    for (const auto& m : now.models)
        if (!m.full.empty() && m.full == now.model) return &m;
    return nullptr;
}
std::string name_of(const AiChat::State& now, const std::string& model) {
    for (const auto& m : now.models)
        if ((m.id == model || m.full == model) && !m.name.empty()) return m.name;
    return model;
}

std::string time_text(std::filesystem::file_time_type time) {
    const auto ticks = static_cast<std::uint64_t>(time.time_since_epoch().count());  // the same as in a FILETIME
    const FILETIME utc{static_cast<DWORD>(ticks), static_cast<DWORD>(ticks >> 32)};
    FILETIME local;
    SYSTEMTIME s;
    FileTimeToLocalFileTime(&utc, &local);
    FileTimeToSystemTime(&local, &s);
    char text[32];
    std::snprintf(text, sizeof(text), "%02d-%02d %02d:%02d", s.wMonth, s.wDay, s.wHour, s.wMinute);
    return text;
}

// One line, cut off at the right.
void clipped(const std::string& text, float width, const ImVec4& color) {
    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImGui::PushClipRect(at, ImVec2(at.x + width, at.y + ImGui::GetTextLineHeightWithSpacing()), true);
    ImGui::GetWindowDrawList()->AddText(at, ImGui::GetColorU32(color), text.c_str());
    ImGui::PopClipRect();
    ImGui::Dummy(ImVec2(width, ImGui::GetTextLineHeight()));
}

// An entry of a menu with a smaller line below its name. `room` is left free at the right.
bool choice_row(const std::string& id, const std::string& name, const std::string& about, bool chosen, float room = 0) {
    ImGui::PushID(id.c_str());
    const float line = ImGui::GetTextLineHeight(), width = ImGui::GetContentRegionAvail().x - room;
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const bool pressed = ImGui::Selectable("##row", chosen, 0, ImVec2(width, about.empty() ? line : line * 2));
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->PushClipRect(at, ImVec2(at.x + width, at.y + line * 2), true);
    draw->AddText(at, ImGui::GetColorU32(ImGuiCol_Text), name.c_str());
    if (!about.empty()) draw->AddText(nullptr, ImGui::GetFontSize() * 0.85f, ImVec2(at.x, at.y + line), ImGui::GetColorU32(kDim), about.c_str());
    draw->PopClipRect();
    ImGui::PopID();
    return pressed;
}

float drop_width(const std::string& text) { return ImGui::CalcTextSize(text.c_str()).x + ImGui::GetStyle().FramePadding.x * 2 + ImGui::GetFrameHeight(); }

// A small drop-down without a box, as wide as its text if there is room.
bool drop(const char* id, const std::string& text, float width, float menu = 18) {
    ImGui::SetNextItemWidth(std::min(drop_width(text), width));
    ImGui::SetNextWindowSizeConstraints(ImVec2(ImGui::GetFontSize() * menu, 0), ImVec2(ImGui::GetFontSize() * 26, ImGui::GetFontSize() * 24));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, 0);
    ImGui::PushStyleColor(ImGuiCol_Button, 0);
    const bool open = ImGui::BeginCombo(id, text.c_str(), ImGuiComboFlags_HeightLargest);
    ImGui::PopStyleColor(2);
    return open;
}

}  // namespace

ChatView::ChatView(AiLink& link, std::filesystem::path chats) : link_(link), chat_(settings::beside(L"ludolens-mcp.exe")), chats_(std::move(chats)) {
    // The program that was used last, and what was chosen for each.
    const Json json = settings::read(settings::shared());
    const Json* ai = json.find("ai");
    const std::string last = ai ? ai->text_of("program") : "";
    for (const AiKind k : {AiKind::Claude, AiKind::Codex}) {
        const Json *models = ai ? ai->find("models") : nullptr, *efforts = ai ? ai->find("efforts") : nullptr;
        choices_[static_cast<int>(k)] = {models ? models->text_of(key(k)) : "", efforts ? efforts->text_of(key(k)) : ""};
    }
    const Json* own_key = ai ? ai->find("use_api_key") : nullptr;
    use_key_ = own_key && own_key->truth;
    take_program(last == "codex" ? AiKind::Codex : AiKind::Claude);
    if (last.empty() && !chat_.installed() && !programs::find(AiKind::Codex).empty()) take_program(AiKind::Codex);
}

ChatView::~ChatView() {
    keep(true);
    if (signing_in_) CloseHandle(signing_in_);
}

void ChatView::take_program(AiKind kind) {
    const Choice& c = choices_[static_cast<int>(kind)];
    has_both_ = programs::has_both(kind);
    chat_.use_key(use_key_);
    chat_.use(kind, programs::find(kind), c.model, c.effort);
    warm_ = false;
}

void ChatView::remember() const {
    settings::update(settings::shared(), [this](Json& json) {
        Json& ai = json.at("ai");
        ai.at("program") = Json::of(key(chat_.kind()));
        Json models, efforts;
        models.kind = efforts.kind = Json::Kind::Table;
        for (const AiKind k : {AiKind::Claude, AiKind::Codex}) {
            models.put(key(k), Json::of(choices_[static_cast<int>(k)].model));
            efforts.put(key(k), Json::of(choices_[static_cast<int>(k)].effort));
        }
        ai.put("models", std::move(models));
        ai.put("efforts", std::move(efforts));
        if (use_key_) ai.at("use_api_key") = Json::of(true);
        else ai.erase("use_api_key");
    });
}

void ChatView::keep(bool at_once) {
    if (chat_.take(revision_, entries_)) unsaved_ = true;
    if (!unsaved_ || (!at_once && chat_.busy() && GetTickCount64() - saved_at_ < 3000)) return;
    unsaved_ = false;
    if (std::none_of(entries_.begin(), entries_.end(), [](const AiEntry& e) { return e.kind == Kind::User; })) return;
    saved_at_ = GetTickCount64();
    if (file_.empty()) file_ = history::fresh_file(chats_);
    cannot_save_ = !history::save(file_, key(chat_.kind()), entries_);
}

// Another conversation, or a new one if there are no entries.
void ChatView::begin(std::vector<AiEntry> entries, std::filesystem::path file) {
    if (chat_.busy()) chat_.stop();
    keep(true);
    chat_.open(std::move(entries));
    chat_.take(revision_, entries_);
    unsaved_ = cannot_save_ = false;
    file_ = std::move(file);
    follow_ = focus_ = true;
}

void ChatView::draw(const ObjectPtr& selected, const std::string& label, bool look_only) {
    if (look_only) return link_.on() ? conversation(0) : consent();
    // The user has finished signing in, or has closed that window.
    if (signing_in_ && WaitForSingleObject(signing_in_, 0) == WAIT_OBJECT_0) {
        CloseHandle(std::exchange(signing_in_, nullptr));
        if (!chat_.busy()) take_program(chat_.kind());
    }
    // Tells the models, and whether the user is signed in. The chat may just be open since the last time, so not before they come near.
    if (link_.on() && !warm_ && (focus_ || ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) || ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows))) {
        warm_ = true;
        chat_.prepare();
    }
    toolbar();
    if (!link_.on()) return consent();
    const ImGuiStyle& style = ImGui::GetStyle();
    const float below = ImGui::GetTextLineHeight() * 3 + style.FramePadding.y * 2 + ImGui::GetFrameHeight() * 2 + style.ItemSpacing.y * 3 + style.WindowPadding.y * 2;
    conversation(std::max(ImGui::GetFontSize() * 4, ImGui::GetContentRegionAvail().y - below));
    composer(selected, label);
}

void ChatView::toolbar() {
    const ImGuiStyle& style = ImGui::GetStyle();
    const char *fresh = tr("New chat", "新对话"), *old = tr("History", "历史记录"), *connect = tr("Connection…", "连接…");
    float buttons = 0;
    for (const char* b : {fresh, old, connect}) buttons += ImGui::CalcTextSize(b).x + style.FramePadding.x * 2 + style.ItemSpacing.x;
    std::string title = tr("New chat", "新对话");
    for (const auto& e : entries_)
        if (e.kind == Kind::User) {
            title = first_line(e.text);
            break;
        }
    ImGui::AlignTextToFramePadding();
    clipped(title, std::max(1.0f, ImGui::GetContentRegionAvail().x - buttons), entries_.empty() ? kDim : style.Colors[ImGuiCol_Text]);
    ImGui::SameLine();
    ImGui::BeginDisabled(entries_.empty());
    if (ImGui::Button(fresh)) begin({}, {});
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("%s", tr("The AI forgets what was said. This chat stays in the history, and mods stay too", "AI 会忘记前面的对话。这次对话留在历史记录里，做好的 mod 也还在"));
    ImGui::SameLine();
    if (ImGui::Button(old)) {
        keep(true);
        past_ = history::list(chats_);
        filter_.clear();
        ImGui::OpenPopup("past");
    }
    past();
    ImGui::SameLine();
    if (ImGui::Button(connect)) ImGui::OpenPopup("others");
    others();
    ImGui::Separator();
}

// Conversations from before, in this game.
void ChatView::past() {
    const float font = ImGui::GetFontSize();
    ImGui::SetNextWindowSize(ImVec2(font * 24, 0));
    if (!ImGui::BeginPopup("past")) return;
    if (past_.empty()) ImGui::TextColored(kDim, "%s", tr("No chats in this game yet", "这个游戏还没有对话"));
    else {
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(-1);
        ImGui::InputTextWithHint("##filter", tr("Search titles", "搜索标题"), &filter_);
        ImGui::BeginChild("##list", ImVec2(0, std::min(font * 20, static_cast<float>(past_.size()) * (ImGui::GetTextLineHeight() * 2 + ImGui::GetStyle().ItemSpacing.y) + font * 0.5f)));
        const float room = ImGui::CalcTextSize(tr("Delete", "删除")).x + ImGui::GetStyle().FramePadding.x * 2 + ImGui::GetStyle().ItemSpacing.x;
        for (std::size_t i = 0; i < past_.size(); ++i) {
            const history::Chat& c = past_[i];
            if (!contains(c.title, filter_)) continue;
            ImGui::PushID(static_cast<int>(i));
            const bool here = c.file == file_;
            if (choice_row("open", c.title, time_text(c.changed) + "  " + AiChat::name(c.program == "codex" ? AiKind::Codex : AiKind::Claude), here, room)) {
                std::vector<AiEntry> entries;
                if (!here && history::load(c.file, entries)) begin(std::move(entries), c.file);
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            const bool gone = ImGui::SmallButton(tr("Delete", "删除"));
            ImGui::SetItemTooltip("%s", tr("Moves this chat to the recycle bin", "把这次对话移到回收站"));
            ImGui::PopID();
            if (gone && script::recycle(c.file)) {
                if (here) {
                    chat_.reset();
                    chat_.take(revision_, entries_);
                    unsaved_ = false;
                    file_.clear();
                }
                past_.erase(past_.begin() + static_cast<std::ptrdiff_t>(i));
                break;
            }
        }
        ImGui::EndChild();
    }
    ImGui::EndPopup();
}

// Which AI answers.
void ChatView::choose_program(const AiChat::State& now) {
    if (drop("##program", std::string(AiChat::name(chat_.kind())) + (now.by_key ? " · API" : ""), ImGui::GetFontSize() * 11)) {
        if (ImGui::IsWindowAppearing())
            for (const AiKind k : {AiKind::Claude, AiKind::Codex}) installed_[static_cast<int>(k)] = !programs::find(k).empty();
        for (const AiKind k : {AiKind::Claude, AiKind::Codex}) {
            const bool here = k == chat_.kind();
            const std::string about = !installed_[static_cast<int>(k)] ? tr("Not installed", "没有安装")
                                      : !here                          ? tr("Uses your own account", "用你自己的账号")
                                      : now.signed_out                 ? tr("Not signed in", "没有登录")
                                      : now.by_key                     ? tr("Paid by use, with an API key", "用 API key，按用量收费")
                                      : !now.plan.empty()              ? tr("Subscription: ", "订阅：") + now.plan
                                                                       : tr("Uses your own account", "用你自己的账号");
            if (choice_row(key(k), AiChat::name(k), about, here)) {
                if (!here) {
                    take_program(k);
                    remember();
                }
                focus_ = true;
                ImGui::CloseCurrentPopup();
            }
        }
        if (has_both_) {
            ImGui::Separator();
            if (ImGui::Checkbox(tr("Use the API key instead of the subscription", "用 API key，不用订阅"), &use_key_)) {
                take_program(chat_.kind());
                remember();
            }
        }
        ImGui::EndCombo();
    } else ImGui::SetItemTooltip("%s", tr("The AI program that answers. Another one is told what was said so far", "由哪个 AI 程序回答。换一个后，会把前面的对话告诉它"));
}

void ChatView::choose_model(const AiChat::State& now, float width) {
    Choice& c = choice();
    const std::string shown = name_of(now, now.model.empty() ? c.model : c.model.empty() ? now.model : c.model);
    if (!drop("##model", shown.empty() ? tr("Model", "模型") : shown, width)) return ImGui::SetItemTooltip("%s", tr("Model", "模型"));
    const auto pick = [&](const std::string& model) {
        c.model = model;
        const AiModel* m = nullptr;
        for (const auto& other : now.models)
            if (other.id == model) m = &other;
        if (m && std::find(m->efforts.begin(), m->efforts.end(), c.effort) == m->efforts.end()) c.effort.clear();  // this one does not have it
        chat_.choose(c.model, c.effort);
        remember();
        focus_ = true;
        ImGui::CloseCurrentPopup();
    };
    if (choice_row("", std::string(tr("As set in ", "按程序的设置：")) + AiChat::name(chat_.kind()), name_of(now, now.own), c.model.empty())) pick({});
    if (now.models.empty()) ImGui::TextColored(kDim, "%s", now.signed_out ? tr("Sign in first", "请先登录") : tr("Asking for the models…", "正在读取模型列表…"));
    for (const auto& m : now.models) {
        if (choice_row(m.id, m.name.empty() ? m.id : m.name, m.about, c.model == m.id)) pick(m.id);
        if (!m.about.empty()) ImGui::SetItemTooltip("%s", m.about.c_str());
    }
    ImGui::EndCombo();
}

void ChatView::choose_effort(const AiChat::State& now, float width) {
    Choice& c = choice();
    const AiModel* m = model_of(now, c.model);
    if (!m || m->efforts.empty()) return;  // this model does not let one choose
    const std::string& used = now.effort.empty() ? c.effort : now.effort;
    if (!drop("##effort", tr("Thinking: ", "思考：") + (used.empty() ? std::string("–") : effort_name(used)), width, 12)) return ImGui::SetItemTooltip("%s", tr("How hard it thinks. More is slower and counts more towards your limits", "思考强度。越高越慢，也越费用量"));
    const auto pick = [&](const std::string& effort) {
        c.effort = effort;
        chat_.choose(c.model, c.effort);
        remember();
        focus_ = true;
        ImGui::CloseCurrentPopup();
    };
    if (choice_row("", std::string(tr("As set in ", "按程序的设置：")) + AiChat::name(chat_.kind()), now.own_effort.empty() ? "" : effort_name(now.own_effort), c.effort.empty())) pick({});
    for (const auto& e : m->efforts)
        if (choice_row(e, effort_name(e), {}, c.effort == e)) pick(e);
    ImGui::EndCombo();
}

// For the user's AI programs outside of the game.
void ChatView::others() {
    if (!ImGui::BeginPopup("others")) return;
    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 32);
    bool on = link_.on();
    if (ImGui::Checkbox(tr("Let AI programs on this computer use LudoLens", "允许这台电脑上的 AI 程序使用 LudoLens"), &on)) {
        if (!on) chat_.stop();
        link_.turn(on);
    }
    if (const auto [tool, seconds] = link_.last_use(); !tool.empty()) ImGui::Text(tr("Last used: %s, %d s ago", "最近一次使用：%s，%d 秒前"), tool.c_str(), seconds);
    ImGui::Separator();
    ImGui::TextUnformatted(tr("To use LudoLens from an AI program outside of the game, connect it once:", "想在游戏外的 AI 程序里使用 LudoLens，只需连接一次："));
    const std::string program = script::utf8(settings::beside(L"ludolens-mcp.exe"));
    if (ImGui::Button(tr("Copy command for Claude Code", "复制 Claude Code 的命令"))) ImGui::SetClipboardText(("claude mcp add --scope user ludolens -- \"" + program + "\"").c_str());
    if (ImGui::Button(tr("Copy command for Codex", "复制 Codex 的命令"))) ImGui::SetClipboardText(("codex mcp add ludolens -- \"" + program + "\"").c_str());
    if (ImGui::Button(tr("Copy settings for others", "复制其他程序的设置"))) ImGui::SetClipboardText(("{\n  \"mcpServers\": {\n    \"ludolens\": { \"command\": " + Json::quote(program) + " }\n  }\n}\n").c_str());
    ImGui::PopTextWrapPos();
    ImGui::EndPopup();
}

void ChatView::consent() {
    ImGui::PushTextWrapPos(0);
    ImGui::TextUnformatted(tr("Tell an AI what you want in the game, and it looks up the classes, writes the script and tries it out.", "告诉 AI 你想在游戏里做什么，它会自己查类、写脚本、试运行。"));
    ImGui::Spacing();
    ImGui::TextColored(kWarn, "%s", tr("It can then take pictures of the game, run code in it and write mods, and that code can do whatever the game can, also with your files. "
                                       "What it reads and sees goes to the provider of the AI. This also lets in other AI programs on this computer, and stays on for the next time.",
                                       "打开后，它可以给游戏截图、在游戏里执行代码和编写 mod，这些代码能做游戏程序能做的任何事，包括读写你的文件。"
                                       "它读到和看到的内容会发给 AI 的服务商。这台电脑上的其他 AI 程序也能连接，下次也会保持打开。"));
    ImGui::PopTextWrapPos();
    ImGui::Spacing();
    bool on = false;
    if (ImGui::Checkbox(tr("Let AI programs on this computer use LudoLens", "允许这台电脑上的 AI 程序使用 LudoLens"), &on)) {
        link_.turn(true);
        focus_ = true;
    }
    if (const std::string error = link_.error(); !error.empty()) ImGui::TextColored(kBad, "%s", error.c_str());
}

void ChatView::conversation(float height) {
    ImGui::BeginChild("##conversation", ImVec2(0, height));
    ImGui::PushTextWrapPos(0);
    if (!chat_.installed()) {
        const bool claude = chat_.kind() == AiKind::Claude;
        ImGui::TextUnformatted(claude ? tr("This needs Claude Code on this computer, signed in with your Claude account. No API key is needed. You can also choose Codex below.", "这需要电脑上装有 Claude Code，并登录了你的 Claude 账号，不需要 API key。也可以在下面换成 Codex。")
                                      : tr("This needs Codex on this computer, signed in with your ChatGPT account. No API key is needed. You can also choose Claude Code below.", "这需要电脑上装有 Codex，并登录了你的 ChatGPT 账号，不需要 API key。也可以在下面换成 Claude Code。"));
        if (ImGui::Button(tr("How to install it", "查看安装方法"))) ShellExecuteW(nullptr, L"open", claude ? L"https://code.claude.com/docs/en/setup" : L"https://github.com/openai/codex", nullptr, nullptr, SW_SHOWNORMAL);
        ImGui::SameLine();
        if (ImGui::Button(tr("Look again", "重新检查"))) take_program(chat_.kind());
    } else if (entries_.empty()) {
        ImGui::TextColored(kDim, tr("For example:\n- Which variable holds my health?\n- A ring of dust around my feet when I land\n- Make the selected object twice as large\n\nIt uses your own %s and counts towards its limits. Saved games can be changed by what it does, so copy important ones first.",
                                          "例如：\n- 我的血量存在哪个变量里？\n- 我落地时脚下冒一圈灰尘\n- 把选中的物体变大两倍\n\n用的是你自己的 %s，算在它的用量里。它的改动可能进存档，重要的存档请先备份。"), AiChat::name(chat_.kind()));
    }
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        ImGui::BeginGroup();
        entry(entries_[i]);
        ImGui::EndGroup();
        if (ImGui::IsItemHovered() && ImGui::IsMouseReleased(ImGuiMouseButton_Right)) ImGui::OpenPopup("copy");
        if (ImGui::BeginPopup("copy")) {
            if (ImGui::MenuItem(tr("Copy", "复制"))) ImGui::SetClipboardText((entries_[i].kind == Kind::Tool ? entries_[i].detail : entries_[i].text).c_str());
            ImGui::EndPopup();
        }
        ImGui::PopID();
    }
    if (chat_.busy()) ImGui::TextColored(kDim, chat_.stopping() ? tr("Stopping… %d s", "正在停止… %d 秒") : tr("Working… %d s", "正在处理… %d 秒"), chat_.seconds());
    if (chat_.installed() && !chat_.busy() && (signing_in_ || chat_.state().signed_out)) sign_in();
    if (cannot_save_) ImGui::TextColored(kWarn, "%s", tr("This chat could not be saved", "这次对话没能保存"));
    ImGui::PopTextWrapPos();
    // Follows what is written, unless the user has scrolled up.
    if (follow_) ImGui::SetScrollHereY(1);
    if (ImGui::GetIO().MouseWheel != 0 && ImGui::IsWindowHovered()) follow_ = false;
    if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 1) follow_ = true;
    ImGui::EndChild();
}

void ChatView::sign_in() {
    const char* const name = AiChat::name(chat_.kind());
    ImGui::Spacing();
    if (signing_in_) {
        ImGui::TextUnformatted(tr("Sign in in the browser. If it did not open, look at the window with the black background.", "请在浏览器里登录。浏览器没打开的话，看一下那个黑色窗口。"));
        return;
    }
    if (entries_.empty()) ImGui::Text(tr("%s is not signed in yet.", "%s 还没有登录。"), name);
    if (ImGui::Button(tr("Sign in", "登录"))) {
        signing_in_ = programs::sign_in(chat_.kind(), chat_.program());
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("Check again", "重新检查"))) take_program(chat_.kind());
    ImGui::TextColored(kDim, tr("Opens the sign-in of %s itself, with your own subscription. LudoLens does not see your account.", "打开的是 %s 自己的登录，用你自己的订阅账号。LudoLens 看不到你的账号。"), name);
}

void ChatView::entry(const AiChat::Entry& e) {
    switch (e.kind) {
        case Kind::User:
            ImGui::Spacing();
            ImGui::TextColored(kGood, "%s", tr("You", "你"));
            if (!e.detail.empty()) {
                ImGui::SameLine();
                ImGui::TextColored(kDim, "%s", e.detail.c_str());
            }
            ImGui::TextUnformatted(e.text.c_str());
            ImGui::Spacing();
            break;
        case Kind::Ai: ImGui::TextUnformatted(plain(e.text).c_str()); break;
        case Kind::Note: ImGui::TextColored(kDim, "%s", e.text.c_str()); break;
        case Kind::Error: ImGui::TextColored(kBad, "%s", e.text.c_str()); break;
        case Kind::Tool: {
            // One line each; the rest is in the tooltip.
            const std::string line = std::string(e.outcome == Outcome::Bad ? "× " : "· ") + deed(e.text) + " " + first_line(e.detail);
            const ImVec2 at = ImGui::GetCursorScreenPos();
            ImGui::PushTextWrapPos(-1);
            ImGui::PushClipRect(at, ImVec2(at.x + ImGui::GetContentRegionAvail().x, at.y + ImGui::GetTextLineHeightWithSpacing()), true);
            ImGui::TextColored(e.outcome == Outcome::Bad ? kWarn : kDim, "%s", line.c_str());
            ImGui::PopClipRect();
            ImGui::PopTextWrapPos();
            if (const std::string file = history::file_of(e.text, e.detail); !file.empty() && e.outcome != Outcome::Bad) {
                const ImVec2 from = ImGui::GetItemRectMin(), to = ImGui::GetItemRectMax();
                ImGui::GetWindowDrawList()->AddLine(ImVec2(from.x, to.y), ImVec2(std::min(to.x, at.x + ImGui::GetContentRegionAvail().x), to.y), ImGui::GetColorU32(ImGuiCol_TextDisabled));
                if (ImGui::IsItemHovered()) {
                    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                    ImGui::SetTooltip("%s", tr("Click to open it in the editor", "点击在编辑器中打开"));
                }
                if (ImGui::IsItemClicked()) file_to_open_ = file;
            } else if (!e.detail.empty() && ImGui::IsItemHovered()) {
                ImGui::BeginTooltip();
                ImGui::PushTextWrapPos(ImGui::GetFontSize() * 40);
                ImGui::TextUnformatted(e.detail.c_str(), e.detail.c_str() + std::min<std::size_t>(e.detail.size(), 3000));
                ImGui::PopTextWrapPos();
                ImGui::EndTooltip();
            }
            break;
        }
    }
}

void ChatView::composer(const ObjectPtr& selected, const std::string& label) {
    const ImGuiStyle& style = ImGui::GetStyle();
    const AiChat::State now = chat_.state();
    const auto blank = [&] { return text_.find_first_not_of(" \r\n\t") == text_.npos; };
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 6);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, style.Colors[ImGuiCol_FrameBg]);
    ImGui::BeginChild("##composer", ImVec2(0, 0), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();

    ImGui::BeginDisabled(!selected);
    bool attach = attach_ && selected;
    if (ImGui::Checkbox(selected ? (tr("About: ", "附带选中的：") + label + "###attach").c_str() : tr("Nothing is selected in the panel###attach", "面板里没有选中的对象###attach"), &attach)) attach_ = attach;
    ImGui::EndDisabled();

    if (std::exchange(focus_, false)) ImGui::SetKeyboardFocusHere();
    ImGui::PushStyleColor(ImGuiCol_FrameBg, 0);
    const bool send = ImGui::InputTextMultiline("##text", &text_, ImVec2(-1, ImGui::GetTextLineHeight() * 3 + style.FramePadding.y * 2), ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CtrlEnterForNewLine | ImGuiInputTextFlags_WordWrap);
    ImGui::PopStyleColor();
    if (send) focus_ = true;  // Enter has ended the editing
    if (text_.empty() && !ImGui::IsItemActive()) {
        const ImVec2 at = ImGui::GetItemRectMin();
        ImGui::GetWindowDrawList()->AddText(ImVec2(at.x + style.FramePadding.x, at.y + style.FramePadding.y), ImGui::GetColorU32(ImGuiCol_TextDisabled), tr("Enter sends, Shift+Enter: new line", "Enter 发送，Shift+Enter 换行"));
    }

    // Below the text: who answers and how, and at the right the button.
    const float side = std::max(ImGui::CalcTextSize(tr("Send", "发送")).x, ImGui::CalcTextSize(tr("Stop", "停止")).x) + style.FramePadding.x * 4;
    const float right = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - side;
    ImGui::BeginDisabled(chat_.busy());
    choose_program(now);
    ImGui::BeginDisabled(!chat_.installed());
    const float effort = drop_width(tr("Thinking: Very high", "思考：很高"));
    ImGui::SameLine(0, 2);
    choose_model(now, std::max(ImGui::GetFontSize() * 4, right - ImGui::GetCursorPosX() - effort - style.ItemSpacing.x));
    ImGui::SameLine(0, 2);
    choose_effort(now, effort);
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    ImGui::SameLine(right);
    ImGui::BeginDisabled(!chat_.installed() || (!chat_.busy() && blank()));
    const bool pressed = ImGui::Button(chat_.busy() ? tr("Stop###send", "停止###send") : tr("Send###send", "发送###send"), ImVec2(side, 0));
    ImGui::EndDisabled();
    ImGui::EndChild();

    if (chat_.busy()) {
        if (pressed) chat_.stop();
        return;  // what was typed waits
    }
    if (!(send || pressed) || !chat_.installed() || blank()) return;
    std::string about;
    if (attach) about = "Selected in the panel: " + label + ", number " + link_.mention(selected) + " for inspect, Lens.selected() in Lua";
    chat_.send(text_, about, attach ? label : "");
    text_.clear();
    follow_ = focus_ = true;
}

}  // namespace lens
