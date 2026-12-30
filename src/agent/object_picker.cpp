#include "agent/object_picker.h"

#include <algorithm>

#include "agent/style.h"
#include "common/language.h"
#include "imgui.h"
#include "misc/cpp/imgui_stdlib.h"

namespace lens {

void ObjectPicker::remember(const ObjectPtr& object) {
    std::erase_if(recent_, [&](const ObjectPtr& o) { return o->identity() == object->identity(); });
    recent_.push_front(object);
    if (recent_.size() > 30) recent_.pop_back();
}

bool ObjectPicker::draw(Handle cls, Choice& out) {
    if (ImGui::IsWindowAppearing()) {
        search_.clear();
        found_ = {};
        job_.start([&rt = rt_, cls, recent = recent_] {
            Found f;
            for (const auto& o : recent)
                if (rt.accepts(cls, o) && rt.life_of(o) != Life::Destroyed) f.recent.push_back({o, rt.text_of(o)});
            ClassInfo info;
            info.handle = cls;
            for (auto& i : rt.instances(info, f.error)) f.live.push_back({std::move(i.object), std::move(i.label)});
            return f;
        });
        ImGui::SetKeyboardFocusHere();
    }
    job_.take(found_);
    const float font = ImGui::GetFontSize();
    ImGui::SetNextItemWidth(font * 26);
    ImGui::InputTextWithHint("##search", tr("Search objects…", "搜索对象…"), &search_);
    bool chosen = false;
    if (ImGui::Selectable("null")) out = {}, chosen = true;
    ImGui::BeginChild("choices", ImVec2(font * 26, font * 16));
    const auto list = [&](const char* title, const std::vector<Choice>& all) {
        std::vector<const Choice*> shown;
        for (const auto& c : all)
            if (contains(c.label, search_)) shown.push_back(&c);
        if (shown.empty()) return;
        ImGui::TextColored(kDim, "%s  %zu", title, shown.size());
        ImGui::PushID(title);
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(shown.size()));
        while (clipper.Step())
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                ImGui::PushID(i);
                if (ImGui::Selectable("##choice")) out = *shown[static_cast<std::size_t>(i)], chosen = true;
                ImGui::SameLine(0, 0);
                ImGui::TextUnformatted(shown[static_cast<std::size_t>(i)]->label.c_str());  // may contain ImGui's "##"
                ImGui::PopID();
            }
        ImGui::PopID();
    };
    if (job_.pending()) ImGui::TextColored(kDim, "%s", tr("Searching…", "查找中…"));
    list(tr("Seen lately", "最近查看过"), found_.recent);
    list(tr("In the scene", "场景里的"), found_.live);
    if (!job_.pending() && (!found_.error.empty() || (found_.recent.empty() && found_.live.empty()))) {
        ImGui::PushTextWrapPos(0);
        ImGui::TextColored(kDim, "%s", tr("To find others here, open them in the panel first.", "想选别的对象，先在面板里打开它一次，它就会出现在这里。"));
        ImGui::PopTextWrapPos();
    }
    ImGui::EndChild();
    if (chosen) ImGui::CloseCurrentPopup();
    return chosen;
}

}  // namespace lens
