#include "agent/ai_chat.h"

#include <algorithm>

#include "common/ai_pipe.h"
#include "common/ai_prompt.h"
#include "common/language.h"

namespace lens {
namespace {

using Kind = AiEntry::Kind;
using Outcome = AiEntry::Outcome;

constexpr std::size_t kLongestText = 200000;  // fits into the pipe, so that the panel never waits
constexpr DWORD kPipeSize = 1 << 20;
constexpr std::size_t kLongestPast = 40000, kLongestDetail = 1500;  // of what an AI is told of a conversation it does not know

std::string utf8(const std::wstring& text) {
    std::string out(WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), static_cast<int>(out.size()), nullptr, nullptr);
    return out;
}
std::wstring wide(const std::string& text) {
    std::wstring out(MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), static_cast<int>(out.size()));
    return out;
}

// As programs take their command line apart again.
void argument(std::wstring& line, const std::wstring& text) {
    if (!line.empty()) line += L' ';
    line += L'"';
    std::size_t slashes = 0;
    for (const wchar_t c : text) {
        if (c == L'"') line.append(slashes + 1, L'\\');
        slashes = c == L'\\' ? slashes + 1 : 0;
        line += c;
    }
    line.append(slashes, L'\\');
    line += L'"';
}

// For a program that has just been started in the middle of a conversation, or takes over from another one.
std::string so_far(const std::vector<AiEntry>& entries) {
    std::string out;
    std::size_t used = 0;
    for (auto e = entries.rbegin(); e != entries.rend(); ++e) {
        std::string line;
        if (e->kind == Kind::User) line = "User: " + e->text + (e->detail.empty() ? "" : " [selected: " + e->detail + "]");
        else if (e->kind == Kind::Ai) line = "You: " + e->text;
        else if (e->kind == Kind::Tool) line = "You used " + e->text + (e->outcome == Outcome::Bad ? ", which failed: " : ": ") + (e->detail.size() > kLongestDetail ? e->detail.substr(0, kLongestDetail) + " ..." : e->detail);
        else continue;
        if ((used += line.size()) > kLongestPast) {
            out = "(What was said earlier is left out.)\n" + out;
            break;
        }
        out = line + "\n" + out;
    }
    if (out.empty()) return out;
    return "[This conversation began before you were started. What was said so far, without the results of tools. The game may have changed since, and numbers of objects are no longer valid:]\n" + out + "[Now the user says:]\n";
}

}  // namespace

const std::string& text_of(const Json* j, const char* name) {
    static const std::string kNone;
    const Json* f = j ? j->find(name) : nullptr;
    return f && f->kind == Json::Kind::Text ? f->text : kNone;
}

std::string gist(const Json* input) {
    for (const char* name : {"text", "name", "class", "object", "path", "code", "folder"})
        if (const std::string& t = text_of(input, name); !t.empty()) return t;
    return {};
}

void AiTalk::add(AiEntry e) {
    entries.push_back(std::move(e));
    writing = false;
    ++revision;
}
void AiTalk::outcome(const std::string& id, bool good) {
    const auto it = std::find_if(entries.rbegin(), entries.rend(), [&](const AiEntry& e) { return e.kind == Kind::Tool && e.id == id; });
    if (it != entries.rend()) it->outcome = good ? Outcome::Good : Outcome::Bad, ++revision;
}
void AiTalk::finish(std::string error) {
    writing = false;
    std::erase_if(entries, [](const AiEntry& e) { return e.kind == Kind::Ai && e.text.empty(); });
    if (stopping) add({Kind::Note, tr("Stopped", "已停止")});
    else if (!error.empty()) add({Kind::Error, std::move(error)});
    ++revision;
    busy = stopping = false;
}

void AiChat::use(AiKind kind, std::wstring program, std::string model, std::string effort) {
    end();
    kind_ = kind;
    program_ = std::move(program);
    chosen_ = std::move(model);
    effort_ = std::move(effort);
    std::lock_guard lock(mutex_);
    speech_.reset();
    talk_.models.clear();
    talk_.model.clear();
    talk_.own.clear();
    talk_.effort.clear();
    talk_.own_effort.clear();
    talk_.plan.clear();
    talk_.by_key = talk_.signed_out = false;
}
void AiChat::choose(std::string model, std::string effort) {
    chosen_ = std::move(model);
    effort_ = std::move(effort);
    const bool now = running();
    std::lock_guard lock(mutex_);
    if (now) return speech_->choose(chosen_, effort_);
    talk_.model = chosen_.empty() ? talk_.own : chosen_;
    talk_.effort = effort_.empty() ? talk_.own_effort : effort_;
}
void AiChat::prepare() {
    std::string error;
    if (!installed() || running() || start(error)) return;
    std::lock_guard lock(mutex_);
    talk_.add({Kind::Error, error});
}

