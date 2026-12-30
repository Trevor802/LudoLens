#include "agent/editor_view.h"

#include <windows.h>

#include <algorithm>
#include <cfloat>
#include <fstream>

#include "agent/style.h"
#include "agent/thumbtack.h"
#include "common/language.h"
#include "imgui_internal.h"
#include "misc/cpp/imgui_stdlib.h"
#include "script/files.h"

// ImGui's own text field does the typing, the selection, undo and the clipboard. Its text is transparent;
// paint() draws the same text in color on top.
namespace lens {
namespace {

namespace fs = std::filesystem;
using State = script::ScriptInfo::State;

}  // namespace

// ---- files ----

bool EditorView::load(Document& d) {
    std::string text;
    std::error_code error;
    const auto time = fs::last_write_time(folder_ / script::from_utf8(d.file), error);
    if (error || !script::read_file(folder_ / script::from_utf8(d.file), text)) return false;
    d.crlf = text.find("\r\n") != text.npos;
    std::erase(text, '\r');
    std::erase(text, '\0');  // the text field would end there
    d.text = d.saved = std::move(text);
    d.time = time;
    d.changed_outside = false;
    d.problem.clear();
    return true;
}

bool EditorView::save(Document& d) {
    std::string out;
    for (const char c : d.text) {
        if (c == '\n' && d.crlf) out += '\r';
        out += c;
    }
    // The old version stays intact until the new one is complete.
    const fs::path path = folder_ / script::from_utf8(d.file);
    fs::path part = path;
    part += L".saving";
    std::ofstream file(part, std::ios::binary);
    file.write(out.data(), static_cast<std::streamsize>(out.size()));
    file.close();
    std::error_code error;
    if (!file || !MoveFileExW(part.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        fs::remove(part, error);
        d.problem = tr("The file could not be written", "文件写入失败");
        return false;
    }
    d.saved = d.text;
    d.time = fs::last_write_time(path, error);
    d.changed_outside = false;
    d.problem.clear();
    return true;
}

// Follows changes that other programs make to the file.
void EditorView::watch(Document& d) {
    std::error_code error;
    const auto time = fs::last_write_time(folder_ / script::from_utf8(d.file), error);
    if (error || time == d.time) return;  // a deleted file comes back when it is saved
    if (d.dirty()) {
        d.changed_outside = true;
        return;
    }
    const std::string before = d.text;
    if (!load(d) || d.text == before || &d != current_) return;
    if (ImGuiInputTextState* state = ImGui::GetInputTextState(field_)) state->ReloadUserBufAndKeepSelection();
}

void EditorView::open(const std::string& file) {
    show_ = file;
    opened_ = true;
    for (const auto& d : documents_)
        if (d->file == file) return;
    auto d = std::make_unique<Document>();
    d->file = file;
    if (!load(*d)) d->problem = tr("The file could not be read", "文件读取失败");
    documents_.push_back(std::move(d));
}

void EditorView::forget(const std::string& file) {
    std::erase_if(documents_, [&](const auto& d) {
        if (d->file != file) return false;
        if (current_ == d.get()) current_ = nullptr;
        return true;
    });
    if (show_ == file) show_.clear();
}

bool EditorView::is_unsaved(const std::string& file) const {
    return std::any_of(documents_.begin(), documents_.end(), [&](const auto& d) { return d->file == file && d->dirty(); });
}

std::vector<std::string> EditorView::unsaved() const {
    std::vector<std::string> out;
    for (const auto& d : documents_)
        if (d->dirty()) out.push_back(d->file);
    return out;
}

bool EditorView::save_all() {
    bool ok = true;
    for (const auto& d : documents_)
        if (d->dirty()) ok &= save(*d);
    return ok;
}

void EditorView::discard_all() {
    for (const auto& d : documents_) d->text = d->saved;
}

// ---- what is drawn ----

std::optional<EditorView::Request> EditorView::draw(const std::vector<script::ScriptInfo>& scripts, bool look_only, bool* take_out) {
    std::optional<Request> request;
    if (documents_.empty()) return request;
    if (ImGui::GetTime() - watched_ > 0.5) {
        watched_ = ImGui::GetTime();
        for (const auto& d : documents_) watch(*d);
    }
    if (ImGui::BeginTabBar("files", ImGuiTabBarFlags_AutoSelectNewTabs | ImGuiTabBarFlags_FittingPolicyScroll)) {
        for (const auto& pointer : documents_) {
            Document& d = *pointer;
            const auto flags = (d.dirty() ? ImGuiTabItemFlags_UnsavedDocument : 0) | (show_ == d.file ? ImGuiTabItemFlags_SetSelected : 0);
            bool keep = true;
            if (ImGui::BeginTabItem((script::shown(d.file) + "###" + d.file).c_str(), &keep, flags)) {
                if (current_ != &d) {
                    current_ = &d;
                    focus_ = true;
                    match_ = std::string::npos;
                    action_ = Action::None;
                    select(d.begin, d.end);
                }
                // Other files of a mod belong to its main script.
                const auto at = std::find_if(scripts.begin(), scripts.end(), [&](const auto& s) { return s.file == d.file || (s.mod && d.file.starts_with("../mods/" + s.mod->folder + "/")); });
                const script::ScriptInfo info = at == scripts.end() ? script::ScriptInfo{} : *at;
                if (!look_only) toolbar(d, info, request);
                if (finding_ && !look_only) find_bar(d);
                text(d, code::error_line(info.error, script::shown(d.file)));
                ImGui::EndTabItem();
            }
            if (!keep) d.close = true;
        }
        if (take_out) {
            if (ImGui::TabItemButton("     ###take out", ImGuiTabItemFlags_Trailing | ImGuiTabItemFlags_NoTooltip)) *take_out = true;
            const ImVec2 from = ImGui::GetItemRectMin(), to = ImGui::GetItemRectMax();
            draw_thumbtack(ImGui::GetWindowDrawList(), ImVec2((from.x + to.x) / 2, (from.y + to.y) / 2), ImGui::GetFontSize(), false);
            ImGui::SetItemTooltip("%s", take_out_tip());
        }
        show_.clear();
        ImGui::EndTabBar();
    }

    // Closing asks about each file with changes, one after the other.
    std::erase_if(documents_, [this](const auto& d) {
        if (!d->close || d->dirty()) return false;
        if (current_ == d.get()) current_ = nullptr;
        return true;
    });
    if (closing_.empty()) {
        for (const auto& d : documents_)
            if (d->close) closing_ = d->file;
    }
    if (!closing_.empty() && !look_only && !ImGui::IsPopupOpen("###close")) ImGui::OpenPopup("###close");
    if (ImGui::BeginPopupModal(tr("Unsaved changes###close", "有未保存的修改###close"), nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) {
        const auto at = std::find_if(documents_.begin(), documents_.end(), [&](const auto& d) { return d->file == closing_; });
        ImGui::Text(tr("Save the changes to %s?", "要保存对 %s 的修改吗？"), script::shown(closing_).c_str());
        bool done = at == documents_.end();
        if (ImGui::Button(tr("Save", "保存")) && !done) {
            if (!save(**at)) (*at)->close = false;
            done = true;
        }
        ImGui::SameLine();
        if (ImGui::Button(tr("Discard", "不保存")) && !done) {
            (*at)->text = (*at)->saved;
            done = true;
        }
        ImGui::SameLine();
        if (ImGui::Button(tr("Cancel", "取消")) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            for (const auto& d : documents_) d->close = false;
            done = true;
        }
        if (done) {
            closing_.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    return request;
}

void EditorView::run(Document& d, const script::ScriptInfo& info, std::optional<Request>& request) {
    // Saving is enough when it runs already. Starting a failed one again needs a push if nothing was changed.
    const bool changed = d.dirty();
    if ((changed || d.changed_outside) && !save(d)) return;
    if (!info.wanted || (!changed && info.state == State::Failed)) request = Request{info.file.empty() ? d.file : info.file, true};
}

void EditorView::toolbar(Document& d, const script::ScriptInfo& info, std::optional<Request>& request) {
    const bool here = ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows);  // not elsewhere in the panel
    const bool ctrl = here && ImGui::GetIO().KeyCtrl && !ImGui::GetIO().KeyAlt;
    ImGui::BeginDisabled(!d.dirty());
    if (ImGui::Button(tr("Save", "保存"))) save(d);
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("Ctrl+S");
    if (ctrl && ImGui::IsKeyPressed(ImGuiKey_S, false)) save(d);
    ImGui::SameLine();
    if (ImGui::Button(tr("Run", "运行")) || (here && ImGui::IsKeyPressed(ImGuiKey_F5, false))) run(d, info, request);
    ImGui::SetItemTooltip("%s", tr("F5: saves, and runs the new version", "F5：保存并运行新版本"));
    ImGui::SameLine();
    ImGui::BeginDisabled(!info.wanted || info.state == State::Stuck);
    if (ImGui::Button(tr("Stop", "停止"))) request = Request{info.file.empty() ? d.file : info.file, false};
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button(tr("Find", "查找")) || (ctrl && ImGui::IsKeyPressed(ImGuiKey_F, false))) {
        finding_ = focus_find_ = true;
        const std::string selected = d.text.substr(std::min(d.begin, d.text.size()), d.end - std::min(d.begin, d.end));
        if (!selected.empty() && selected.find('\n') == selected.npos) what_ = selected;
    }
    ImGui::SetItemTooltip("Ctrl+F");
    ImGui::SameLine();
    const std::size_t line = code::line_at(d.lines, std::min(d.end, d.text.size()));
    const char* state = info.state == State::Running ? tr("running", "运行中") : info.state == State::Failed ? tr("failed", "出错")
                      : info.state == State::Stuck ? tr("stuck", "卡住") : info.state == State::Starting ? tr("starting", "启动中") : tr("not running", "未运行");
    ImGui::TextColored(info.state == State::Running ? kGood : info.state == State::Stopped ? kDim : info.state == State::Starting ? kWarn : kBad, "%s", state);
    ImGui::SameLine();
    ImGui::TextColored(kDim, tr("line %d", "第 %d 行"), static_cast<int>(line + 1));

    ImGui::PushTextWrapPos(0);
    if (!d.problem.empty()) ImGui::TextColored(kBad, "%s", d.problem.c_str());
    if (!info.error.empty()) {
        ImGui::TextColored(kBad, "%s", info.error.c_str());
        const int bad = code::error_line(info.error, script::shown(d.file));
        if (bad > 0 && ImGui::IsItemHovered()) ImGui::SetTooltip(tr("Click to go to line %d", "点击跳到第 %d 行"), bad);
        if (bad > 0 && ImGui::IsItemClicked()) {
            const std::size_t at = d.lines[std::min(static_cast<std::size_t>(bad), d.lines.size()) - 1];
            focus_ = true;
            select(at, at);
        }
    }
    ImGui::PopTextWrapPos();
    if (d.changed_outside) {
        ImGui::TextColored(kWarn, "%s", tr("Another program changed this file", "这个文件被其他程序修改了"));
        ImGui::SameLine();
        if (ImGui::SmallButton(tr("Load it", "载入它"))) {
            load(d);
            if (ImGuiInputTextState* text = ImGui::GetInputTextState(field_)) text->ReloadUserBufAndKeepSelection();
        }
        ImGui::SameLine();
        if (ImGui::SmallButton(tr("Overwrite it", "用这里的覆盖"))) save(d);
    }
}

// ---- finding ----

void EditorView::find_next(Document& d, bool backwards, bool focus) {
    const std::size_t from = match_ != std::string::npos ? match_ + (backwards ? 0 : 1) : std::min(d.begin, d.end);
    match_ = code::find(d.text, what_, from, backwards);
    if (match_ == std::string::npos) return;
    if (focus) {
        focus_ = true;
        select(match_, match_ + what_.size());
    } else scroll_to_ = static_cast<int>(code::line_at(code::line_starts(d.text), match_));
}

// The field keeps the keyboard while one steps through the matches. Otherwise Enter would replace the match.
void EditorView::find_bar(Document& d) {
    if (focus_find_) ImGui::SetKeyboardFocusHere();
    focus_find_ = false;
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);
    const std::string before = what_;
    const bool enter = ImGui::InputTextWithHint("##find", tr("Find…", "查找…"), &what_, ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
    if (what_ != before) {
        match_ = std::string::npos;
        find_next(d, false, false);
    }
    if (enter) {
        find_next(d, ImGui::GetIO().KeyShift, false);
        ImGui::SetKeyboardFocusHere(-1);
    }
    ImGui::SameLine();
    if (ImGui::ArrowButton("##previous", ImGuiDir_Up)) find_next(d, true, false);
    ImGui::SameLine();
    if (ImGui::ArrowButton("##next", ImGuiDir_Down)) find_next(d, false, false);
    ImGui::SameLine();
    const bool escape = ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows) && ImGui::IsKeyPressed(ImGuiKey_Escape, false);
    if (ImGui::Button(tr("Close", "关闭")) || escape) {
        finding_ = false;
        focus_ = true;
        if (match_ != std::string::npos) select(match_, match_ + what_.size());
        else select(d.begin, d.end);
    }
    if (!what_.empty() && code::find(d.text, what_, 0, false) == std::string::npos) {
        ImGui::SameLine();
        ImGui::TextColored(kBad, "%s", tr("not found", "没有找到"));
    }
}

// ---- the text ----

void EditorView::select(std::size_t begin, std::size_t end) {
    action_ = Action::Select;
    select_begin_ = begin;
    select_end_ = end;
}

int EditorView::on_input(ImGuiInputTextCallbackData* data) {
    auto& self = *static_cast<EditorView*>(data->UserData);
    Document& d = *self.current_;
    if (data->EventFlag == ImGuiInputTextFlags_CallbackCharFilter) {
        // Pasted text also passes here, and keeps its own indentation.
        const bool enter = ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter);
        if (data->EventChar == '\n') self.newline_ = enter;
        else self.typed_ = true;
        return 0;
    }
    const auto length = static_cast<std::size_t>(data->BufTextLen);
    const auto clamp = [&](std::size_t at) { return static_cast<int>(std::min(at, length)); };
    const auto now = [&] {
        return code::Edit{std::string(data->Buf, length), static_cast<std::size_t>(std::min(data->SelectionStart, data->SelectionEnd)),
                          static_cast<std::size_t>(std::max(data->SelectionStart, data->SelectionEnd))};
    };
    const auto cursor = [&] {  // without a selection its ends may lie anywhere
        code::Edit e = now();
        if (e.begin == e.end) e.begin = e.end = static_cast<std::size_t>(data->CursorPos);
        return e;
    };
    const auto apply = [&](const code::Edit& before, const code::Edit& after) {
        if (after == before) return;
        data->DeleteChars(0, data->BufTextLen);
        data->InsertChars(0, after.text.data(), after.text.data() + after.text.size());
        data->SelectionStart = static_cast<int>(after.begin);
        data->SelectionEnd = data->CursorPos = static_cast<int>(after.end);
    };
    if (self.hints_.apply(data)) {
    } else if (data->EventFlag == ImGuiInputTextFlags_CallbackCompletion) {  // Tab
        const code::Edit e = cursor();
        if (e.begin != e.end) apply(e, code::indent_lines(e));
        else {
            const std::size_t line = e.begin ? e.text.rfind('\n', e.begin - 1) + 1 : 0;
            data->InsertChars(data->CursorPos, std::string(code::kIndent - (e.begin - line) % code::kIndent, ' ').c_str());
        }
    } else if (self.newline_ && data->CursorPos > 0 && data->Buf[data->CursorPos - 1] == '\n') {
        const std::string indent = code::indentation(std::string_view(data->Buf, length), static_cast<std::size_t>(data->CursorPos));
        if (!indent.empty()) data->InsertChars(data->CursorPos, indent.c_str());
    } else if (self.typed_) {
        const code::Edit e = cursor();
        apply(e, code::close_block(e));
    } else if (self.action_ == Action::Outdent || self.action_ == Action::Comment) {
        const code::Edit e = cursor();
        apply(e, self.action_ == Action::Outdent ? code::outdent_lines(e) : code::toggle_comment(e));
        self.action_ = Action::None;
    } else if (self.action_ == Action::Select) {
        data->SelectionStart = clamp(self.select_begin_);
        data->SelectionEnd = data->CursorPos = clamp(self.select_end_);
        self.action_ = Action::None;
    }
    // A double click also takes what follows the word, such as a parenthesis.
    if (ImGui::GetMouseClickedCount(ImGuiMouseButton_Left) == 2 && data->HasSelection()) {
        const code::Edit e = now();
        const std::size_t end = code::word_end(e.text, e.begin);
        if (end > e.begin && end < e.end) data->SelectionStart = static_cast<int>(e.begin), data->SelectionEnd = data->CursorPos = static_cast<int>(end);
    }
    self.newline_ = self.typed_ = false;
    const code::Edit after = cursor();
    d.begin = after.begin;
    d.end = after.end;
    return 0;
}

void EditorView::text(Document& d, int bad_line) {
    ImGui::PushFont(g_code_font, 0);
    const std::string digits(std::max<std::size_t>(3, std::to_string(d.lines.size()).size()), '0');
    const float gutter = width(digits.data(), digits.data() + digits.size()) + ImGui::GetFontSize();
    const ImVec2 at = ImGui::GetCursorScreenPos(), room = ImGui::GetContentRegionAvail();
    const ImVec2 size(std::max(room.x - gutter, 50.0f), std::max(room.y, 50.0f));
    ImGui::SetCursorScreenPos(ImVec2(at.x + gutter, at.y));
    ImGui::PushID(d.file.c_str());
    field_ = ImGui::GetID("##text");
    // While a mouse button is held on another window, such as the list of suggestions, that would come to nothing.
    if (focus_ && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        ImGui::SetKeyboardFocusHere();
        focus_ = false;
    }
    if (ImGui::GetActiveID() == field_) {
        const ImGuiIO& io = ImGui::GetIO();
        // Escape would take back everything typed since the field was clicked.
        ImGui::SetKeyOwner(ImGuiKey_Escape, ImGui::GetID("no escape"));
        ImGui::SetKeyOwner(ImGuiKey_Tab, field_);  // Shift+Tab must not move on to the next control
        hints_.keys(d.text);
        if (io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_Tab)) action_ = Action::Outdent;
        if (io.KeyCtrl && !io.KeyAlt && ImGui::IsKeyPressed(ImGuiKey_Slash, false)) action_ = Action::Comment;
        if (ImGui::IsKeyPressed(ImGuiKey_F3) && !what_.empty()) {
            match_ = d.begin;
            if (d.begin == d.end && !io.KeyShift && match_) --match_;
            find_next(d, io.KeyShift, true);
        }
    }
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_InputTextCursor, ImVec4(1, 1, 1, 1));
    ImGui::InputTextMultiline("##text", &d.text, size,
                              ImGuiInputTextFlags_CallbackAlways | ImGuiInputTextFlags_CallbackCompletion | ImGuiInputTextFlags_CallbackCharFilter, on_input, this);
    ImGui::PopStyleColor(2);
    const bool active = ImGui::GetActiveID() == field_;
    paint(d, ImVec2(at.x + gutter, at.y), size, gutter, active, bad_line);
    static const std::string nothing;
    CodeHints::Field field{&d, d.text, d.begin, d.end, active, focus_, nothing, {}, {}, area_};
    if (d.file.starts_with("../mods/")) {
        const fs::path mod = folder_ / script::from_utf8(d.file.substr(0, d.file.find('/', 8)));
        field.folders = {mod, mod / "lib"};
    }
    field.folders.push_back(folder_ / "lib");
    field.place = [&](std::size_t place) {
        const std::size_t line = code::line_at(d.lines, place);
        return ImVec2(origin_.x + width(d.text.data() + d.lines[line], d.text.data() + place), origin_.y + static_cast<float>(line) * ImGui::GetFontSize());
    };
    if (d.file.ends_with(".lua") && hints_.draw(field)) focus_ = true;
    ImGui::PopID();
    ImGui::PopFont();
}

