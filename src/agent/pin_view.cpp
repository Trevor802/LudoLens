#include "agent/pin_view.h"

#include <algorithm>
#include <cfloat>
#include <cstdio>

#include "agent/style.h"
#include "common/language.h"

namespace lens {
namespace {

constexpr float kRanges[] = {10, 30, 120};  // seconds
// Colours that stay apart on a dark background for the colour-blind as well.
constexpr ImU32 kColours[Pin::kSeries] = {IM_COL32(0x33, 0x8c, 0xed, 255), IM_COL32(0xe7, 0x66, 0x24, 255), IM_COL32(0x00, 0xa8, 0x88, 255), IM_COL32(0xd2, 0x8e, 0x05, 255)};

const char* series_name(const Pin& pin, std::size_t i) {
    static constexpr const char *kAxes[] = {"x", "y", "z", "w"}, *kColour[] = {"r", "g", "b", "a"}, *kRest[] = {"1", "2", "3", "4"};
    const std::string& type = pin.source.field.type;
    if (type.starts_with("UnityEngine.Vector") || type == "UnityEngine.Quaternion") return kAxes[i];
    static constexpr const char *kTurn[] = {"pitch", "yaw", "roll", "4"}, *kBytes[] = {"b", "g", "r", "a"};
    if (type == "Vector" || type == "Vector2D" || type == "Vector4" || type == "Quat") return kAxes[i];  // Unreal's
    if (type == "Rotator") return kTurn[i];
    if (type == "Color") return kBytes[i];
    return type == "UnityEngine.Color" || type == "LinearColor" ? kColour[i] : kRest[i];
}

// What was true at that time: the last point that is not later.
const Pin::Point& point_at(const Pin& pin, double time) {
    const auto after = std::upper_bound(pin.points.begin(), pin.points.end(), time, [](double t, const Pin::Point& p) { return t < p.time; });
    return after == pin.points.begin() ? *after : *std::prev(after);
}

std::string first_line(const std::string& text) {
    const auto end = text.find_first_of("\r\n");
    return end == text.npos ? text : text.substr(0, end) + " …";
}

}  // namespace

void PinView::update() {
    if (std::vector<Pin::Reading> readings; job_.take(readings) && !paused_) {
        if (!readings.empty()) now_ = readings.front().time;
        pins_.update(std::move(readings));
    }
    if (paused_ || job_.pending()) return;
    if (auto requests = pins_.requests(); !requests.empty()) job_.start([reader = reader_, requests = std::move(requests)] { return reader->read(requests); });
}

bool PinView::box(const std::string& owner, const Pin::Source& source, const std::vector<Link>& chain) {
    const Pin* pin = pins_.find(source);
    bool pinned = pin != nullptr, added = false;
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0, 0));
    if (ImGui::Checkbox("##pin", &pinned)) {
        if (pin) pins_.remove(pin->id);
        else pins_.add(owner, source, chain), added = true;
    }
    ImGui::PopStyleVar();
    ImGui::SetItemTooltip("%s", tr("Follow it under Variables: curve and record of changes", "加入变量监视：显示曲线并记录每次变化"));
    return added;
}

