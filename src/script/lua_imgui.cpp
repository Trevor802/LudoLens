#include "script/lua_imgui.h"

#include <windows.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <vector>

#include "agent/mouse.h"
#include "common/language.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "lauxlib.h"
#include "lua.h"
#include "misc/cpp/imgui_stdlib.h"
#include "script/script.h"

namespace lens::script {
namespace {

// What was begun and has to be ended in turn. ImGui itself would end windows of the panel instead.
struct Kind {
    const char* begin;
    void (*end)();
};
constexpr Kind kTable{"BeginTable", ImGui::EndTable}, kTree{"TreeNode", ImGui::TreePop}, kId{"PushID", ImGui::PopID}, kDisabled{"BeginDisabled", ImGui::EndDisabled};

thread_local bool t_active = false;
thread_local std::int64_t t_until = 0;
thread_local std::vector<const Kind*> t_open;

std::int64_t ticks() {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}

void end(lua_State* L, const Kind& kind) {
    if (t_open.empty() || t_open.back() != &kind) luaL_error(L, "there is no %s to end here", kind.begin);
    t_open.pop_back();
    kind.end();
}
bool in_table() { return std::find(t_open.begin(), t_open.end(), &kTable) != t_open.end(); }

float real(lua_State* L, int at) {
    const double v = luaL_checknumber(L, at);
    return std::isfinite(v) ? static_cast<float>(std::clamp(v, -1e30, 1e30)) : 0.0f;
}
int whole(lua_State* L, int at) { return static_cast<int>(std::clamp<double>(std::floor(luaL_checknumber(L, at)), -1e9, 1e9)); }
ImVec4 color(lua_State* L, int at) {
    const auto c = static_cast<unsigned>(luaL_checkinteger(L, at));
    return {(c >> 16 & 255) / 255.0f, (c >> 8 & 255) / 255.0f, (c & 255) / 255.0f, 1};
}
void push_real(lua_State* L, float v) {  // 0.1, not 0.10000000149011612
    char text[64];
    double out = v;
    std::from_chars(text, std::to_chars(text, text + sizeof(text), v).ptr, out);
    lua_pushnumber(L, out);
}

short key_state(int key) {
    if (g_key_state) return g_key_state(key);
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId() ? mouse::key_state(key) : 0;
}

// The button that waits for a key. It has the keyboard like a text field, so that the key does nothing else, and until the key
// is up again, or the new hotkey would run at once.
struct Waiting {
    ImGuiID id = 0;
    int frame = 0;       // when it was last drawn
    bool ready = false;  // the keys of before are up
    int key = 0;
};
thread_local Waiting t_waiting;

bool key_button(const char* label, int& key) {
    Waiting& w = t_waiting;
    const ImGuiID id = ImGui::GetID(label);
    const int now = ImGui::GetFrameCount();
    bool changed = false, waits = w.id == id && now - w.frame <= 1;
    if (waits) {
        w.frame = now;
        ImGui::GetCurrentContext()->PlatformImeData.WantTextInput = true;
        if (w.key) {
            if (key_state(w.key) >= 0) {
                changed = w.key != VK_ESCAPE && w.key != key;
                if (changed) key = w.key;
                w = {};
            }
        } else {
            int down = 0, pressed = 0;
            for (int k = VK_BACK; k < 255; ++k) {  // all of them, so that none is odd from before
                if (k == VK_INSERT || k == VK_LWIN || k == VK_RWIN) continue;  // Insert is for the panel
                const short state = key_state(k);
                if (state < 0 && !down) down = k;
                if (state & 1 && !pressed) pressed = k;  // also one that was up again before this picture
            }
            if (w.ready) w.key = down ? down : pressed;
            else if (!down) w.ready = true;
        }
        waits = w.id == id;
    }
    ImGui::PushID(label);
    const std::string text = (waits ? std::string(tr("Press a key...", "请按一个键…")) : Script::key_name(key)) + "###key";
    if (waits) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
    const bool clicked = ImGui::Button(text.c_str(), ImVec2(ImGui::GetFontSize() * 8, 0));
    if (waits) ImGui::PopStyleColor();
    ImGui::SetItemTooltip("%s", tr("Click, then press the new key. Escape leaves it as it is", "点一下，再按新的按键；按 Esc 不改"));
    if (clicked) w = waits ? Waiting{} : Waiting{id, now};
    else if (waits && !w.key && ImGui::IsMouseClicked(0)) w = {};
    ImGui::PopID();
    const char* end = ImGui::FindRenderedTextEnd(label);
    if (end != label) {
        ImGui::SameLine(0, ImGui::GetStyle().ItemInnerSpacing.x);
        ImGui::TextUnformatted(label, end);
    }
    return changed;
}

int answer(lua_State* L, bool v) {
    lua_pushboolean(L, v);
    return 1;
}

// Each is only run inside onDraw().
template <lua_CFunction F> int inside(lua_State* L) {
    if (!t_active) return luaL_error(L, "ImGui only works in onDraw()");
    return F(L);
}

// Those with a value give the new value first, then whether the user has changed it.
const luaL_Reg kFunctions[] = {
    {"Text", inside<[](lua_State* L) {
         ImGui::PushTextWrapPos(0);
         ImGui::TextUnformatted(luaL_tolstring(L, 1, nullptr));
         ImGui::PopTextWrapPos();
         return 0;
     }>},
    {"TextColored", inside<[](lua_State* L) {
         const ImVec4 c = color(L, 1);
         const char* text = luaL_tolstring(L, 2, nullptr);
         ImGui::PushStyleColor(ImGuiCol_Text, c);
         ImGui::TextUnformatted(text);
         ImGui::PopStyleColor();
         return 0;
     }>},
    {"Button", inside<[](lua_State* L) { return answer(L, ImGui::Button(luaL_checkstring(L, 1))); }>},
    {"Checkbox", inside<[](lua_State* L) {
         const char* label = luaL_checkstring(L, 1);
         bool v = lua_toboolean(L, 2);
         const bool changed = ImGui::Checkbox(label, &v);
         lua_pushboolean(L, v);
         return 1 + answer(L, changed);
     }>},
    {"SliderFloat", inside<[](lua_State* L) {
         const char* label = luaL_checkstring(L, 1);
         float v = real(L, 2);
         const float low = real(L, 3), high = real(L, 4);
         const bool changed = ImGui::SliderFloat(label, &v, low, high);
         if (changed) push_real(L, v);
         else lua_pushvalue(L, 2);
         return 1 + answer(L, changed);
     }>},
    {"SliderInt", inside<[](lua_State* L) {
         const char* label = luaL_checkstring(L, 1);
         int v = whole(L, 2);
         const int low = whole(L, 3), high = whole(L, 4);
         const bool changed = ImGui::SliderInt(label, &v, low, high);
         lua_pushinteger(L, v);
         return 1 + answer(L, changed);
     }>},
    {"InputText", inside<[](lua_State* L) {
         const char* label = luaL_checkstring(L, 1);
         std::string v = luaL_checkstring(L, 2);
         const bool changed = ImGui::InputText(label, &v);
         lua_pushlstring(L, v.data(), v.size());
         return 1 + answer(L, changed);
     }>},
    {"Combo", inside<[](lua_State* L) {  // label, which one, list of texts
         const char* label = luaL_checkstring(L, 1);
         int v = whole(L, 2) - 1;
         luaL_checktype(L, 3, LUA_TTABLE);
         std::string all;
         for (lua_Integer i = 1; lua_geti(L, 3, i) != LUA_TNIL && i < 1000; ++i) {
             all += luaL_checkstring(L, -1);
             all += '\0';
             lua_pop(L, 1);
         }
         const bool changed = ImGui::Combo(label, &v, all.c_str());
         lua_pushinteger(L, v + 1);
         return 1 + answer(L, changed);
     }>},
    {"KeyButton", inside<[](lua_State* L) {
         const char* label = luaL_checkstring(L, 1);
         int key = whole(L, 2);
         const bool changed = key_button(label, key);
         lua_pushinteger(L, key);
         return 1 + answer(L, changed);
     }>},
    {"SameLine", inside<[](lua_State*) { ImGui::SameLine(); return 0; }>},
    {"Separator", inside<[](lua_State*) { ImGui::Separator(); return 0; }>},
    {"SeparatorText", inside<[](lua_State* L) { ImGui::SeparatorText(luaL_checkstring(L, 1)); return 0; }>},
    {"CollapsingHeader", inside<[](lua_State* L) { return answer(L, ImGui::CollapsingHeader(luaL_checkstring(L, 1))); }>},
    {"SetItemTooltip", inside<[](lua_State* L) { ImGui::SetItemTooltip("%s", luaL_checkstring(L, 1)); return 0; }>},
    {"SetNextItemWidth", inside<[](lua_State* L) { ImGui::SetNextItemWidth(real(L, 1) * ImGui::GetFontSize()); return 0; }>},
    {"ProgressBar", inside<[](lua_State* L) { ImGui::ProgressBar(real(L, 1), ImVec2(-1, 0), luaL_optstring(L, 2, nullptr)); return 0; }>},
    {"PlotLines", inside<[](lua_State* L) {  // label, list of numbers
         const char* label = luaL_checkstring(L, 1);
         luaL_checktype(L, 2, LUA_TTABLE);
         std::vector<float> values;
         for (lua_Integer i = 1; i <= 10000 && lua_geti(L, 2, i) != LUA_TNIL; ++i) {
             values.push_back(real(L, -1));
             lua_pop(L, 1);
         }
         ImGui::PlotLines(label, values.data(), static_cast<int>(values.size()), 0, nullptr, 3.4e38f, 3.4e38f, ImVec2(0, ImGui::GetFontSize() * 4));
         return 0;
     }>},
    {"BeginTable", inside<[](lua_State* L) {
         const bool open = ImGui::BeginTable(luaL_checkstring(L, 1), std::clamp(whole(L, 2), 1, 64), ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV);
         if (open) t_open.push_back(&kTable);
         return answer(L, open);
     }>},
    {"TableNextColumn", inside<[](lua_State* L) {
         if (!in_table()) luaL_error(L, "TableNextColumn needs a table");
         return answer(L, ImGui::TableNextColumn());
     }>},
    {"EndTable", inside<[](lua_State* L) { end(L, kTable); return 0; }>},
    {"TreeNode", inside<[](lua_State* L) {
         const bool open = ImGui::TreeNode(luaL_checkstring(L, 1));
         if (open) t_open.push_back(&kTree);
         return answer(L, open);
     }>},
    {"TreePop", inside<[](lua_State* L) { end(L, kTree); return 0; }>},
    {"PushID", inside<[](lua_State* L) {
         ImGui::PushID(luaL_checkstring(L, 1));
         t_open.push_back(&kId);
         return 0;
     }>},
    {"PopID", inside<[](lua_State* L) { end(L, kId); return 0; }>},
    {"BeginDisabled", inside<[](lua_State* L) {
         ImGui::BeginDisabled(lua_isnone(L, 1) || lua_toboolean(L, 1));
         t_open.push_back(&kDisabled);
         return 0;
     }>},
    {"EndDisabled", inside<[](lua_State* L) { end(L, kDisabled); return 0; }>},
    {nullptr, nullptr},
};

}  // namespace

Drawing::Drawing(double seconds) {
    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);
    t_until = ticks() + static_cast<std::int64_t>(seconds * static_cast<double>(frequency.QuadPart));
    t_active = true;
}
Drawing::~Drawing() {
    for (; !t_open.empty(); t_open.pop_back()) t_open.back()->end();
    t_active = false;
}
bool Drawing::active() { return t_active; }
bool Drawing::late() { return t_active && ticks() > t_until; }
std::string Drawing::left_open() { return t_open.empty() ? "" : t_open.back()->begin; }

void add_imgui(lua_State* L) {
    luaL_newlib(L, kFunctions);
    lua_setglobal(L, "ImGui");
}

}  // namespace lens::script
