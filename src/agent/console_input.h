#pragma once
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "agent/code_hints.h"

namespace lens {

// The field of the console: one line of Lua, with suggestions, and earlier ones behind the arrow keys.
class ConsoleInput {
public:
    void assist(IRuntime& rt) { hints_.assist(rt); }
    // Returns what is to run, if Enter was pressed. `before` is the Lua that ran earlier.
    std::optional<std::string> draw(float width, const std::string& before, const std::filesystem::path& modules);
    const std::string& text() const { return text_; }

private:
    int on_input(ImGuiInputTextCallbackData* data);

    CodeHints hints_{"console", CodeHints::Enter::Runs};
    std::string text_;
    std::size_t begin_ = 0, end_ = 0;  // the selection; `end_` is where the cursor is
    bool focus_ = false;
    std::vector<std::string> history_;
    int recalled_ = -1;  // index in history_, or -1 for a new line
};

}  // namespace lens
