#pragma once
#include <windows.h>

#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "agent/ai_programs.h"
#include "agent/ai_speech.h"

namespace lens {

// A conversation with the Claude Code or Codex that the user has installed and signed in to. It runs in the background
// without a window, and works with this game through ludolens-mcp.exe. It ends together with the game.
// Everything here is for the panel's thread, which never waits for an answer.
class AiChat {
public:
    using Entry = AiEntry;

    explicit AiChat(std::wstring mcp) : mcp_(std::move(mcp)) {}  // ludolens-mcp.exe
    ~AiChat() { end(); }
    AiChat(const AiChat&) = delete;

    static const char* name(AiKind kind) { return kind == AiKind::Claude ? "Claude Code" : "Codex"; }

    // Which program to talk to, with which model and how hard it is to think; an empty one means as set in the program.
    void use(AiKind kind, std::wstring program, std::string model, std::string effort = {});
    void choose(std::string model, std::string effort = {});
    AiKind kind() const { return kind_; }
    bool installed() const { return !program_.empty(); }
    void use_key(bool on) { use_key_ = on; }  // see programs::environment(); from the next start on
    const std::wstring& program() const { return program_; }
    void prepare();  // starts it already, which tells the models

    // `about` is told to the AI together with the text, `shown` is what the user sees of it.
    void send(const std::string& text, const std::string& about = {}, const std::string& shown = {});
    void stop();   // what it is doing now; asked a second time, it ends the program
    void reset();  // forgets everything
    void open(std::vector<Entry> entries);  // goes on with a conversation from before; the AI is told of it with the next message
    bool busy() const { return talk_.busy; }
    bool stopping() const { return talk_.busy && talk_.stopping; }
    int seconds() const { return static_cast<int>((GetTickCount64() - since_) / 1000); }  // since the last message was sent

    // Copies the conversation if it has changed since `revision`.
    bool take(std::uint64_t& revision, std::vector<Entry>& out) const;
    struct State {
        std::string model, effort;          // in use, or empty if that is not known yet
        std::string own, own_effort;        // as set in the program
        std::string plan;                   // see AiTalk
        bool by_key = false, signed_out = false;
        std::vector<AiModel> models;
    };
    State state() const;

private:
    bool running() const { return process_ && WaitForSingleObject(process_, 0) != WAIT_OBJECT_0; }
    bool start(std::string& error);
    void end();
    bool say(const std::string& line);
    void read(HANDLE from);
    void read_errors(HANDLE from);

    const std::wstring mcp_;
    AiKind kind_ = AiKind::Claude;
    std::wstring program_;
    std::string chosen_, effort_;
    bool use_key_ = false;
    HANDLE job_ = nullptr, process_ = nullptr, in_ = nullptr;
    std::thread reader_, errors_reader_;
    std::atomic<bool> ending_{false};
    bool fresh_ = false;  // it was started and has not been told anything
    ULONGLONG since_ = 0;

    mutable std::mutex mutex_;  // of all below
    AiTalk talk_;
    std::unique_ptr<AiSpeech> speech_;
    std::string complaints_;
};

}  // namespace lens
