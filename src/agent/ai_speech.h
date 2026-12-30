#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "common/json.h"

namespace lens {

struct AiEntry {
    enum class Kind { User, Ai, Tool, Note, Error } kind = Kind::Ai;
    std::string text;    // of a tool: its name
    std::string detail;  // of a tool: what it was asked for; of the user: the object that was selected
    std::string id;      // of a tool: tells which result belongs to it
    enum class Outcome { Open, Good, Bad } outcome = Outcome::Open;
};

struct AiModel {
    std::string id, name, about;
    std::string full;                  // the exact name, if `id` is a short one
    std::vector<std::string> efforts;  // how hard it can be told to think, from little to much
    std::string effort;                // the one it has if none is set, if known
};

// What is known of a conversation. A lock of the chat guards all but the two flags.
struct AiTalk {
    std::vector<AiEntry> entries;
    std::uint64_t revision = 1;
    bool writing = false;  // the last entry is still growing
    std::vector<AiModel> models;
    std::string model;  // the one in use
    std::string own;    // the one the program uses if none is chosen here
    std::string effort, own_effort;  // likewise; empty if the model has none, or it is not known
    std::string plan;                // what pays for it, such as "Claude Pro"
    bool by_key = false;             // an API key does, and not a subscription
    bool signed_out = false;
    std::atomic<bool> busy{false}, stopping{false};
    std::function<bool(const std::string&)> say;  // one line to the program

    void add(AiEntry e);
    void outcome(const std::string& id, bool good);  // of a tool
    void finish(std::string error = {});             // the answer is complete, or there will be none
};

// How an AI program is started and spoken to. The lock of the chat is held in all but arguments().
class AiSpeech {
public:
    virtual ~AiSpeech() = default;
    // The command line without the program. `mcp` is ludolens-mcp.exe, `game` the process it is to work with, `rules` what it is told
    // before the conversation, see common/ai_prompt.h.
    virtual std::vector<std::string> arguments(const std::string& mcp, unsigned long game, const std::string& rules) = 0;
    virtual void begin() = 0;  // the program runs and nothing has been said yet
    virtual void send(const std::string& text) = 0;
    virtual void choose(const std::string& model, const std::string& effort) = 0;  // empty: as set in the program
    virtual bool interrupt() = 0;
    virtual void hear(const Json& message) = 0;
};

std::unique_ptr<AiSpeech> speak_claude(AiTalk& talk);
std::unique_ptr<AiSpeech> speak_codex(AiTalk& talk);

// The text in a field, or an empty one.
const std::string& text_of(const Json* j, const char* name);
// The one argument that tells most about a call.
std::string gist(const Json* input);

}  // namespace lens
