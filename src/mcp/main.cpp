// The user's AI program starts this and talks to it over the standard streams with the Model Context Protocol; it passes
// the calls on to the game over a pipe, see common/ai_pipe.h. It has no state, so games may come and go meanwhile.
// Speaks the revision 2026-07-28, where each request tells its version, and the older ones that begin with `initialize`.
#include <windows.h>
#include <fcntl.h>
#include <io.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <list>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "common/ai_pipe.h"
#include "common/ai_prompt.h"
#include "common/json.h"
#include "common/version.h"
#include "mcp/capture.h"
#include "mcp/tools.h"

namespace {

using lens::Json;
constexpr char kModern[] = "2026-07-28";
const char* const kLegacy[] = {"2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05"};
constexpr char kServer[] = R"({"name": "ludolens", "title": "LudoLens", "version": ")" LUDOLENS_VERSION R"("})";

std::mutex g_mutex;  // of all below
std::set<std::string> g_running, g_cancelled;  // ids of calls

std::string utf8(const std::wstring& text) {
    std::string out(WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), static_cast<int>(out.size()), nullptr, nullptr);
    return out;
}

std::string instructions() {
    wchar_t self[MAX_PATH];
    const std::filesystem::path folder = std::filesystem::path(std::wstring(self, GetModuleFileNameW(nullptr, self, MAX_PATH))).parent_path();
    std::string text = lens::ai::prompt(folder, lens::ai::kModding);
    if (!text.empty()) return text;
    std::fprintf(stderr, "%s is missing or empty\n", lens::ai::kModding);
    return std::string("The file ") + lens::ai::kModding + " of LudoLens is missing or empty, so you do not know how to work with it. Tell the user this first, and that unpacking LudoLens again brings the file back.";
}

// ---- games ----

struct Game {
    DWORD process{};
    std::string name;  // of its program
};

DWORD g_only = 0;  // the game that this program belongs to, if it was started for one: --game <process>

std::vector<Game> games() {
    std::vector<Game> all;
    WIN32_FIND_DATAW found;
    const HANDLE search = FindFirstFileW(L"\\\\.\\pipe\\*", &found);
    if (search == INVALID_HANDLE_VALUE) return all;
    const std::wstring start = lens::ai::kPipe;
    do {
        const std::wstring name = found.cFileName;
        if (!name.starts_with(start)) continue;
        Game g;
        g.process = std::wcstoul(name.c_str() + start.size(), nullptr, 10);
        if (!g.process || (g_only && g.process != g_only) || std::any_of(all.begin(), all.end(), [&](const Game& other) { return other.process == g.process; })) continue;
        if (const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, g.process)) {
            wchar_t path[1024];
            DWORD size = 1024;
            if (QueryFullProcessImageNameW(process, 0, path, &size)) {
                g.name = utf8(std::wstring(path, size));
                g.name.erase(0, g.name.find_last_of('\\') + 1);
            }
            CloseHandle(process);
        }
        all.push_back(std::move(g));
    } while (FindNextFileW(search, &found));
    FindClose(search);
    return all;
}

struct Answer {
    std::string text;
    bool error = true;
    std::vector<std::string> pictures{};  // JPEG
    std::vector<int> times{};             // of each
};

