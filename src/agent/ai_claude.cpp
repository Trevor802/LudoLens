// Claude Code with --input-format and --output-format stream-json.
#include <utility>

#include "agent/ai_speech.h"
#include "common/language.h"

namespace lens {
namespace {

using Kind = AiEntry::Kind;

class Claude : public AiSpeech {
public:
    explicit Claude(AiTalk& talk) : talk_(talk) {}

    std::vector<std::string> arguments(const std::string& mcp, unsigned long game, const std::string& rules) override {
        const std::string config = "{\"mcpServers\": {\"ludolens\": {\"command\": " + Json::quote(mcp) + ", \"args\": [\"--game\", \"" + std::to_string(game) + "\"]}}}";
        return {"-p", "--input-format", "stream-json", "--output-format", "stream-json", "--verbose", "--include-partial-messages", "--no-session-persistence",
                "--disable-slash-commands", "--setting-sources", "user", "--tools", "", "--allowedTools", "mcp__ludolens", "--strict-mcp-config", "--mcp-config", config,
                "--append-system-prompt", rules};
    }

    void begin() override {
        ask("hello", R"({"subtype": "initialize"})");       // tells the models
        ask("settings", R"({"subtype": "get_settings"})");  // and which one the user has set
        if (!chosen_.empty()) set_model(chosen_);
        if (!effort_.empty()) set_effort(effort_);
        if (!chosen_.empty() || !effort_.empty()) ask("now", R"({"subtype": "get_settings"})");
    }
    void send(const std::string& text) override {
        if (!talk_.say("{\"type\": \"user\", \"message\": {\"role\": \"user\", \"content\": [{\"type\": \"text\", \"text\": " + Json::quote(text) + "}]}}"))
            talk_.finish(tr("Claude Code has ended", "Claude Code 已经退出"));
    }
    void choose(const std::string& model, const std::string& effort) override {
        const bool other_model = std::exchange(chosen_, model) != model, other_effort = std::exchange(effort_, effort) != effort;
        if (!talk_.say || (!other_model && !other_effort)) return;
        // To name none would mean the one Claude Code recommends, not the one the user has set.
        if (other_model) set_model(!model.empty() ? model : setting_.empty() ? "default" : setting_);
        if (other_effort) set_effort(effort);
        ask("now", R"({"subtype": "get_settings"})");
    }
    bool interrupt() override { return ask("stop", R"({"subtype": "interrupt"})"); }

    void hear(const Json& m) override {
        const std::string& type = text_of(&m, "type");
        if (type == "stream_event") {
            if (const Json* event = m.find("event")) piece(*event);
        } else if (type == "control_response") {
            if (const Json* response = m.find("response")) answer(*response);
        } else if (type == "system" && text_of(&m, "subtype") == "init") {
            talk_.model = text_of(&m, "model");
            if (const Json* servers = m.find("mcp_servers"))
                for (const auto& s : servers->items)
                    if (text_of(&s, "status") == "failed") talk_.add({Kind::Error, tr("Claude Code could not start ludolens-mcp.exe, so it cannot reach the game", "Claude Code 无法启动 ludolens-mcp.exe，所以连不上游戏")});
        } else if (type == "assistant" || type == "user") {
            const Json* message = m.find("message");
            if (const Json* content = message ? message->find("content") : nullptr)
                for (const auto& c : content->items) part(type == "assistant", c);
        } else if (type == "result") result(m);
    }

private:
    bool ask(const char* id, const std::string& request) { return talk_.say(std::string("{\"type\": \"control_request\", \"request_id\": \"") + id + "\", \"request\": " + request + "}"); }
    void set_model(const std::string& model) { ask("model", "{\"subtype\": \"set_model\", \"model\": " + Json::quote(model) + "}"); }
    // Only for this conversation; null goes back to what the user has set.
    void set_effort(const std::string& effort) { ask("effort", "{\"subtype\": \"apply_flag_settings\", \"settings\": {\"effortLevel\": " + (effort.empty() ? "null" : Json::quote(effort)) + "}}"); }

