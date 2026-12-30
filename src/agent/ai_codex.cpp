// Codex with app-server: JSON-RPC, one message a line.
#include <algorithm>
#include <cctype>

#include "agent/ai_speech.h"
#include "common/language.h"
#include "common/version.h"

namespace lens {
namespace {

using Kind = AiEntry::Kind;

// All that Codex could do besides talking and the tools of LudoLens. What is left of it can only read, see "sandbox".
constexpr const char* kOff[] = {"shell_tool", "unified_exec", "apps", "plugins", "multi_agent", "multi_agent_v2", "browser_use", "browser_use_external", "computer_use", "in_app_browser",
                                "image_generation", "hooks", "goals", "tool_suggest", "workspace_dependencies", "skill_mcp_dependency_install", "shell_snapshot"};

const char* sign_in() {
    return tr("Codex is not signed in, or that has run out. Press “Sign in” below, then send your message again.",
              "Codex 还没有登录，或登录已过期。请点下面的“登录”，然后重新发送。");
}

class Codex : public AiSpeech {
public:
    explicit Codex(AiTalk& talk) : talk_(talk) {}

    std::vector<std::string> arguments(const std::string& mcp, unsigned long game, const std::string& rules) override {
        mcp_ = mcp;
        rules_ = rules;
        game_ = game;
        std::vector<std::string> all{"app-server", "-c", "web_search=\"disabled\""};
        for (const char* f : kOff) all.insert(all.end(), {"-c", std::string("features.") + f + "=false"});
        return all;
    }

    void begin() override { ask(Id::Hello, "initialize", R"({"clientInfo": {"name": "ludolens", "title": "LudoLens", "version": ")" LUDOLENS_VERSION R"("}, "capabilities": null})"); }
    void send(const std::string& text) override {
        if (!failure_.empty()) talk_.finish(failure_);
        else if (thread_.empty()) waiting_ = text;  // until it is ready
        else turn(text);
    }
    void choose(const std::string& model, const std::string& effort) override {
        chosen_ = model;
        effort_ = effort;
        settle();
    }
    bool interrupt() override {
        if (!waiting_.empty()) {
            waiting_.clear();
            talk_.finish();
            return true;
        }
        stop_ = true;
        return turn_.empty() || stop_turn();
    }

    void hear(const Json& m) override {
        const std::string& method = text_of(&m, "method");
        const Json* id = m.find("id");
        if (method.empty()) {
            if (id && id->kind == Json::Kind::Number) answer(static_cast<Id>(static_cast<int>(id->number)), m);
        } else if (id) {
            // It wants to be allowed something, which nobody here can do.
            talk_.say("{\"id\": " + (id->kind == Json::Kind::Text ? Json::quote(id->text) : std::to_string(static_cast<long long>(id->number))) + ", \"error\": {\"code\": -32601, \"message\": \"Not available in this chat\"}}");
        } else if (const Json* params = m.find("params")) notice(method, *params);
    }

private:
    enum class Id { Hello = 1, Settings, Models, Account, Thread, Turn, Stop };

    bool ask(Id id, const char* method, const std::string& params) {
        return talk_.say("{\"id\": " + std::to_string(static_cast<int>(id)) + ", \"method\": \"" + method + "\", \"params\": " + params + "}");
    }
    void turn(const std::string& text) {
        stop_ = false;
        turn_.clear();
        // Always both, as Codex stays with the last ones.
        const auto field = [](const char* name, const std::string& value) { return value.empty() ? "" : std::string(", \"") + name + "\": " + Json::quote(value); };
        if (!ask(Id::Turn, "turn/start", "{\"threadId\": " + Json::quote(thread_) + field("model", talk_.model) + field("effort", talk_.effort) +
                                             ", \"input\": [{\"type\": \"text\", \"text\": " + Json::quote(text) + ", \"text_elements\": []}]}"))
            talk_.finish(tr("Codex has ended", "Codex 已经退出"));
    }
    bool stop_turn() { return ask(Id::Stop, "turn/interrupt", "{\"threadId\": " + Json::quote(thread_) + ", \"turnId\": " + Json::quote(turn_) + "}"); }
    void began(const std::string& turn) {
        if (turn.empty() || !turn_.empty()) return;
        turn_ = turn;
        if (stop_) stop_turn();
    }

    // What the next message goes to.
    void settle() {
        talk_.model = chosen_.empty() ? talk_.own : chosen_;
        talk_.effort = effort_.empty() ? talk_.own_effort : effort_;
        for (const auto& m : talk_.models)  // what the user has set may be for another model
            if (m.id == talk_.model && !m.efforts.empty() && std::find(m.efforts.begin(), m.efforts.end(), talk_.effort) == m.efforts.end()) talk_.effort = m.effort;
    }

    void fail(std::string why) {
        failure_ = std::move(why);
        waiting_.clear();
        if (talk_.busy) talk_.finish(failure_);
    }