Answer ask(const Game& game, const std::string& request) {
    const std::wstring name = std::wstring(L"\\\\.\\pipe\\") + lens::ai::kPipe + std::to_wstring(game.process);
    HANDLE pipe = INVALID_HANDLE_VALUE;
    for (int i = 0; i < 100 && pipe == INVALID_HANDLE_VALUE; ++i) {
        // The game cannot act in our name.
        pipe = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
        if (pipe != INVALID_HANDLE_VALUE) break;
        const DWORD error = GetLastError();
        if (error == ERROR_ACCESS_DENIED) return {"The game runs as administrator, or as another user, so this program may not reach it. The user has to start the AI program in the same way."};
        if (error != ERROR_PIPE_BUSY) return {"The game has just ended, or access for AI was turned off."};
        Sleep(50);
    }
    if (pipe == INVALID_HANDLE_VALUE) return {"The game is busy with other calls."};
    ULONG server = 0;
    std::string reply;
    if (GetNamedPipeServerProcessId(pipe, &server) && server == game.process) {
        bool good = true;
        DWORD bytes = 0;
        for (std::size_t at = 0; good && at < request.size(); at += bytes) good = WriteFile(pipe, request.data() + at, static_cast<DWORD>(request.size() - at), &bytes, nullptr) && bytes;
        std::vector<char> piece(65536);
        while (good && !reply.ends_with('\n') && reply.size() < lens::ai::kLongestMessage) {
            good = ReadFile(pipe, piece.data(), static_cast<DWORD>(piece.size()), &bytes, nullptr) && bytes;
            if (good) reply.append(piece.data(), bytes);
        }
    }
    CloseHandle(pipe);
    Json json;
    const Json *text = nullptr, *error = nullptr;
    if (!reply.ends_with('\n') || Json::parse(reply, json) || !(text = json.find("text")) || !(error = json.find("error"))) return {"The game ended during this call, or LudoLens was removed from it."};
    Answer out{text->text, error->truth};
    if (const Json *pixels = json.find("pixels"), *width = json.find("width"), *height = json.find("height"); pixels && width && height) {
        try {
            out.pictures.push_back(lens::mcp::jpeg(lens::ai::from_base64(pixels->text), static_cast<unsigned>(width->number), static_cast<unsigned>(height->number)));
        } catch (const std::exception& e) {
            return {e.what()};
        }
    }
    return out;
}

std::string written(const Json& j) {
    switch (j.kind) {
        case Json::Kind::Bool: return j.truth ? "true" : "false";
        case Json::Kind::Text: return Json::quote(j.text);
        case Json::Kind::Number: {
            char text[40];
            if (std::floor(j.number) == j.number && std::fabs(j.number) < 1e15) std::snprintf(text, sizeof(text), "%.0f", j.number);
            else std::snprintf(text, sizeof(text), "%.17g", j.number);
            return text;
        }
        case Json::Kind::List: {
            std::string out = "[";
            for (const auto& i : j.items) out += (&i == &j.items.front() ? "" : ", ") + written(i);
            return out + "]";
        }
        case Json::Kind::Table: {
            std::string out = "{";
            for (const auto& f : j.fields) out += (&f == &j.fields.front() ? "" : ", ") + Json::quote(f.first) + ": " + written(f.second);
            return out + "}";
        }
        default: return "null";
    }
}

std::string request(const std::string& tool, const std::string& arguments) { return "{\"tool\": " + Json::quote(tool) + ", \"arguments\": " + arguments + "}\n"; }

