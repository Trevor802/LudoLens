#pragma once
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>

#include "runtime/runtime.h"

namespace lens {

// The log on disk, in the manner of Unreal: <game>.log is the current one, and what an earlier start left is kept as
// <game>-backup-<date>.log. Every line goes to Windows at once, so that it is still there if the game crashes right after.
// Any thread may use this.
class LogFile {
public:
    static constexpr std::uint64_t kLargest = 20 * 1024 * 1024;
    static constexpr std::size_t kBackups = 10;

    LogFile(std::filesystem::path folder, std::wstring name, std::uint64_t largest = kLargest) : folder_(std::move(folder)), name_(std::move(name)), largest_(largest) {}
    LogFile(const LogFile&) = delete;
    LogFile& operator=(const LogFile&) = delete;
    ~LogFile() { close(); }

    // Nothing is written before this. False if there can be no file.
    bool open();
    void write(const LogEntry& entry);
    // A message of LudoLens itself.
    void note(LogKind kind, const std::string& text);
    void close();
    // The same while the process ends. Other threads are gone by then and may have left the mutex locked.
    void process_ends();

    // Whether monitored calls are written as well.
    bool calls() const { return calls_; }
    void set_calls(bool on) { calls_ = on; }
    std::filesystem::path path();  // empty if there is no file
    const std::filesystem::path& folder() const { return folder_; }

private:
    // These need mutex_.
    bool begin();
    void put(std::string text);
    void line(std::uint64_t time, const char* category, LogKind kind, const std::string& text);
    void end();

    const std::filesystem::path folder_;
    const std::wstring name_;
    const std::uint64_t largest_;
    std::mutex mutex_;
    std::filesystem::path path_;
    std::atomic<HANDLE> file_{INVALID_HANDLE_VALUE};
    std::uint64_t size_ = 0;
    std::atomic<bool> calls_{false};
};

// The one of this game. It is never destroyed, as the game may still be inside a hook when it ends.
LogFile& log_file();

}  // namespace lens
