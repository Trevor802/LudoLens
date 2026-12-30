#pragma once
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "agent/code_hints.h"
#include "agent/code_text.h"
#include "imgui.h"
#include "script/host.h"

namespace lens {

// Where scripts are edited. It only writes files; running ones notice that and load again.
class EditorView {
public:
    explicit EditorView(std::filesystem::path folder) : folder_(std::move(folder)) {}

    void assist(IRuntime& rt) { hints_.assist(rt); }  // suggestions from the game, too
    void open(const std::string& file);
    void forget(const std::string& file);  // closes it without saving
    bool is_unsaved(const std::string& file) const;
    struct Request {
        std::string file;
        bool run;  // or stop
    };
    bool is_open() const { return !documents_.empty(); }
    bool shows(const std::string& file) const { return current_ && current_->file == file; }
    bool take_opened() { return std::exchange(opened_, false); }  // whether a file is to be shown since the last call
    // Fills the current window. Returns what the user asked for, if anything. `look_only`: without the buttons, to be seen during play.
    // `take_out` asks for a thumbtack beside the tabs, and is set when that is clicked.
    std::optional<Request> draw(const std::vector<script::ScriptInfo>& scripts, bool look_only = false, bool* take_out = nullptr);

    std::vector<std::string> unsaved() const;
    bool save_all();
    void discard_all();

private:
    struct Document {
        std::string file, text, saved;
        bool crlf = false;
        std::filesystem::file_time_type time{};
        bool changed_outside = false, close = false;
        std::string problem;

        std::size_t begin = 0, end = 0;  // the selection; `end` is where the cursor is
        std::string shown;               // what the two below were made from
        std::vector<code::Span> spans;
        std::vector<std::size_t> lines{0};
        bool dirty() const { return text != saved; }
    };
    enum class Action { None, Outdent, Comment, Select };

    bool load(Document& d);
    bool save(Document& d);
    void watch(Document& d);
    void toolbar(Document& d, const script::ScriptInfo& info, std::optional<Request>& request);
    void run(Document& d, const script::ScriptInfo& info, std::optional<Request>& request);
    void find_bar(Document& d);
    void find_next(Document& d, bool backwards, bool focus);
    void text(Document& d, int bad_line);
    void paint(Document& d, ImVec2 at, ImVec2 size, float gutter, bool active, int bad_line);
    void select(std::size_t begin, std::size_t end);
    static int on_input(ImGuiInputTextCallbackData* data);

    const std::filesystem::path folder_;
    std::vector<std::unique_ptr<Document>> documents_;
    Document* current_ = nullptr;
    std::string show_;  // the tab to bring to the front
    bool opened_ = false;
    std::string closing_;
    double watched_ = 0;

    // For the text field of the current document.
    ImGuiID field_ = 0;
    bool focus_ = false, newline_ = false, typed_ = false;
    Action action_ = Action::None;
    std::size_t select_begin_ = 0, select_end_ = 0;
    int scroll_to_ = -1;  // line

    CodeHints hints_{"editor", CodeHints::Enter::Accepts};
    ImVec2 origin_{};  // of the text on the screen
    ImVec4 area_{};    // where it is visible

    bool finding_ = false, focus_find_ = false;
    std::string what_;
    std::size_t match_ = std::string::npos;
};

inline ImFont* g_code_font = nullptr;  // fixed width; null means the normal one

}  // namespace lens