Answer screenshot(const Game& game, const Json& arguments) {
    const Json *code = arguments.find("code"), *after = arguments.find("after"), *part = arguments.find("area"), *when = arguments.find("when");
    if (code && code->kind == Json::Kind::Null) code = nullptr;
    if (code && code->kind != Json::Kind::Text) return {"code has to be a text"};
    if (when && when->kind == Json::Kind::Null) when = nullptr;
    if (when && (when->kind != Json::Kind::Text || when->text.empty())) return {"when has to be a text"};
    std::vector<int> times;
    if (after && after->kind == Json::Kind::List)
        for (const auto& t : after->items) {
            if (t.kind != Json::Kind::Number || !(t.number >= 0 && t.number <= 15000)) return {"after has to hold numbers from 0 to 15000"};
            times.push_back(static_cast<int>(t.number));
        }
    else if (after && after->kind != Json::Kind::Null) return {"after has to be a list of numbers"};
    if (times.empty()) times.push_back(code ? 200 : 0);
    if (times.size() > 6) return {"At most 6 pictures at a time"};
    std::sort(times.begin(), times.end());
    lens::mcp::Area area;
    if (part && part->kind != Json::Kind::Null) {
        const auto& p = part->items;
        if (part->kind != Json::Kind::List || p.size() != 4 || std::any_of(p.begin(), p.end(), [](const Json& n) { return n.kind != Json::Kind::Number || !(n.number >= 0 && n.number <= 1); }) || p[0].number >= 1 || p[1].number >= 1 ||
            p[2].number <= 0 || p[3].number <= 0)
            return {"area has to be [left, top, width, height], each from 0 to 1"};
        area = {p[0].number, p[1].number, p[2].number, p[3].number};
    }
    // The game is asked for its window, so that there are no pictures unless the user has allowed access.
    const Answer window = ask(game, request("window", "{}"));
    if (window.error) return window;
    char* rest = nullptr;
    const HWND handle = reinterpret_cast<HWND>(static_cast<std::uintptr_t>(std::strtoull(window.text.c_str(), &rest, 10)));
    DWORD process = 0;
    GetWindowThreadProcessId(handle, &process);
    if (process != game.process) return {"The game has no window now."};
    Answer out, ran{"", false};
    std::thread runner, waiter;
    std::atomic<int> seen{when ? -1 : 1};  // -1 while waiting, else whether the line has come
    const std::string number = std::to_string(std::strtoull(rest, nullptr, 10));
    try {
        out.pictures = lens::mcp::film(handle, times, area, [&] {
            if (when) waiter = std::thread([&] { seen = ask(game, request("await_line", "{\"wait\": 15, \"after\": " + number + ", \"text\": " + Json::quote(when->text) + "}")).text == "yes"; });
            if (code) runner = std::thread([&] { ran = ask(game, request("run_lua", "{\"code\": " + Json::quote(code->text) + "}")); });
        }, [&] { return seen >= 0; });
        out.times = times;
        out.error = false;
    } catch (const std::exception& e) {
        out.text = e.what();
    }
    if (runner.joinable()) runner.join();
    if (waiter.joinable()) waiter.join();
    if (!out.error && !seen) out.text = "No new line of the log contains " + when->text + ", so the times count from the end of the wait.";
    if (code && (out.error || ran.error)) out.text += (out.text.empty() ? "" : "\n") + std::string(ran.error ? "The code failed:\n" : "The code wrote:\n") + ran.text;
    else if (code) out.text += (out.text.empty() ? "" : "\n") + ("The code wrote:\n" + ran.text);
    out.error |= ran.error;
    return out;
}

Answer call(const std::string& tool, const Json& arguments) {
    const auto all = games();
    std::string list;
    for (const auto& g : all) list += "\n  " + g.name + ", process " + std::to_string(g.process);
    if (all.empty())
        return {"No game is connected. The user has to start a game, start LudoLens.exe and choose the game there, and then, in the panel inside the game, click AI and allow it. "
                "Then call this again; nothing else has to be restarted."};
    std::string wanted;
    if (const Json* g = arguments.find("game")) wanted = g->kind == Json::Kind::Text ? g->text : g->kind == Json::Kind::Number ? written(*g) : "";
    std::vector<Game> fits;
    const auto lower = [](std::string s) {
        for (char& c : s)
            if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        return s;
    };
    for (const auto& g : all)
        if (wanted.empty() || wanted == std::to_string(g.process) || lower(g.name).find(lower(wanted)) != std::string::npos) fits.push_back(g);
    if (fits.empty()) return {"There is no game " + wanted + ". These are connected:" + list};
    if (fits.size() > 1) return {"Several games are connected. Say which one with the argument game, its name or process number:" + list};
    if (tool == "screenshot") return screenshot(fits.front(), arguments);
    return ask(fits.front(), request(tool, arguments.kind == Json::Kind::Table ? written(arguments) : "{}"));
}

// ---- the protocol ----

void send(std::string message) {
    // One message is one line.
    std::replace(message.begin(), message.end(), '\n', ' ');
    message += '\n';
    std::lock_guard lock(g_mutex);
    std::fwrite(message.data(), 1, message.size(), stdout);
    std::fflush(stdout);
}
void reply(const std::string& id, const std::string& result) { send("{\"jsonrpc\": \"2.0\", \"id\": " + id + ", \"result\": " + result + "}"); }
void refuse(const std::string& id, int code, const std::string& message, const std::string& data = {}) {
    send("{\"jsonrpc\": \"2.0\", \"id\": " + id + ", \"error\": {\"code\": " + std::to_string(code) + ", \"message\": " + Json::quote(message) + (data.empty() ? "" : ", \"data\": " + data) + "}}");
}

