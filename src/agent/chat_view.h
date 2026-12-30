#pragma once
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#include "agent/ai_chat.h"
#include "agent/ai_link.h"
#include "agent/chat_history.h"

namespace lens {

// Where the user talks to an AI that works with the game, and lets AI programs in.
class ChatView {
public:
    ChatView(AiLink& link, std::filesystem::path chats);  // the folder for the conversations of this game
    ~ChatView();
    ChatView(const ChatView&) = delete;
    // `selected` is what the panel shows now, if anything, and `label` its name.
    // `look_only`: just what was said, to be seen during play.
    void draw(const ObjectPtr& selected, const std::string& label, bool look_only);
    void focus() { focus_ = true; }  // the user wants to type
    // A file the AI worked on that the user wants to see in the editor, if any.
    std::string take_file() { return std::exchange(file_to_open_, {}); }
    void keep(bool at_once = false);  // saves what is new of the conversation; also for while it is not drawn
    bool busy() const { return chat_.busy(); }

private:
    struct Choice {
        std::string model, effort;  // empty: as set in the program
    };
    Choice& choice() { return choices_[static_cast<int>(chat_.kind())]; }
    void take_program(AiKind kind);  // finds it, and leaves the one before
    void begin(std::vector<AiEntry> entries, std::filesystem::path file);
    void remember() const;

    void toolbar();
    void past();
    void others();
    void consent();
    void conversation(float height);
    void sign_in();
    void entry(const AiEntry& e);
    void composer(const ObjectPtr& selected, const std::string& label);
    void choose_program(const AiChat::State& now);
    void choose_model(const AiChat::State& now, float width);
    void choose_effort(const AiChat::State& now, float width);

    AiLink& link_;
    AiChat chat_;
    Choice choices_[2];  // by AiKind
    bool use_key_ = false, has_both_ = false, installed_[2] = {};
    bool warm_ = false;  // the program was started to ask for its models
    HANDLE signing_in_ = nullptr;

    const std::filesystem::path chats_;
    std::filesystem::path file_;  // of this conversation, once there is one
    std::vector<history::Chat> past_;
    std::string filter_;
    bool unsaved_ = false, cannot_save_ = false;
    ULONGLONG saved_at_ = 0;

    std::uint64_t revision_ = 0;
    std::vector<AiEntry> entries_;
    std::string text_, file_to_open_;
    bool attach_ = true, focus_ = false, follow_ = true;
};

}  // namespace lens