bool AiChat::start(std::string& error) {
    end();
    const auto failed = [&](const char* what) {
        error = std::string(tr("Could not start ", "无法启动 ")) + name(kind_) + tr(": ", "：") + what + " " + std::to_string(GetLastError());
        return false;
    };
    const std::string rules = ai::prompt(std::filesystem::path(mcp_).parent_path(), ai::kChat);
    if (rules.empty()) {
        error = std::string(tr("This file is missing or empty; unpack LudoLens again: ", "这个文件不见了或是空的，请重新解压 LudoLens：")) + ai::kChat;
        return false;
    }
    // Closed together with the game's process, however that ends, and takes along all that was started.
    job_ = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job_ || !SetInformationJobObject(job_, JobObjectExtendedLimitInformation, &limits, sizeof(limits))) return failed("job");

    SECURITY_ATTRIBUTES shared{sizeof(shared), nullptr, TRUE};
    HANDLE theirs[3] = {}, out = nullptr, errors = nullptr;
    const bool pipes = CreatePipe(&theirs[0], &in_, &shared, kPipeSize) && CreatePipe(&out, &theirs[1], &shared, kPipeSize) && CreatePipe(&errors, &theirs[2], &shared, 0);
    for (const HANDLE ours : {in_, out, errors})
        if (ours) SetHandleInformation(ours, HANDLE_FLAG_INHERIT, 0);

    auto speech = kind_ == AiKind::Claude ? speak_claude(talk_) : speak_codex(talk_);
    std::wstring line;
    argument(line, program_);
    for (const std::string& a : speech->arguments(utf8(mcp_), GetCurrentProcessId(), rules)) argument(line, wide(a));

    // Only these three handles; the game may have others that can be inherited.
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<char> space(size);
    STARTUPINFOEXW info{};
    info.StartupInfo.cb = sizeof(info);
    info.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    info.StartupInfo.hStdInput = theirs[0];
    info.StartupInfo.hStdOutput = theirs[1];
    info.StartupInfo.hStdError = theirs[2];
    info.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(space.data());
    PROCESS_INFORMATION made{};
    bool ok = false;
    if (pipes && InitializeProcThreadAttributeList(info.lpAttributeList, 1, 0, &size)) {
        std::wstring variables = programs::environment(kind_, use_key_);
        const std::wstring folder = mcp_.substr(0, mcp_.find_last_of(L'\\'));
        ok = UpdateProcThreadAttribute(info.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, theirs, sizeof(theirs), nullptr, nullptr) &&
             CreateProcessW(program_.c_str(), line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT, variables.empty() ? nullptr : variables.data(), folder.c_str(), &info.StartupInfo, &made);
        const DWORD code = GetLastError();
        DeleteProcThreadAttributeList(info.lpAttributeList);
        SetLastError(code);
    }
    if (ok && !AssignProcessToJobObject(job_, made.hProcess)) {
        const DWORD code = GetLastError();
        TerminateProcess(made.hProcess, 1);
        SetLastError(code);
        ok = false;
    }
    if (!ok) failed("process");
    else ResumeThread(made.hThread);
    if (made.hThread) CloseHandle(made.hThread);
    process_ = made.hProcess;
    for (const HANDLE h : theirs)
        if (h) CloseHandle(h);
    if (!ok) {
        if (out) CloseHandle(out);
        if (errors) CloseHandle(errors);
        end();
        return false;
    }
    ending_ = false;
    fresh_ = true;
    {
        std::lock_guard lock(mutex_);
        speech_ = std::move(speech);
        speech_->choose(chosen_, effort_);
        talk_.say = [this](const std::string& l) { return say(l); };
        speech_->begin();
    }
    reader_ = std::thread([this, out] { read(out); });
    errors_reader_ = std::thread([this, errors] { read_errors(errors); });
    return true;
}

