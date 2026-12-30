#include "agent/log_file.h"

#include <algorithm>
#include <cstdio>
#include <cwchar>
#include <system_error>
#include <vector>

#include "common/settings.h"
#include "script/files.h"
#include "script/folders.h"

namespace lens {
namespace {

namespace fs = std::filesystem;

SYSTEMTIME local(const FILETIME& utc) {
    SYSTEMTIME world{}, here{};
    FileTimeToSystemTime(&utc, &world);
    if (!SystemTimeToTzSpecificLocalTime(nullptr, &world, &here)) here = world;
    return here;
}

FILETIME now() {
    FILETIME t;
    GetSystemTimePreciseAsFileTime(&t);
    return t;
}

// "Log file open, 12/27/26 10:11:12"
int mark(char (&out)[64], const char* what) {
    SYSTEMTIME t;
    GetLocalTime(&t);
    return std::snprintf(out, sizeof(out), "Log file %s, %02d/%02d/%02d %02d:%02d:%02d\r\n", what, t.wMonth, t.wDay, t.wYear % 100, t.wHour, t.wMinute, t.wSecond);
}

// Gives the log of an earlier start its other name. False if somebody has it open, such as a second copy of the game.
bool back_up(const fs::path& file, const std::wstring& stem) {
    WIN32_FILE_ATTRIBUTE_DATA info;
    if (!GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &info)) return GetLastError() == ERROR_FILE_NOT_FOUND;
    const SYSTEMTIME t = local(info.ftLastWriteTime);
    wchar_t date[40];
    std::swprintf(date, std::size(date), L"-backup-%04d.%02d.%02d-%02d.%02d.%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    for (int i = 1; i < 100; ++i) {
        const fs::path to = file.parent_path() / (stem + date + (i > 1 ? L"_" + std::to_wstring(i) : L"") + L".log");
        if (MoveFileExW(file.c_str(), to.c_str(), 0)) return true;
        if (const DWORD error = GetLastError(); error != ERROR_ALREADY_EXISTS && error != ERROR_FILE_EXISTS) return false;
    }
    return false;
}

void drop_old_backups(const fs::path& folder, const std::wstring& stem) {
    std::vector<std::pair<fs::file_time_type, fs::path>> found;
    std::error_code error;
    for (fs::directory_iterator it(folder, error), end; !error && it != end; it.increment(error)) {
        const std::wstring name = it->path().filename().wstring();
        std::error_code ignored;
        if (name.starts_with(stem + L"-backup-") && name.ends_with(L".log")) found.emplace_back(it->last_write_time(ignored), it->path());
    }
    std::sort(found.rbegin(), found.rend());
    for (std::size_t i = LogFile::kBackups; i < found.size(); ++i) fs::remove(found[i].second, error);
}

}  // namespace

bool LogFile::open() {
    std::lock_guard lock(mutex_);
    return file_ != INVALID_HANDLE_VALUE || begin();
}

bool LogFile::begin() {
    std::error_code error;
    fs::create_directories(folder_, error);
    // Several copies of a game can run at once. Each has a file of its own then.
    for (int i = 1; i < 10; ++i) {
        const std::wstring stem = i > 1 ? name_ + L"_" + std::to_wstring(i) : name_;
        const fs::path path = folder_ / (stem + L".log");
        if (!back_up(path, stem)) continue;
        // Others may read along, but not write or rename it.
        const HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) continue;
        drop_old_backups(folder_, stem);
        path_ = path;
        size_ = 0;
        file_ = file;
        char text[64];
        mark(text, "open");
        put(std::string("\xEF\xBB\xBF") + text);  // the mark for UTF-8, as Windows programs guess wrong without it
        return true;
    }
    path_.clear();
    return false;
}

void LogFile::put(std::string text) {
    DWORD written = 0;
    WriteFile(file_, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
    size_ += written;
}

void LogFile::line(std::uint64_t time, const char* category, LogKind kind, const std::string& text) {
    if (file_ == INVALID_HANDLE_VALUE) return;
    if (size_ >= largest_) {
        end();
        if (!begin()) return;
    }
    const SYSTEMTIME t = local({static_cast<DWORD>(time), static_cast<DWORD>(time >> 32)});
    char start[96];
    std::snprintf(start, sizeof(start), "[%04d.%02d.%02d-%02d.%02d.%02d:%03d]%s: %s", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, category,
                  kind == LogKind::Error ? "Error: " : kind == LogKind::Warning ? "Warning: " : kind == LogKind::Call ? "Verbose: " : "");
    std::string out = start;
    out.reserve(out.size() + text.size() + 2);
    for (const char c : text) {
        if (c == '\n') out += "\r\n";
        else if (c != '\r') out += c;
    }
    put(out + "\r\n");
}

void LogFile::write(const LogEntry& e) {
    // A call that ended with an exception is an error, but still one of the many calls.
    if (file_ == INVALID_HANDLE_VALUE || (e.source == LogSource::Call && !calls_)) return;
    std::string text = std::string(e.source == LogSource::Call ? 2 * static_cast<std::size_t>(std::max(e.depth, 0)) : 0, ' ') + e.text;
    if (e.kind == LogKind::Error && e.stack && e.stack->size() > 1) {
        for (const std::string& name : *e.stack) text += "\n\t" + name;
    } else if (!e.caller.empty()) {
        text += "   <- " + e.caller;
    }
    std::lock_guard lock(mutex_);
    line(e.time, e.source == LogSource::Call ? "LogCall" : e.source == LogSource::Game ? "LogGame" : "LogScript", e.kind, text);
}

void LogFile::note(LogKind kind, const std::string& text) {
    const FILETIME t = now();
    std::lock_guard lock(mutex_);
    line((static_cast<std::uint64_t>(t.dwHighDateTime) << 32) | t.dwLowDateTime, "LogLudoLens", kind, text);
}

void LogFile::end() {
    process_ends();
    path_.clear();
}

void LogFile::close() {
    std::lock_guard lock(mutex_);
    end();
}

void LogFile::process_ends() {
    const HANDLE file = file_.exchange(INVALID_HANDLE_VALUE);
    if (file == INVALID_HANDLE_VALUE) return;
    char text[64];
    DWORD written = 0;
    WriteFile(file, text, static_cast<DWORD>(mark(text, "closed")), &written, nullptr);
    CloseHandle(file);
}

fs::path LogFile::path() {
    std::lock_guard lock(mutex_);
    return path_;
}

LogFile& log_file() {
    static LogFile& file = *new LogFile(settings::beside(L"logs"), script::from_utf8(script::game_names().front()).wstring());
    return file;
}

}  // namespace lens
