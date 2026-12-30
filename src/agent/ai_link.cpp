#include "agent/ai_link.h"

#include <sddl.h>

#include <cstdio>
#include <list>
#include <vector>

#include "common/ai_pipe.h"
#include "common/language.h"

namespace lens {
namespace {

constexpr DWORD kMostClients = 8;

// Lets in the user who runs the game, and nobody else.
class OnlyMe {
public:
    OnlyMe() {
        HANDLE token = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return;
        DWORD size = 0;
        GetTokenInformation(token, TokenUser, nullptr, 0, &size);
        std::vector<char> user(size);
        wchar_t* sid = nullptr;
        if (size && GetTokenInformation(token, TokenUser, user.data(), size, &size) && ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(user.data())->User.Sid, &sid)) {
            const std::wstring rule = L"D:P(A;;GA;;;" + std::wstring(sid) + L")";
            ConvertStringSecurityDescriptorToSecurityDescriptorW(rule.c_str(), SDDL_REVISION_1, &attributes_.lpSecurityDescriptor, nullptr);
            LocalFree(sid);
        }
        CloseHandle(token);
    }
    ~OnlyMe() { LocalFree(attributes_.lpSecurityDescriptor); }
    OnlyMe(const OnlyMe&) = delete;
    SECURITY_ATTRIBUTES* get() { return attributes_.lpSecurityDescriptor ? &attributes_ : nullptr; }

private:
    SECURITY_ATTRIBUTES attributes_{sizeof(SECURITY_ATTRIBUTES), nullptr, FALSE};
};

HANDLE make_pipe(bool first) {
    OnlyMe rule;
    if (!rule.get()) return INVALID_HANDLE_VALUE;
    const std::wstring name = std::wstring(L"\\\\.\\pipe\\") + ai::kPipe + std::to_wstring(GetCurrentProcessId());
    return CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | (first ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0),
                            PIPE_TYPE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, kMostClients, 65536, 65536, 0, rule.get());
}

}  // namespace

AiLink::AiLink(IRuntime& rt, script::ScriptHost& host, LogTap& log, AiTools::Tree tree, std::filesystem::path memory, std::shared_ptr<GameAssets> assets)
    : tools_(std::make_shared<AiTools>(rt, host, log, std::move(tree), std::move(assets))), memory_(std::move(memory)), ending_event_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {
    const Json json = settings::read(memory_);
    const Json* ai = json.find("ai");
    const Json* allowed = ai ? ai->find("allowed") : nullptr;
    if (allowed && allowed->truth) start();
}

AiLink::~AiLink() {
    end();
    CloseHandle(ending_event_);
}

void AiLink::turn(bool on) {
    if (on == this->on()) return;
    on ? start() : end();
    if (on && !this->on()) return;
    settings::update(memory_, [on](Json& json) { json.at("ai").at("allowed") = Json::of(on); });
}

void AiLink::start() {
    complain({});
    ending_ = false;
    ResetEvent(ending_event_);
    // The first one is made here: if another program had the name already, it would be somebody else's pipe.
    const HANDLE first = make_pipe(true);
    if (first == INVALID_HANDLE_VALUE) return complain(tr("The connection could not be opened, error ", "无法打开连接，错误 ") + std::to_string(GetLastError()));
    listener_ = std::thread([this, first] { listen(first); });
}

void AiLink::end() {
    if (!listener_.joinable()) return;
    ending_ = true;
    SetEvent(ending_event_);
    listener_.join();
}

std::string AiLink::error() const {
    std::lock_guard lock(mutex_);
    return error_;
}
void AiLink::complain(std::string text) {
    std::lock_guard lock(mutex_);
    error_ = std::move(text);
}
std::pair<std::string, int> AiLink::last_use() const {
    std::lock_guard lock(mutex_);
    return {used_, static_cast<int>((GetTickCount64() - used_at_) / 1000)};
}

