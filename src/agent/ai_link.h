#pragma once
#include <windows.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

#include "agent/ai_tools.h"

namespace lens {

// Waits for ludolens-mcp.exe at a pipe and runs the tools it asks for. Off until the user turns it on, which is
// remembered in a file next to the programs. Only programs of the same user on this computer get in.
class AiLink {
public:
    // `memory` is the file that remembers whether it is on.
    AiLink(IRuntime& rt, script::ScriptHost& host, LogTap& log, AiTools::Tree tree, std::filesystem::path memory, std::shared_ptr<GameAssets> assets = nullptr);  // `memory` is the settings file
    ~AiLink();
    AiLink(const AiLink&) = delete;

    void turn(bool on);
    bool on() const { return listener_.joinable(); }
    std::string error() const;
    std::pair<std::string, int> last_use() const;  // the tool, and how many seconds ago

    std::string mention(const ObjectPtr& object) { return tools_->mention(object); }

private:
    void start();
    void end();
    void listen(void* first);
    void serve(void* pipe);
    void complain(std::string text);
    // Waits for an operation of a pipe. False if it failed or everything is to end.
    bool finish(void* pipe, OVERLAPPED& operation, bool begun, DWORD& bytes);

    const std::shared_ptr<AiTools> tools_;
    const std::filesystem::path memory_;
    HANDLE ending_event_;
    std::atomic<bool> ending_{false};
    std::thread listener_;
    mutable std::mutex mutex_;
    std::string error_, used_;
    ULONGLONG used_at_ = 0;
};

}  // namespace lens
