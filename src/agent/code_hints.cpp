#include "agent/code_hints.h"

#include <algorithm>
#include <cctype>
#include <cfloat>

#include "agent/style.h"
#include "imgui_internal.h"

namespace lens {

ImU32 color(code::Kind kind) {
    switch (kind) {
        case code::Kind::Keyword: return IM_COL32(198, 146, 233, 255);
        case code::Kind::Constant: return IM_COL32(240, 160, 110, 255);
        case code::Kind::Function: return IM_COL32(120, 180, 250, 255);
        case code::Kind::Number: return IM_COL32(240, 160, 110, 255);
        case code::Kind::Text: return IM_COL32(155, 205, 130, 255);
        case code::Kind::Comment: return IM_COL32(125, 135, 150, 255);
    }
    return IM_COL32_WHITE;
}

float width(const char* begin, const char* end) { return ImGui::GetFont()->CalcTextSizeA(ImGui::GetFontSize(), FLT_MAX, 0, begin, end).x; }

void CodeHints::close() {
    hints_.open = hints_.moved = hints_.forced = false;
    hints_.shown.clear();
}

bool CodeHints::apply(ImGuiInputTextCallbackData* data) {
    const auto clamp = [&](std::size_t at) { return static_cast<int>(std::min(at, static_cast<std::size_t>(data->BufTextLen))); };
    const Action action = std::exchange(action_, Action::None);
    if (action == Action::Accept) {
        const int begin = clamp(accepted_.begin), end = clamp(accepted_.end);
        data->DeleteChars(begin, end - begin);
        data->InsertChars(begin, accepted_.text.c_str());
        data->CursorPos = begin + static_cast<int>(accepted_.text.size() - accepted_.back);
    } else if (action == Action::Stay) data->CursorPos = clamp(hints_.cursor);
    else return false;
    data->SelectionStart = data->SelectionEnd = data->CursorPos;
    return true;
}

// While the list is there, some keys are for it. The text field must not see them.
void CodeHints::keys(const std::string& text) {
    const ImGuiIO& io = ImGui::GetIO();
    const ImGuiID mine = ImGui::GetID(list_.c_str());
    const auto taken = [&](ImGuiKey key, bool repeat = true) {
        if (!ImGui::IsKeyPressed(key, repeat)) return false;
        ImGui::SetKeyOwner(key, mine, ImGuiInputFlags_LockThisFrame);
        return true;
    };
    if (io.KeyCtrl && !io.KeyAlt && taken(ImGuiKey_Space, false)) {
        hints_.forced = true;
        hints_.text.clear();
        hints_.owner = nullptr;
        return;
    }
    const bool listed = hints_.open && !hints_.shown.empty();
    if ((listed || hints_.call_open) && taken(ImGuiKey_Escape, false)) {
        if (listed) close();
        else hints_.call_open = false;
    }
    if (!hints_.open || hints_.shown.empty() || io.KeyCtrl || io.KeyShift || io.KeyAlt) return;
    const int count = static_cast<int>(hints_.shown.size());
    int by = 0;
    if (taken(ImGuiKey_DownArrow)) by = 1;
    if (taken(ImGuiKey_UpArrow)) by = -1;
    if (taken(ImGuiKey_PageDown)) by = std::min(9, count - 1 - hints_.chosen);
    if (taken(ImGuiKey_PageUp)) by = -std::min(9, hints_.chosen);
    if (by) {
        hints_.chosen = (hints_.chosen + by + count) % count;
        hints_.moved = true;
        action_ = Action::Stay;  // the text field claims the arrow keys for itself
    }
    // Enter after a plain word begins a new line, as one would expect, unless something was picked with the arrow keys.
    const code::Item& item = answer_.items[static_cast<std::size_t>(hints_.shown[static_cast<std::size_t>(hints_.chosen)])];
    const bool clear = enter_ == Enter::Accepts && (hints_.moved || (hints_.query.what != code::Query::What::Word && item.label != hints_.query.typed));
    if (taken(ImGuiKey_Tab, false) || (clear && (taken(ImGuiKey_Enter, false) || taken(ImGuiKey_KeypadEnter, false)))) accept(text, hints_.chosen);
}

void CodeHints::accept(const std::string& whole, int shown) {
    const code::Item& item = answer_.items[static_cast<std::size_t>(hints_.shown[static_cast<std::size_t>(shown)])];
    const std::size_t end = std::min(hints_.cursor, whole.size());
    auto [text, back] = code::insertion(item, hints_.query, end < whole.size() ? whole[end] : '\0');
    accepted_.begin = hints_.query.begin;
    if (hints_.query.what == code::Query::What::Member && item.method && hints_.query.dot == '.' && accepted_.begin && whole[accepted_.begin - 1] == '.') {
        --accepted_.begin;  // methods are called with a colon
        text = ":" + text;
    }
    accepted_.end = end;
    accepted_.text = std::move(text);
    accepted_.back = back;
    action_ = Action::Accept;
    close();
}

bool CodeHints::draw(const Field& f) {
    ask(f);
    return show(f);
}

// Finds out what is being written at the cursor.
void CodeHints::look(const Field& f, bool forced) {
    using W = code::Query::What;
    code::Query& q = hints_.query;
    q = {};
    if (f.begin != f.end) return;
    const std::size_t cursor = hints_.cursor, skip = f.before.size();
    q = code::look(skip ? f.before + f.text : f.text, skip + cursor);
    if (forced && q.what == W::Nothing && !q.quote && (!cursor || !std::isalnum(static_cast<unsigned char>(f.text[cursor - 1])))) {
        q = code::look(f.before + f.text.substr(0, cursor) + "_", skip + cursor + 1);  // all that could stand here
        q.typed.clear();
        q.begin = skip + cursor;
        if (q.what != W::Word) q = {};
    }
    q.begin = q.begin > skip ? q.begin - skip : 0;
}

// Looks at the text when it or the cursor has changed, and asks the game if that is a new question.
void CodeHints::ask(const Field& f) {
    using W = code::Query::What;
    if (Answer a; answer_job_.take(a)) answer_ = std::move(a);
    if (CallAnswer a; call_job_.take(a)) call_answer_ = std::move(a);
    const std::size_t cursor = std::min(f.end, f.text.size());
    Hints& h = hints_;
    bool looked = false;
    if (f.active && (h.owner != f.owner || h.cursor != cursor || h.text.size() != f.text.size() || h.text != f.text)) {
        // Typing opens the list; moving about, pasting and undoing do not.
        const bool same = h.owner == f.owner;
        const bool typed = same && !quiet_ && ((cursor > h.cursor && cursor - h.cursor <= 4 && f.text.size() == h.text.size() + (cursor - h.cursor)) ||
                                               (h.open && cursor + 1 == h.cursor && f.text.size() + 1 == h.text.size()));
        const bool accepted = !accepted_.text.empty(), forced = h.forced;
        looked = true;
        accepted_.text.clear();
        h.owner = f.owner;
        h.cursor = cursor;
        h.text = f.text;
        look(f, forced);
        const bool enough = h.query.what != W::Word || h.query.typed.size() >= 2 || forced;
        if (h.query.what == W::Nothing || !enough || accepted || (!typed && !forced)) close();
        else {
            h.open = true;
            h.forced = forced;
            h.moved = false;
            h.chosen = h.first = 0;
        }
        if (typed || forced || accepted) h.call_open = h.query.called;
        else if (!h.query.called || !same) h.call_open = false;
    }
    quiet_ = false;
    // A click on the list takes the keyboard from the text before the list has seen it.
    const ImGuiWindow* under = ImGui::GetCurrentContext()->HoveredWindow;
    const bool on_list = under && under == ImGui::FindWindowByName(list_.c_str()) && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
    if (!f.active && !f.coming && !on_list && action_ != Action::Accept) {
        close();
        h.call_open = false;
    }
    if (!h.owner || (!h.open && !h.call_open)) return;
    const double now = ImGui::GetTime();
    if (h.open) {
        const std::string key = h.query.key();
        // Classes come and go, so an old answer is not used again.
        if (h.query.what == W::Word) {
            if (looked || answer_.key != key) {  // needs no game
                answer_job_.cancel();
                asked_ = key;
                answer_ = {key, code::words(h.query)};
            }
        } else if (completer_ && (key != asked_ || now - h.asked > 20)) {
            asked_ = key;
            h.asked = now;
            answer_job_.start([c = completer_, q = h.query, folders = f.folders, key] { return Answer{key, c->items(q, folders)}; });
        }
    }
    if (h.call_open && completer_) {
        const std::string key = h.query.call_key();
        if (key != call_asked_) {
            call_asked_ = key;
            call_job_.start([c = completer_, q = h.query, folders = f.folders, key] { return CallAnswer{key, c->signatures(q, folders)}; });
        }
    }
}

bool CodeHints::show(const Field& f) {
    bool back = false;
    Hints& h = hints_;
    const float height = ImGui::GetFontSize();
    const ImVec2 screen = ImGui::GetIO().DisplaySize;
    const auto place = [&](std::size_t at) { return f.place(std::min(at, f.text.size())); };
    const auto visible = [&](ImVec2 p) { return p.y >= f.area.y - height && p.y < f.area.w && p.x >= f.area.x - 1 && p.x < f.area.z; };
    constexpr ImGuiWindowFlags kFlags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav;
    const float limit = std::min(height * 44, screen.x - 16);

    bool below = true;  // where the list is
    if (h.open && answer_.key == h.query.key()) {
        if (!h.moved) h.shown = code::choose(answer_.items, h.query.typed);
        // Nothing to add when the only thing that fits is there already.
        if (h.shown.size() == 1 && answer_.items[static_cast<std::size_t>(h.shown[0])].label == h.query.typed && !answer_.items[static_cast<std::size_t>(h.shown[0])].call) h.shown.clear();
        h.chosen = std::clamp(h.chosen, 0, std::max(0, static_cast<int>(h.shown.size()) - 1));
    } else h.shown.clear();
    const ImVec2 at = place(h.query.begin);
    if (h.open && !h.shown.empty() && visible(at)) {
        constexpr int kRows = 10;
        const int count = static_cast<int>(h.shown.size()), rows = std::min(count, kRows);
        const auto item = [&](int i) -> const code::Item& { return answer_.items[static_cast<std::size_t>(h.shown[static_cast<std::size_t>(i)])]; };
        if (h.chosen < h.first) h.first = h.chosen;
        if (h.chosen >= h.first + kRows) h.first = h.chosen - kRows + 1;
        h.first = std::clamp(h.first, 0, count - rows);
        const auto wide = [](const std::string& s) { return width(s.data(), s.data() + s.size()); };
        float labels = height * 6, details = 0;
        for (int i = h.first; i < h.first + rows; ++i) labels = std::max(labels, wide(item(i).label)), details = std::max(details, wide(item(i).detail));
        const float icon = height * 1.4f, gap = height;
        labels = std::min(labels, limit * 0.7f);
        const float full = std::min(icon + labels + (details > 0 ? gap + details : 0) + height, limit);
        const std::string& about = item(h.chosen).doc;
        const float row = height * 1.25f, padding = 4;
        const float text_height = about.empty() ? 0 : ImGui::CalcTextSize(about.c_str(), nullptr, false, std::max(full, height * 24) - 2 * padding).y + 2 * padding;
        const ImVec2 size(std::max(full, about.empty() ? 0.0f : height * 24), row * static_cast<float>(rows) + 2 * padding + text_height);
        below = at.y + height * 1.2f + size.y <= screen.y || at.y < size.y;
        const ImVec2 corner(std::clamp(at.x - icon - padding, 0.0f, std::max(0.0f, screen.x - size.x)), below ? at.y + height * 1.2f : at.y - size.y - 2);
        ImGui::SetNextWindowPos(corner);
        ImGui::SetNextWindowSize(size);
        ImGui::SetNextWindowBgAlpha(0.97f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(1, 1));
        if (ImGui::Begin(list_.c_str(), nullptr, kFlags)) {
            ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
            const bool hovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
            if (hovered && ImGui::GetIO().MouseWheel != 0) {
                h.first = std::clamp(h.first - static_cast<int>(ImGui::GetIO().MouseWheel * 3), 0, count - rows);
                h.chosen = std::clamp(h.chosen, h.first, h.first + rows - 1);
                h.moved = true;
            }
            ImDrawList* list = ImGui::GetWindowDrawList();
            int clicked = -1;
            for (int i = 0; i < rows; ++i) {
                const int n = h.first + i;
                const code::Item& x = item(n);
                const ImVec2 a(corner.x, corner.y + padding + row * static_cast<float>(i)), b(corner.x + size.x, a.y + row);
                const bool under = hovered && ImGui::IsMouseHoveringRect(a, b, false);
                if (n == h.chosen) list->AddRectFilled(a, b, IM_COL32(70, 110, 170, 170));
                else if (under) list->AddRectFilled(a, b, IM_COL32(255, 255, 255, 25));
                if (under && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) clicked = n;
                using IK = code::Item::Kind;
                const char* mark = x.kind == IK::Class ? "C" : x.kind == IK::Method || x.kind == IK::Function ? "f" : x.kind == IK::Field ? "." : x.kind == IK::Module ? "m" : x.kind == IK::Keyword ? "k" : "x";
                const code::Kind shade = x.kind == IK::Class ? code::Kind::Number : x.kind == IK::Method || x.kind == IK::Function ? code::Kind::Function : x.kind == IK::Keyword ? code::Kind::Keyword : code::Kind::Text;
                const float y = a.y + (row - height) / 2;
                list->AddText(ImVec2(a.x + height * 0.5f, y), color(shade), mark);
                list->PushClipRect(a, ImVec2(a.x + icon + labels, b.y), true);
                list->AddText(ImVec2(a.x + icon, y), IM_COL32(225, 228, 233, 255), x.label.c_str());
                list->PopClipRect();
                list->PushClipRect(a, ImVec2(b.x - 4, b.y), true);
                list->AddText(ImVec2(a.x + icon + std::min(labels, limit) + gap, y), ImGui::GetColorU32(kDim), x.detail.c_str());
                list->PopClipRect();
            }
            if (count > rows) {
                const float all = row * static_cast<float>(rows), part = std::max(all * static_cast<float>(rows) / static_cast<float>(count), 8.0f);
                const float y = corner.y + padding + (all - part) * static_cast<float>(h.first) / static_cast<float>(count - rows);
                list->AddRectFilled(ImVec2(corner.x + size.x - 3, y), ImVec2(corner.x + size.x, y + part), IM_COL32(255, 255, 255, 90));
            }
            if (!about.empty()) {
                const float y = corner.y + 2 * padding + row * static_cast<float>(rows);
                list->AddLine(ImVec2(corner.x, y - padding / 2), ImVec2(corner.x + size.x, y - padding / 2), IM_COL32(255, 255, 255, 40));
                list->AddText(ImGui::GetFont(), height, ImVec2(corner.x + padding, y), ImGui::GetColorU32(kDim), about.c_str(), nullptr, size.x - 2 * padding);
            }
            if (clicked >= 0) {
                accept(f.text, clicked);
                back = true;  // the click has taken the keyboard from the text
            }
        }
        ImGui::End();
        ImGui::PopStyleVar(2);
    }

    // What the call around the cursor takes, on the other side of the line.
    if (!h.call_open || !f.active || call_answer_.key != h.query.call_key() || call_answer_.signatures.empty()) return back;
    const ImVec2 caret = place(h.cursor);
    if (!visible(caret)) return back;
    const auto& all = call_answer_.signatures;
    const std::size_t lines = std::min<std::size_t>(all.size(), 4);
    const bool listed = h.open && !h.shown.empty(), over = !listed || below, room = caret.y > height * 6;
    if (listed && over && !room) return back;  // no place besides the list
    const auto wide = [](const std::string& s) { return width(s.data(), s.data() + s.size()); };
    const float inside = limit - 12;
    float widest = all[0].doc.empty() ? 0 : ImGui::CalcTextSize(all[0].doc.c_str()).x;
    for (std::size_t i = 0; i < lines; ++i) {
        float line = wide(all[i].before + "()" + all[i].after);
        for (const auto& p : all[i].params) line += wide(p + ", ");
        widest = std::max(widest, line);
    }
    ImGui::SetNextWindowBgAlpha(0.97f);
    ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0), ImVec2(limit, screen.y));
    ImGui::SetNextWindowPos(ImVec2(std::max(0.0f, std::min(caret.x, screen.x - std::min(widest, inside) - 16)), over && room ? caret.y - 3 : caret.y + height * 1.2f), 0, ImVec2(0, over && room ? 1.0f : 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6, 4));
    if (ImGui::Begin(call_.c_str(), nullptr, kFlags | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs)) {
        ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
        for (std::size_t i = 0; i < lines; ++i) {
            const auto& s = all[i];
            // Long lists of parameters go on in the next line.
            float used = wide(s.before + "(");
            const auto next = [&](const std::string& text) {
                if (used + wide(text) > inside) {
                    used = height * 2;
                    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + used);
                } else ImGui::SameLine(0, 0);
                used += wide(text);
            };
            ImGui::TextUnformatted((s.before + "(").c_str());
            for (std::size_t p = 0; p < s.params.size(); ++p) {
                const bool here = static_cast<int>(p) == h.query.argument || (s.params[p] == "..." && h.query.argument > static_cast<int>(p));
                next(p + 1 < s.params.size() ? s.params[p] + ", " : s.params[p]);
                ImGui::TextColored(here ? kWarn : ImGui::GetStyleColorVec4(ImGuiCol_Text), "%s", s.params[p].c_str());
                if (p + 1 < s.params.size()) {
                    ImGui::SameLine(0, 0);
                    ImGui::TextUnformatted(", ");
                }
            }
            next(")" + s.after);
            ImGui::TextUnformatted((")" + s.after).c_str());
        }
        if (all.size() > lines) ImGui::TextColored(kDim, "+%d", static_cast<int>(all.size() - lines));
        if (!all[0].doc.empty()) {
            ImGui::PushTextWrapPos(limit - 12);
            ImGui::TextColored(kDim, "%s", all[0].doc.c_str());
            ImGui::PopTextWrapPos();
        }
    }
    ImGui::End();
    ImGui::PopStyleVar();
    return back;
}

}  // namespace lens