bool AiLink::finish(void* pipe, OVERLAPPED& operation, bool begun, DWORD& bytes) {
    if (!begun && GetLastError() != ERROR_IO_PENDING) return false;
    const HANDLE events[] = {operation.hEvent, ending_event_};
    if (WaitForMultipleObjects(2, events, FALSE, INFINITE) != WAIT_OBJECT_0) CancelIoEx(pipe, &operation);
    return GetOverlappedResult(pipe, &operation, &bytes, TRUE) && !ending_;
}

void AiLink::listen(void* first) {
    struct Client {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> done;
    };
    std::list<Client> clients;
    const auto tidy = [&](bool all) {
        for (auto it = clients.begin(); it != clients.end();) {
            if (!all && !*it->done) {
                ++it;
                continue;
            }
            it->thread.join();
            it = clients.erase(it);
        }
    };
    OVERLAPPED operation{};
    operation.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE pipe = first;
    while (!ending_) {
        if (pipe == INVALID_HANDLE_VALUE) {  // as many as there may be
            if (WaitForSingleObject(ending_event_, 50) == WAIT_OBJECT_0) break;
            tidy(false);
            pipe = make_pipe(false);
            continue;
        }
        ResetEvent(operation.hEvent);
        DWORD bytes = 0;
        const bool here = ConnectNamedPipe(pipe, &operation) || GetLastError() == ERROR_PIPE_CONNECTED || finish(pipe, operation, false, bytes);
        if (!here || ending_) {
            CloseHandle(pipe);
            pipe = INVALID_HANDLE_VALUE;
            continue;
        }
        tidy(false);
        // The next one before this one is served, so that the name is never free for others.
        const HANDLE next = make_pipe(false);
        const auto done = std::make_shared<std::atomic<bool>>(false);
        clients.push_back({std::thread([this, pipe, done] {
                               serve(pipe);
                               *done = true;
                           }),
                           done});
        pipe = next;
    }
    if (pipe != INVALID_HANDLE_VALUE) CloseHandle(pipe);
    CloseHandle(operation.hEvent);
    tidy(true);
}

void AiLink::serve(void* pipe) {
    OVERLAPPED operation{};
    operation.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    std::string waiting;
    std::vector<char> piece(65536);
    for (;;) {
        DWORD bytes = 0;
        ResetEvent(operation.hEvent);
        if (!finish(pipe, operation, ReadFile(pipe, piece.data(), static_cast<DWORD>(piece.size()), nullptr, &operation), bytes) || !bytes) break;
        waiting.append(piece.data(), bytes);
        if (waiting.size() > ai::kLongestMessage) break;
        bool sent = true;
        for (std::size_t end; sent && (end = waiting.find('\n')) != waiting.npos; waiting.erase(0, end + 1)) {
            Json request;
            const Json *tool = nullptr, *given = nullptr;
            static const Json kNothing;
            AiTools::Answer answer{"The message makes no sense", true};
            if (!Json::parse(std::string_view(waiting).substr(0, end), request) && (tool = request.find("tool")) != nullptr) {
                given = request.find("arguments");
                {
                    std::lock_guard lock(mutex_);
                    used_ = tool->text.substr(0, 40);
                    used_at_ = GetTickCount64();
                }
                answer = tools_->run(tool->text, given ? *given : kNothing, ending_);
            }
            const std::string reply = "{\"text\": " + Json::quote(ai::clean(answer.text)) + ", \"error\": " + (answer.error ? "true" : "false") +
                                      (answer.pixels.empty() ? "" : ", \"width\": " + std::to_string(answer.width) + ", \"height\": " + std::to_string(answer.height) + ", \"pixels\": \"" + ai::base64(answer.pixels) + "\"") + "}\n";
            for (std::size_t at = 0; sent && at < reply.size(); at += bytes) {
                ResetEvent(operation.hEvent);
                sent = finish(pipe, operation, WriteFile(pipe, reply.data() + at, static_cast<DWORD>(reply.size() - at), nullptr, &operation), bytes) && bytes;
            }
        }
        if (!sent) break;
    }
    CloseHandle(operation.hEvent);
    DisconnectNamedPipe(pipe);
    CloseHandle(pipe);
}

}  // namespace lens