void EditorView::paint(Document& d, ImVec2 at, ImVec2 size, float gutter, bool active, int bad_line) {
    if (d.shown != d.text || d.spans.empty()) {
        d.shown = d.text;
        d.spans = code::highlight(d.text);
        d.lines = code::line_starts(d.text);
    }
    const auto& children = ImGui::GetCurrentWindow()->DC.ChildWindows;
    if (children.empty()) return;
    ImGuiWindow* field = children.back();  // the one the text field has just made
    const float height = ImGui::GetFontSize();
    const ImVec2 padding = ImGui::GetStyle().FramePadding;
    if (scroll_to_ >= 0) {
        ImGui::SetScrollY(field, std::max(0.0f, (static_cast<float>(scroll_to_) + 0.5f) * height - size.y / 2));
        scroll_to_ = -1;
    }
    // The field only scrolls sideways while it is in use.
    const bool scrolled = active || ImGui::GetActiveID() == ImGui::GetWindowScrollbarID(field, ImGuiAxis_Y);
    const ImGuiInputTextState* state = scrolled ? ImGui::GetInputTextState(field_) : nullptr;
    const float left = at.x + padding.x - (state ? state->Scroll.x : 0), top = at.y + padding.y - field->Scroll.y;
    origin_ = ImVec2(left, top);
    area_ = ImVec4(at.x, at.y, at.x + size.x, at.y + size.y);
    const int last = static_cast<int>(d.lines.size()) - 1;
    const int first = std::clamp(static_cast<int>(field->Scroll.y / height), 0, last);
    const int bottom = std::clamp(static_cast<int>((field->Scroll.y + size.y) / height), 0, last);
    const char* const text = d.text.data();
    const auto line_end = [&](int line) { return line < last ? d.lines[static_cast<std::size_t>(line) + 1] - 1 : d.text.size(); };
    const std::size_t cursor_line = code::line_at(d.lines, std::min(d.end, d.text.size()));

    ImDrawList* outside = ImGui::GetWindowDrawList();
    outside->PushClipRect(ImVec2(at.x - gutter, at.y), ImVec2(at.x, at.y + size.y), true);
    for (int line = first; line <= bottom; ++line) {
        const std::string number = std::to_string(line + 1);
        const float y = top + static_cast<float>(line) * height;
        const ImVec4 shade = line + 1 == bad_line ? kBad : static_cast<std::size_t>(line) == cursor_line ? ImVec4(1, 1, 1, 1) : kDim;
        outside->AddText(ImVec2(at.x - height * 0.5f - width(number.data(), number.data() + number.size()), y), ImGui::GetColorU32(shade), number.c_str());
    }
    outside->PopClipRect();

    ImDrawList* list = field->DrawList;
    list->PushClipRect(at, ImVec2(at.x + size.x - field->ScrollbarSizes.x, at.y + size.y - field->ScrollbarSizes.y), false);
    auto span = std::lower_bound(d.spans.begin(), d.spans.end(), d.lines[static_cast<std::size_t>(first)], [](const code::Span& s, std::size_t begin) { return s.end <= begin; });
    for (int line = first; line <= bottom; ++line) {
        const std::size_t begin = d.lines[static_cast<std::size_t>(line)], end = line_end(line);
        const float y = top + static_cast<float>(line) * height;
        if (line + 1 == bad_line) list->AddRectFilled(ImVec2(at.x, y), ImVec2(at.x + size.x, y + height), IM_COL32(255, 80, 70, 45));
        if (finding_ && !what_.empty()) {
            const std::string_view whole(text + begin, end - begin);
            for (std::size_t i = 0; i + what_.size() <= whole.size();) {
                const std::size_t hit = code::find(whole.substr(i), what_, 0, false);
                if (hit == std::string_view::npos) break;
                const std::size_t from = begin + i + hit;
                const float x = left + width(text + begin, text + from);
                list->AddRectFilled(ImVec2(x, y), ImVec2(x + width(text + from, text + from + what_.size()), y + height),
                                    from == match_ ? IM_COL32(255, 190, 60, 130) : IM_COL32(255, 190, 60, 50));
                i += hit + what_.size();
            }
        }
        float x = left;
        for (std::size_t i = begin; i < end;) {
            while (span != d.spans.end() && span->end <= i) ++span;
            const bool plain = span == d.spans.end() || span->begin > i;
            const std::size_t stop = std::min(end, plain ? (span == d.spans.end() ? end : span->begin) : span->end);
            list->AddText(ImVec2(x, y), plain ? IM_COL32(225, 228, 233, 255) : color(span->kind), text + i, text + stop);
            x += width(text + i, text + stop);
            i = stop;
        }
    }
    list->PopClipRect();
}

}  // namespace lens