    void answer(const Json& r) {
        const std::string& id = text_of(&r, "request_id");
        const Json* what = r.find("response");
        if (id == "hello") {
            if (const Json* account = what ? what->find("account") : nullptr) {
                const std::string source = account->text_of("apiKeySource");
                talk_.plan = account->text_of("subscriptionType");
                const bool ours = account->text_of("apiProvider") == "firstParty", key = !source.empty() && source != "none";
                talk_.by_key = key || !ours;
                talk_.signed_out = ours && !key && account->text_of("tokenSource") == "none";
            }
            const Json* models = what ? what->find("models") : nullptr;
            if (!models) return;
            talk_.models.clear();
            for (const auto& m : models->items)  // "default" is what Claude Code recommends; the window offers what the user has set instead
                if (const std::string& value = text_of(&m, "value"); !value.empty() && value != "default") talk_.models.push_back({value, text_of(&m, "displayName"), text_of(&m, "description"), text_of(&m, "resolvedModel"), m.texts_of("supportedEffortLevels")});
        } else if (id == "settings" && what) {
            setting_ = text_of(what->find("effective"), "model");
            talk_.own = text_of(what->find("applied"), "model");
            talk_.own_effort = text_of(what->find("applied"), "effort");
            if (chosen_.empty()) talk_.model = talk_.own;
            if (effort_.empty()) talk_.effort = talk_.own_effort;
        } else if (id == "now" && what) {
            if (const std::string& now = text_of(what->find("applied"), "model"); !now.empty()) talk_.model = now;
            talk_.effort = text_of(what->find("applied"), "effort");
        } else if (id == "effort") {
            if (const std::string& error = text_of(&r, "error"); !error.empty()) talk_.add({Kind::Error, error});
        } else if (id == "model") {
            if (const std::string& error = text_of(&r, "error"); !error.empty()) talk_.add({Kind::Error, error});
            if (const std::string& now = text_of(what ? what : &r, "model"); !now.empty()) talk_.model = now;
        }
    }

    // Pieces of a text, as it is written.
    void piece(const Json& event) {
        const std::string& type = text_of(&event, "type");
        if (type == "content_block_start") {
            if (text_of(event.find("content_block"), "type") != "text") return;
            talk_.add({Kind::Ai, {}});
            talk_.writing = true;
        } else if (type == "content_block_delta" && talk_.writing) {
            const Json* delta = event.find("delta");
            if (text_of(delta, "type") != "text_delta") return;
            talk_.entries.back().text += text_of(delta, "text");
            ++talk_.revision;
        }
    }

    void part(bool of_ai, const Json& c) {
        const std::string& type = text_of(&c, "type");
        if (of_ai && type == "text") {
            const std::string& text = text_of(&c, "text");
            if (talk_.writing) talk_.entries.back().text = text, talk_.writing = false, ++talk_.revision;
            else if (!text.empty()) talk_.add({Kind::Ai, text});
        } else if (of_ai && type == "tool_use") {
            std::string name = text_of(&c, "name");
            if (const auto at = name.rfind("__"); at != name.npos) name.erase(0, at + 2);
            talk_.add({Kind::Tool, std::move(name), gist(c.find("input")), text_of(&c, "id")});
        } else if (!of_ai && type == "tool_result") {
            const Json* error = c.find("is_error");
            talk_.outcome(text_of(&c, "tool_use_id"), !(error && error->truth));
        }
    }

    void result(const Json& m) {
        std::string text;
        if (const Json* error = m.find("is_error"); error && error->truth) {
            text = text_of(&m, "result");
            if (const Json* all = m.find("errors"); text.empty() && all)
                for (const auto& e : all->items) text += (text.empty() ? "" : "\n") + e.text;
            if (text.empty()) text = text_of(&m, "subtype");
            if (text.empty()) text = "?";
            // It usually has said the same as its answer.
            if (!talk_.stopping && !talk_.entries.empty() && talk_.entries.back().kind == Kind::Ai && talk_.entries.back().text == text) talk_.entries.pop_back();
            if (text.find("/login") != text.npos) {
                talk_.signed_out = true;
                text = tr("Claude Code is not signed in, or that has run out. Press “Sign in” below, then send your message again.", "Claude Code 还没有登录，或登录已过期。请点下面的“登录”，然后重新发送。");
            }
        }
        talk_.finish(std::move(text));
    }

    AiTalk& talk_;
    std::string chosen_, effort_, setting_;
};

}  // namespace

std::unique_ptr<AiSpeech> speak_claude(AiTalk& talk) { return std::make_unique<Claude>(talk); }

}  // namespace lens
