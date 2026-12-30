#pragma once
#include "agent/console_input.h"
#include "agent/console_output.h"
#include "script/host.h"
#include "script/script.h"

namespace lens {

// Where the user runs single lines of Lua, with the results above.
class ConsoleView {
public:
    ConsoleView(script::ScriptHost& host, LogTap& tap) : host_(host), tap_(tap), output_([](const std::string& code) { return script::check_lua("console", code).empty(); }) {}
    void assist(IRuntime& rt) { input_.assist(rt); }  // suggestions from the game while typing
    void update();  // every frame, also while it is not drawn
    void draw(bool look_only);  // without the place to type, to be seen during play

private:
    script::ScriptHost& host_;
    LogTap& tap_;
    ConsoleOutput output_;
    ConsoleInput input_;
    bool busy_ = false;  // the console has been used since it was reset
};

}  // namespace lens
