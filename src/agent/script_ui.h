#pragma once
#include <algorithm>
#include <map>
#include <string>

#include "common/language.h"
#include "imgui.h"
#include "script/host.h"

namespace lens {

// What scripts and mods draw themselves with onDraw(), below their row in a list. Folded away, it costs nothing.
class ScriptUi {
public:
    explicit ScriptUi(script::ScriptHost& host) : host_(host) {}
    void draw(const script::ScriptInfo& s) {
        if (!s.draws) return;
        if (!ImGui::TreeNodeEx("##own", ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_NoTreePushOnOpen, "%s", tr("Controls", "界面"))) return;
        ImGui::Indent();
        ImGui::PushID("own");
        const float top = ImGui::GetCursorPosY();
        float& height = heights_[s.file];
        if (host_.draw(s.file)) height = ImGui::GetCursorPosY() - top;
        else ImGui::Dummy(ImVec2(1, std::max(height - ImGui::GetStyle().ItemSpacing.y, 1.0f)));  // busy: what is below stays in place
        ImGui::PopID();
        ImGui::Unindent();
    }

private:
    script::ScriptHost& host_;
    std::map<std::string, float> heights_;
};

}  // namespace lens
