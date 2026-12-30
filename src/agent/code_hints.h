#pragma once
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "agent/code_complete.h"
#include "agent/code_text.h"
#include "agent/main_thread.h"
#include "imgui.h"

namespace lens {

ImU32 color(code::Kind kind);
float width(const char* begin, const char* end);  // of text in the current font

// The suggestions at the cursor of a text field with Lua in it, and the parameters of the call that is being written.
// Each frame: keys() before the field if that has the keyboard, apply() first in its callback, draw() after it.
class CodeHints {
public:
    // What Enter does while the list is there: take the suggestion where that is what one expects, or never.
    enum class Enter { Accepts, Runs };
    CodeHints(const std::string& name, Enter enter) : list_("##hints-" + name), call_("##call-" + name), enter_(enter) {}

    struct Field {
        const void* owner;        // tells one text from another
        const std::string& text;
        std::size_t begin, end;   // the selection; `end` is where the cursor is
        bool active, coming;      // has the keyboard, or will get it back
        const std::string& before;  // Lua that ran earlier; its variables count
        std::vector<std::filesystem::path> folders;  // where modules are
        std::function<ImVec2(std::size_t)> place;    // on the screen, of a character
        ImVec4 area;              // where the text is visible
    };
    void assist(IRuntime& rt) { completer_ = std::make_shared<code::Completer>(rt); }  // suggestions from the game, too
    void keys(const std::string& text);
    bool apply(ImGuiInputTextCallbackData* data);  // true if it has changed something
    void quiet() { quiet_ = true; }                // the next change was not typed
    // Returns true if the field needs the keyboard back, after a click on the list.
    bool draw(const Field& f);

private:
    enum class Action { None, Accept, Stay };
    // They are kept while a word is being typed, and only narrowed down.
    struct Answer {
        std::string key;
        std::vector<code::Item> items;
    };
    struct CallAnswer {
        std::string key;
        std::vector<code::Signature> signatures;
    };
    struct Hints {
        std::string text;            // the text and
        std::size_t cursor = 0;      // place that all this is for
        const void* owner = nullptr;
        code::Query query;
        bool open = false, moved = false, forced = false;
        std::vector<int> shown;      // indices into Answer::items
        int chosen = 0, first = 0;   // indices into `shown`
        double asked = 0;
        bool call_open = false;
    };
    void close();
    void accept(const std::string& text, int shown);
    void look(const Field& f, bool forced);
    void ask(const Field& f);
    bool show(const Field& f);

    const std::string list_, call_;  // the names of the windows
    const Enter enter_;
    Hints hints_;
    Action action_ = Action::None;
    bool quiet_ = false;
    std::shared_ptr<code::Completer> completer_;
    Answer answer_;
    CallAnswer call_answer_;
    Async<Answer> answer_job_;
    Async<CallAnswer> call_job_;
    std::string asked_, call_asked_;
    struct {
        std::size_t begin = 0, end = 0, back = 0;
        std::string text;
    } accepted_;
};

}  // namespace lens
