#pragma once
#include <string>
#include <vector>

#include "script/host.h"

namespace lens {

// The keys and clicks that a script waits for at one of these times; empty if there are none.
std::string keys_of(const script::ScriptInfo& script, script::Input::When when);
// The same in the current line of a list, after what is there already.
void show_keys(const script::ScriptInfo& script);

// What is on the screen while the cursor is free to click into the picture: a frame around all of it, and at the top what is
// selected in the panel and which scripts wait for keys and clicks, in groups:
// only now, during play as well, and only during play. `selected` is empty if there is nothing.
void draw_click_hint(const std::string& selected, bool destroyed, const std::vector<script::ScriptInfo>& scripts, const script::ScriptInfo& console);

}  // namespace lens