void PinView::toolbar() {
    const float font = ImGui::GetFontSize();
    ImGui::Checkbox(tr("Pause", "暂停记录"), &paused_);
    ImGui::SetItemTooltip("%s", tr("Stops reading the values. The game keeps running", "停止读取这些值，游戏照常运行"));
    ImGui::SameLine();
    char label[32];
    const auto seconds = [&](int i) { std::snprintf(label, sizeof(label), tr("%.0f s", "%.0f 秒"), static_cast<double>(kRanges[i])); return label; };
    ImGui::SetNextItemWidth(font * 5);
    if (ImGui::BeginCombo("##range", seconds(range_))) {
        for (int i = 0; i < IM_ARRAYSIZE(kRanges); ++i)
            if (ImGui::Selectable(seconds(i), i == range_)) range_ = i;
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("%s", tr("Time range of the curves", "曲线显示的时间范围"));
    ImGui::SameLine();
    if (ImGui::Button(tr("Clear records", "清空记录"))) pins_.clear_records();
    ImGui::SameLine();
    if (ImGui::Button(tr("Remove all", "全部移除"))) pins_.clear();
}

ObjectPtr PinView::draw(bool look_only) {
    const float font = ImGui::GetFontSize();
    ObjectPtr follow;
    if (pins_.all().empty()) {
        ImGui::PushTextWrapPos(0);
        ImGui::TextColored(kDim, "%s", tr("Tick a field or property of an object to follow it here", "在对象的字段或属性前打勾，就会加入这里"));
        ImGui::PopTextWrapPos();
        return follow;
    }
    if (!look_only) toolbar();

    const auto chosen = [this] {
        const auto at = std::find_if(pins_.all().begin(), pins_.all().end(), [this](const Pin& p) { return p.id == selected_; });
        return at == pins_.all().end() ? nullptr : &*at;
    };
    const bool details = chosen() != nullptr;
    // Side by side where it is wide, as at the bottom of the panel.
    const ImVec2 room = ImGui::GetContentRegionAvail();
    const bool wide = room.x > font * 44;
    ImGui::BeginChild(!details ? "list" : wide ? "list beside" : "list above", !details ? ImVec2(0, 0) : wide ? ImVec2(room.x * 0.5f, 0) : ImVec2(0, room.y * 0.3f),
                      !details ? ImGuiChildFlags_None : wide ? ImGuiChildFlags_ResizeX : ImGuiChildFlags_ResizeY);
    draw_list();  // may remove some
    ImGui::EndChild();
    if (details && wide) ImGui::SameLine();
    if (const Pin* shown = details ? chosen() : nullptr) {
        const Pin& pin = *shown;
        ImGui::BeginChild("details", ImVec2(0, 0), wide ? ImGuiChildFlags_Borders : ImGuiChildFlags_None);
        if (!wide) ImGui::Separator();
        if (pin.source.object) {  // in front, as the name may be long
            ImGui::BeginDisabled(!pin.now.alive);
            if (ImGui::SmallButton(tr("Open object", "查看对象"))) follow = pin.source.object;
            ImGui::EndDisabled();
            ImGui::SameLine();
        }
        ImGui::Text("%s.%s", pin.owner.c_str(), pin.name().c_str());
        if (pin.series) draw_curve(pin, ImVec2(ImGui::GetContentRegionAvail().x, font * 7), true);
        draw_changes(pin);
        ImGui::EndChild();
    }
    return follow;
}

void PinView::draw_list() {
    if (!ImGui::BeginTable("pins", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_ScrollY)) return;
    const float font = ImGui::GetFontSize();
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("##remove", ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_NoResize, font * 1.2f);
    ImGui::TableSetupColumn(tr("Name", "名称"), ImGuiTableColumnFlags_WidthStretch, 1.4f);
    ImGui::TableSetupColumn(tr("Value", "值"), ImGuiTableColumnFlags_WidthStretch, 1.2f);
    ImGui::TableSetupColumn(tr("Curve", "曲线"), ImGuiTableColumnFlags_WidthStretch, 1.2f);
    ImGui::TableSetupColumn(tr("Changes", "变化"), ImGuiTableColumnFlags_WidthFixed, font * 3.5f);
    ImGui::TableHeadersRow();
    std::uint64_t removed = 0;
    for (const Pin& pin : pins_.all()) {
        ImGui::PushID(static_cast<int>(pin.id));
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        if (ImGui::SmallButton("×")) removed = pin.id;
        ImGui::SetItemTooltip("%s", tr("Remove", "移除"));
        ImGui::TableNextColumn();
        if (ImGui::Selectable("##row", pin.id == selected_, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap)) selected_ = pin.id == selected_ ? 0 : pin.id;
        ImGui::SetItemTooltip("%s.%s\n%s", pin.owner.c_str(), pin.name().c_str(), pin.source.field.type.c_str());
        ImGui::SameLine(0, 0);
        ImGui::TextUnformatted(pin.name().c_str());
        ImGui::SameLine();
        ImGui::TextColored(kDim, "%s", pin.owner.c_str());
        ImGui::TableNextColumn();
        const std::string value = first_line(pin.now.row.text);
        if (!pin.now.alive) {
            ImGui::TextColored(kWarn, "%s", !pin.origin ? tr("object is gone", "对象已不存在") : pin.now.rivals ? tr("several candidates", "有多个同名对象") : tr("waiting for it to return", "等待它重新出现"));
            ImGui::SetItemTooltip("%s", !pin.origin ? tr("Its record is kept. There is no way to find its successor: pin the new object yourself", "记录会保留。无法确定它的替代对象，需要重新打勾固定")
                                        : pin.now.rivals ? tr("Several objects have the same name and place, so it is not clear which one to follow: pin one of them yourself", "有多个对象的名字和位置都相同，无法确定该跟哪一个，请自己选一个打勾")
                                                         : tr("The object is gone. Once there is one with the same name and place, it is followed instead", "对象已不存在。出现名字和位置相同的对象后，会自动接着监视它"));
        }
        else if (!pin.now.error.empty()) ImGui::TextColored(kBad, "%s", pin.now.error.c_str());
        else ImGui::TextUnformatted(value.c_str());
        ImGui::TableNextColumn();
        if (pin.series) draw_curve(pin, ImVec2(ImGui::GetContentRegionAvail().x, ImGui::GetTextLineHeight()), false);
        ImGui::TableNextColumn();
        ImGui::Text("%llu", static_cast<unsigned long long>(pin.changes));
        ImGui::PopID();
    }
    ImGui::EndTable();
    if (removed) pins_.remove(removed);
}

// Lines between the readings, with the lowest and highest value of the time range at the edges.
void PinView::draw_curve(const Pin& pin, ImVec2 size, bool large) const {
    const ImVec2 corner = ImGui::GetCursorScreenPos();
    const float font = ImGui::GetFontSize();
    if (large && pin.series > 1) {  // which colour is which
        const Pin::Point* last = pin.points.empty() ? nullptr : &pin.points.back();
        for (std::size_t i = 0; i < pin.series; ++i) {
            if (i) ImGui::SameLine(0, font);
            const ImVec2 at = ImGui::GetCursorScreenPos();
            ImGui::GetWindowDrawList()->AddLine(ImVec2(at.x, at.y + font * 0.6f), ImVec2(at.x + font, at.y + font * 0.6f), kColours[i], 2);
            ImGui::Dummy(ImVec2(font, font));
            ImGui::SameLine(0, font * 0.3f);
            if (last) ImGui::Text("%s  %g", series_name(pin, i), static_cast<double>(last->value[i]));
            else ImGui::TextUnformatted(series_name(pin, i));
        }
    }
    const ImVec2 from = large ? ImGui::GetCursorScreenPos() : corner;
    if (size.x < 4) return;
    if (large) ImGui::InvisibleButton("curve", size);
    else ImGui::Dummy(size);
    if (pin.points.empty() || !ImGui::IsItemVisible()) return;
    const double end = pin.seconds(now_), span = static_cast<double>(kRanges[range_]), start = end - span;

    auto first = std::lower_bound(pin.points.begin(), pin.points.end(), start, [](const Pin::Point& p, double t) { return p.time < t; });
    if (first != pin.points.begin()) --first;
    float low = FLT_MAX, high = -FLT_MAX;
    for (auto p = first; p != pin.points.end(); ++p)
        for (std::size_t i = 0; i < pin.series; ++i) low = std::min(low, p->value[i]), high = std::max(high, p->value[i]);
    const float middle = low + (high - low) / 2, half = high > low ? (high - low) / 2 : 1.0f;
    const float margin = large ? font * 0.3f : 2.0f;
    const auto x_of = [&](double time) { return from.x + static_cast<float>((time - start) / span) * size.x; };
    const auto y_of = [&](float v) { return from.y + size.y / 2 - (v - middle) / half * (size.y / 2 - margin); };

    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->PushClipRect(from, ImVec2(from.x + size.x, from.y + size.y), true);
    const ImU32 faint = ImGui::GetColorU32(ImGuiCol_Border);
    if (large) {
        draw->AddLine(ImVec2(from.x, y_of(high)), ImVec2(from.x + size.x, y_of(high)), faint);
        if (high > low) draw->AddLine(ImVec2(from.x, y_of(low)), ImVec2(from.x + size.x, y_of(low)), faint);
    }
    for (std::size_t i = 0; i < pin.series; ++i) {
        // At most four points for each pixel: more cannot be seen, and there may be thousands.
        float column = -FLT_MAX, least = 0, most = 0, last = 0;
        const auto finish = [&] {
            if (column == -FLT_MAX) return;
            for (const float v : {least, most, last}) draw->PathLineTo(ImVec2(column, y_of(v)));
        };
        for (auto p = first; p != pin.points.end(); ++p) {
            const float x = x_of(p->time), v = p->value[i];
            if (x - column >= 1) {
                finish();
                draw->PathLineTo(ImVec2(x, y_of(v)));
                column = x;
                least = most = v;
            }
            least = std::min(least, v);
            most = std::max(most, v);
            last = v;
        }
        finish();
        draw->PathStroke(kColours[i], large ? 2.0f : 1.5f);
    }
    if (large) {
        char text[64];
        const ImU32 ink = ImGui::GetColorU32(kDim);
        std::snprintf(text, sizeof(text), "%g", static_cast<double>(high));
        draw->AddText(ImVec2(from.x, y_of(high)), ink, text);
        if (high > low) {
            std::snprintf(text, sizeof(text), "%g", static_cast<double>(low));
            draw->AddText(ImVec2(from.x, y_of(low) - ImGui::GetTextLineHeight()), ink, text);
        }
    }
    if (large && ImGui::IsItemHovered()) {
        const float x = ImGui::GetIO().MousePos.x;
        const double time = start + static_cast<double>((x - from.x) / size.x) * span;
        if (time >= pin.points.front().time) {
            const Pin::Point& p = point_at(pin, time);
            draw->AddLine(ImVec2(x, from.y), ImVec2(x, from.y + size.y), ImGui::GetColorU32(kDim));
            if (ImGui::BeginTooltip()) {
                ImGui::TextColored(kDim, tr("%.1f s ago", "%.1f 秒前"), std::max(0.0, end - time));
                for (std::size_t i = 0; i < pin.series; ++i)
                    if (pin.series > 1) ImGui::Text("%s  %g", series_name(pin, i), static_cast<double>(p.value[i]));
                    else ImGui::Text("%g", static_cast<double>(p.value[i]));
                ImGui::EndTooltip();
            }
        }
    }
    draw->PopClipRect();
}

void PinView::draw_changes(const Pin& pin) const {
    if (pin.history.empty()) {
        ImGui::TextColored(kDim, "%s", tr("No change yet", "还没有变化"));
        return;
    }
    if (!ImGui::BeginTable("changes", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_ScrollY)) return;
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn(tr("Time", "时间"), ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("00:00:00.000 ").x);
    ImGui::TableSetupColumn(tr("Before", "旧值"), ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn(tr("After", "新值"), ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableHeadersRow();
    const int count = static_cast<int>(pin.history.size());
    ImGuiListClipper clipper;
    clipper.Begin(count);
    while (clipper.Step())
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
            const Pin::Change& c = pin.history[static_cast<std::size_t>(count - 1 - i)];  // newest first
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextColored(c.moved ? kWarn : kDim, "%s", clock_text(c.time).c_str());
            if (c.moved) ImGui::SetItemTooltip("%s", tr("From here on, the values are those of the object that took its place", "从这里开始，是接替它的新对象的值"));
            for (const std::string* text : {&c.before, &c.after}) {
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(first_line(*text).c_str());
                if (text->size() > 20) ImGui::SetItemTooltip("%s", text->c_str());
            }
        }
    ImGui::EndTable();
}

}  // namespace lens