const Json& tools() {
    static const Json all = [] {
        Json j;
        Json::parse(lens::mcp::kTools, j);
        return j;
    }();
    return all;
}

std::string tool_list() {
    std::string out = "[";
    for (const auto& t : tools().items) {
        const auto text = [&](const char* name) { return written(*t.find(name)); };
        std::string properties = text("properties");
        properties.pop_back();
        if (properties != "{") properties += ", ";
        properties += R"("game": {"type": "string", "description": "Only if several games are connected: the name of its program or its process number"}})";
        const bool reads = t.find("readOnly")->truth;
        out += std::string(out.size() > 1 ? ", " : "") + "{\"name\": " + text("name") + ", \"title\": " + text("title") + ", \"description\": " + text("description") +
               ", \"inputSchema\": {\"type\": \"object\", \"properties\": " + properties + ", \"required\": " + text("required") + "}, \"annotations\": {\"readOnlyHint\": " + (reads ? "true" : "false") +
               ", \"destructiveHint\": " + (!reads && (t.find("destructive") || t.find("name")->text == "run_lua" || t.find("name")->text == "screenshot") ? "true" : "false") + ", \"openWorldHint\": false}}";
    }
    return out + "]";
}

std::string supported() {
    std::string out = "[" + Json::quote(kModern);
    for (const char* v : kLegacy) out += ", " + Json::quote(v);
    return out + "]";
}

std::list<std::thread> g_calls;  // only the main thread touches these

