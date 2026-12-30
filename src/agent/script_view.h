#pragma once
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include "agent/editor_view.h"
#include "agent/script_ui.h"
#include "script/host.h"
#include "script/folders.h"
#include "script/script.h"

namespace lens {

// Lists the scripts and starts or stops them.
class ScriptView {
public:
    explicit ScriptView(script::ScriptHost& host) : host_(host), editor_(host.folder()), games_(script::game_names()) {}
    void assist(IRuntime& rt) { editor_.assist(rt); }  // suggestions from the game while typing
    void draw(bool look_only);  // `look_only`: just the list, to be seen during play
    void draw_editor(bool look_only, bool* take_out = nullptr);
    EditorView& editor() { return editor_; }
    const EditorView& editor() const { return editor_; }

private:
    script::ScriptHost& host_;
    EditorView editor_;
    void toolbar();
    // Shows what is in a folder, given by its path, which ends with a slash unless it is empty.
    void folder(const std::vector<script::ScriptInfo>& scripts, const std::string& path);
    void row(const script::ScriptInfo& s, const char* name);
    // Those that fit the search, whatever folder they are in.
    void found(std::vector<script::ScriptInfo> scripts);
    int rank(const std::string& folder) const;  // the ones that matter for this game first
    void refresh();

    const std::vector<std::string> games_;  // what the running game is called
    std::map<std::string, std::string> descriptions_;
    ScriptUi own_{host_};
    double looked_ = -1;

    std::string search_, message_;
};

}  // namespace lens