    void answer(Id id, const Json& m) {
        const Json* r = m.find("result");
        if (!r) {
            const std::string why = "Codex: " + text_of(m.find("error"), "message");
            if (id == Id::Turn) talk_.finish(why);
            else if (id == Id::Hello || id == Id::Settings || id == Id::Thread) fail(why);
            return;
        }
        switch (id) {
            case Id::Hello:
                talk_.say(R"({"method": "initialized"})");
                ask(Id::Account, "account/read", R"({"refreshToken": false})");
                ask(Id::Models, "model/list", R"({"limit": 100})");
                ask(Id::Settings, "config/read", R"({"includeLayers": false})");
                break;
            case Id::Account: {
                const Json *account = r->find("account"), *needed = r->find("requiresOpenaiAuth");
                if ((!account || account->kind == Json::Kind::Null) && needed && needed->truth) {
                    talk_.signed_out = true;
                    fail(sign_in());
                }
                const std::string& type = text_of(account, "type");
                talk_.by_key = !type.empty() && type != "chatgpt";
                talk_.plan = text_of(account, "planType");
                if (!talk_.plan.empty()) talk_.plan[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(talk_.plan[0]))), talk_.plan = "ChatGPT " + talk_.plan;
                break;
            }
            case Id::Models:
                talk_.models.clear();
                if (const Json* data = r->find("data"))
                    for (const auto& d : data->items) {
                        AiModel model{text_of(&d, "model"), text_of(&d, "displayName"), text_of(&d, "description")};
                        if (const Json* efforts = d.find("supportedReasoningEfforts"))
                            for (const auto& e : efforts->items) model.efforts.push_back(text_of(&e, "reasoningEffort"));
                        model.effort = text_of(&d, "defaultReasoningEffort");
                        talk_.models.push_back(std::move(model));
                    }
                settle();
                break;
            case Id::Settings: {
                // Only LudoLens, not the other servers the user has.
                std::string servers;
                const Json* config = r->find("config");
                if (const Json* theirs = config ? config->find("mcp_servers") : nullptr)
                    for (const auto& [name, unused] : theirs->fields)
                        if (name != "ludolens") servers += Json::quote(name) + ": {\"enabled\": false}, ";
                ask(Id::Thread, "thread/start",
                    "{\"ephemeral\": true, \"sandbox\": \"read-only\", \"approvalPolicy\": \"never\", \"developerInstructions\": " + Json::quote(rules_) + ", \"config\": {\"mcp_servers\": {" + servers +
                        "\"ludolens\": {\"command\": " + Json::quote(mcp_) + ", \"args\": [\"--game\", \"" + std::to_string(game_) + "\"], \"enabled\": true, \"default_tools_approval_mode\": \"approve\"}}}}");
                break;
            }
            case Id::Thread:
                thread_ = text_of(r->find("thread"), "id");
                talk_.own = text_of(r, "model");
                talk_.own_effort = text_of(r, "reasoningEffort");
                settle();
                if (!failure_.empty() || waiting_.empty()) break;
                turn(std::exchange(waiting_, {}));
                break;
            case Id::Turn: began(text_of(r->find("turn"), "id")); break;
            case Id::Stop: break;
        }
    }

    void notice(const std::string& method, const Json& p) {
        if (method == "mcpServer/startupStatus/updated") {
            if (text_of(&p, "name") == "ludolens" && text_of(&p, "status") == "failed")
                talk_.add({Kind::Error, std::string(tr("Codex could not start ludolens-mcp.exe, so it cannot reach the game: ", "Codex 无法启动 ludolens-mcp.exe，所以连不上游戏：")) + text_of(&p, "error")});
            return;
        }
        if (thread_.empty() || text_of(&p, "threadId") != thread_) return;
        const Json* item = p.find("item");
        if (method == "turn/started") began(text_of(p.find("turn"), "id"));
        else if (method == "item/agentMessage/delta") write(text_of(&p, "itemId"), text_of(&p, "delta"), false);
        else if (method == "item/started" && item) started(*item);
        else if (method == "item/completed" && item) {
            if (text_of(item, "type") == "agentMessage") write(text_of(item, "id"), text_of(item, "text"), true);
            else talk_.outcome(text_of(item, "id"), text_of(item, "status") != "failed" && text_of(item, "status") != "declined");
        } else if (method == "turn/completed") completed(p.find("turn"));
    }

    void write(const std::string& id, const std::string& text, bool whole) {
        const auto it = std::find_if(talk_.entries.rbegin(), talk_.entries.rend(), [&](const AiEntry& e) { return e.kind == Kind::Ai && e.id == id; });
        if (it == talk_.entries.rend()) return talk_.add({Kind::Ai, text, {}, id});
        if (whole) it->text = text;
        else it->text += text;
        ++talk_.revision;
    }

    void started(const Json& item) {
        const std::string &type = text_of(&item, "type"), &id = text_of(&item, "id");
        if (type == "mcpToolCall") talk_.add({Kind::Tool, text_of(&item, "tool"), gist(item.find("arguments")), id});
        else if (type == "commandExecution") talk_.add({Kind::Tool, type, text_of(&item, "command"), id});
        else if (type == "fileChange" || type == "webSearch") talk_.add({Kind::Tool, type, text_of(&item, "query"), id});
    }

    void completed(const Json* turn) {
        turn_.clear();
        if (text_of(turn, "status") != "failed") return talk_.finish();
        const Json* error = turn->find("error");
        std::string text = text_of(error, "message");
        // What the service has answered comes as it is.
        Json inner;
        if (!text.empty() && text[0] == '{' && !Json::parse(text, inner))
            if (const std::string& message = text_of(inner.find("error"), "message"); !message.empty()) text = message;
        if (text.empty()) text = "Codex: failed";
        if (text.find("model") != text.npos && text.find("not supported") != text.npos)
            text += tr("\nChoose another model below, or update Codex.", "\n请在下面换一个模型，或更新 Codex。");
        if (text_of(error, "codexErrorInfo") == "unauthorized") {
            talk_.signed_out = true;
            text += std::string("\n") + sign_in();
        }
        talk_.finish(std::move(text));
    }

    AiTalk& talk_;
    std::string mcp_, chosen_, effort_, thread_, turn_, waiting_, failure_;
    unsigned long game_ = 0;
    std::string rules_;
    bool stop_ = false;  // as soon as it is known what
};

}  // namespace

std::unique_ptr<AiSpeech> speak_codex(AiTalk& talk) { return std::make_unique<Codex>(talk); }

}  // namespace lens