void handle(const std::string& line) {
    Json message;
    if (Json::parse(line, message)) return refuse("null", -32700, "This is not JSON");
    const Json *id = message.find("id"), *method = message.find("method"), *params = message.find("params");
    static const Json kNothing;
    if (!params) params = &kNothing;
    if (!method || method->kind != Json::Kind::Text) {
        if (!message.find("result") && !message.find("error")) refuse("null", -32600, "This is not a request");
        return;
    }
    const std::string& m = method->text;
    if (!id) {
        if (m != "notifications/cancelled") return;
        if (const Json* which = params->find("requestId")) {
            std::lock_guard lock(g_mutex);
            if (const std::string text = written(*which); g_running.contains(text)) g_cancelled.insert(text);
        }
        return;
    }
    if (id->kind != Json::Kind::Text && id->kind != Json::Kind::Number) return refuse("null", -32600, "The id has to be a text or a number");
    const std::string number = written(*id);

    const Json* meta = params->find("_meta");
    const Json* version = meta ? meta->find("io.modelcontextprotocol/protocolVersion") : nullptr;
    const bool modern = version || m == "server/discover";
    if (modern) {
        if (!version || version->kind != Json::Kind::Text) return refuse(number, -32602, "_meta has to give io.modelcontextprotocol/protocolVersion");
        if (version->text != kModern) return refuse(number, -32022, "Unsupported protocol version", "{\"supported\": " + supported() + ", \"requested\": " + Json::quote(version->text) + "}");
        const Json* can = meta->find("io.modelcontextprotocol/clientCapabilities");
        if (!can || can->kind != Json::Kind::Table) return refuse(number, -32602, "_meta has to give io.modelcontextprotocol/clientCapabilities");
    }
    const std::string start = modern ? std::string(R"({"resultType": "complete", "_meta": {"io.modelcontextprotocol/serverInfo": )") + kServer + "}, " : "{";
    const std::string kept = modern ? R"(, "ttlMs": 3600000, "cacheScope": "public"})" : "}";

    if (m == "server/discover") return reply(number, start + "\"supportedVersions\": " + supported() + ", \"capabilities\": {\"tools\": {}}, \"instructions\": " + Json::quote(instructions()) + kept);
    if (m == "initialize" && !modern) {
        const Json* wanted = params->find("protocolVersion");
        std::string use = kLegacy[0];
        for (const char* v : kLegacy)
            if (wanted && wanted->text == v) use = v;
        return reply(number, "{\"protocolVersion\": " + Json::quote(use) + ", \"capabilities\": {\"tools\": {}}, \"serverInfo\": " + kServer + ", \"instructions\": " + Json::quote(instructions()) + "}");
    }
    if (m == "ping" && !modern) return reply(number, "{}");
    if (m == "tools/list") return reply(number, start + "\"tools\": " + tool_list() + kept);
    if (m != "tools/call") return refuse(number, -32601, "There is no method " + m);

    const Json *name = params->find("name"), *given = params->find("arguments");
    const auto& all = tools().items;
    if (!name || std::none_of(all.begin(), all.end(), [&](const Json& t) { return t.find("name")->text == name->text; })) return refuse(number, -32602, "Unknown tool: " + (name ? name->text : ""));
    if (given && given->kind != Json::Kind::Table && given->kind != Json::Kind::Null) return refuse(number, -32602, "arguments has to be an object");
    {
        std::lock_guard lock(g_mutex);
        g_running.insert(number);
    }
    g_calls.emplace_back([number, start, tool = name->text, arguments = given ? *given : kNothing] {
        const Answer a = call(tool, arguments);
        {
            std::lock_guard lock(g_mutex);
            g_running.erase(number);
            if (g_cancelled.erase(number)) return;
        }
        std::string content;
        const auto add = [&](const std::string& part) { content += (content.empty() ? "{" : ", {") + part + "}"; };
        if (!a.text.empty() || a.pictures.empty()) add("\"type\": \"text\", \"text\": " + Json::quote(a.text));
        for (std::size_t i = 0; i < a.pictures.size(); ++i) {
            if (a.pictures.size() > 1) add("\"type\": \"text\", \"text\": \"After " + std::to_string(a.times[i]) + " ms:\"");
            add("\"type\": \"image\", \"mimeType\": \"image/jpeg\", \"data\": \"" + lens::ai::base64(a.pictures[i]) + "\"");
        }
        reply(number, start + "\"content\": [" + content + "], \"isError\": " + (a.error ? "true" : "false") + "}");
    });
}

}  // namespace

int main(int count, char** given) {
    if (count == 3 && std::string(given[1]) == "--game") g_only = std::strtoul(given[2], nullptr, 10);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);  // sizes of windows in real pixels
    std::setvbuf(stdout, nullptr, _IOFBF, 1 << 16);
    _setmode(_fileno(stdout), _O_BINARY);
    const HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    std::string waiting;
    std::vector<char> piece(65536);
    for (DWORD bytes = 0; ReadFile(in, piece.data(), static_cast<DWORD>(piece.size()), &bytes, nullptr) && bytes;) {
        waiting.append(piece.data(), bytes);
        std::size_t from = 0;
        for (std::size_t end; (end = waiting.find('\n', from)) != waiting.npos; from = end + 1) {
            std::string line = waiting.substr(from, end - from);
            if (line.ends_with('\r')) line.pop_back();
            if (!line.empty()) handle(line);
        }
        waiting.erase(0, from);
        if (waiting.size() > lens::ai::kLongestMessage) return 1;
        // Threads that have ended.
        for (auto it = g_calls.begin(); it != g_calls.end();) {
            if (WaitForSingleObject(it->native_handle(), 0) != WAIT_OBJECT_0) {
                ++it;
                continue;
            }
            it->join();
            it = g_calls.erase(it);
        }
    }
    // The other side is gone. Calls that are nearly done may still end.
    const ULONGLONG until = GetTickCount64() + 3000;
    for (auto& t : g_calls) {
        const ULONGLONG now = GetTickCount64();
        WaitForSingleObject(t.native_handle(), now < until ? static_cast<DWORD>(until - now) : 0);
    }
    std::fflush(stdout);
    ExitProcess(0);
}