void AiChat::end() {
    ending_ = true;
    if (job_) TerminateJobObject(job_, 0);  // which also ends what the readers wait for
    if (reader_.joinable()) reader_.join();
    if (errors_reader_.joinable()) errors_reader_.join();
    for (HANDLE* h : {&in_, &process_, &job_})
        if (*h) CloseHandle(std::exchange(*h, nullptr));
    std::lock_guard lock(mutex_);
    talk_.busy = talk_.stopping = talk_.writing = false;
    talk_.say = nullptr;
    complaints_.clear();
}

void AiChat::reset() {
    end();
    std::lock_guard lock(mutex_);
    talk_.entries.clear();
    ++talk_.revision;
}

void AiChat::open(std::vector<Entry> entries) {
    end();
    std::lock_guard lock(mutex_);
    talk_.entries = std::move(entries);
    ++talk_.revision;
}

bool AiChat::say(const std::string& line) {
    const std::string all = line + "\n";
    DWORD written = 0;
    return in_ && WriteFile(in_, all.data(), static_cast<DWORD>(all.size()), &written, nullptr) && written == all.size();
}

void AiChat::send(const std::string& text, const std::string& about, const std::string& shown) {
    if (busy() || text.empty()) return;
    std::string before;
    {
        std::lock_guard lock(mutex_);
        before = so_far(talk_.entries);
        talk_.add({Kind::User, text, shown});
    }
    since_ = GetTickCount64();
    std::string error;
    if (text.size() > kLongestText) error = tr("This text is too long", "这段文字太长了");
    else if (!running()) start(error);
    std::lock_guard lock(mutex_);
    if (!error.empty()) return talk_.add({Kind::Error, error});
    if (!std::exchange(fresh_, false)) before.clear();  // it was there
    talk_.busy = true;
    talk_.stopping = false;
    speech_->send(ai::clean(before + (about.empty() ? text : text + "\n\n[" + about + "]")));
}

void AiChat::stop() {
    if (!busy()) return;
    {
        std::lock_guard lock(mutex_);
        if (!talk_.busy) return;
        if (!talk_.stopping.exchange(true) && speech_->interrupt()) return;
    }
    end();
    std::lock_guard lock(mutex_);
    talk_.add({Kind::Note, tr("Stopped", "已停止")});
}

bool AiChat::take(std::uint64_t& revision, std::vector<Entry>& out) const {
    std::lock_guard lock(mutex_);
    if (revision == talk_.revision) return false;
    revision = talk_.revision;
    out = talk_.entries;
    return true;
}
AiChat::State AiChat::state() const {
    std::lock_guard lock(mutex_);
    return {talk_.model, talk_.effort, talk_.own, talk_.own_effort, talk_.plan, talk_.by_key, talk_.signed_out, talk_.models};
}

void AiChat::read(HANDLE from) {
    std::string waiting;
    std::vector<char> piece(65536);
    for (DWORD bytes = 0; ReadFile(from, piece.data(), static_cast<DWORD>(piece.size()), &bytes, nullptr) && bytes;) {
        std::size_t seen = waiting.size(), begin = 0;
        waiting.append(piece.data(), bytes);
        for (std::size_t end; (end = waiting.find('\n', seen)) != waiting.npos; seen = begin = end + 1) {
            Json message;
            if (Json::parse(std::string_view(waiting).substr(begin, end - begin), message)) continue;
            std::lock_guard lock(mutex_);
            speech_->hear(message);
        }
        waiting.erase(0, begin);
    }
    CloseHandle(from);
    if (ending_ || !talk_.busy) return;
    // It ended in the middle of an answer. What it complained about may still be on its way.
    Sleep(200);
    std::lock_guard lock(mutex_);
    if (talk_.busy) talk_.finish(name(kind_) + std::string(tr(" has ended", " 已经退出")) + (complaints_.empty() ? "" : ": " + ai::clean(complaints_)));
}

void AiChat::read_errors(HANDLE from) {
    char piece[4096];
    for (DWORD bytes = 0; ReadFile(from, piece, sizeof(piece), &bytes, nullptr) && bytes;) {
        std::lock_guard lock(mutex_);
        complaints_.append(piece, bytes);
        if (complaints_.size() > 2000) complaints_.erase(0, complaints_.size() - 2000);
    }
    CloseHandle(from);
}

}  // namespace lens
