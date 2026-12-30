#pragma once
#include <algorithm>
#include <cstdint>
#include <deque>
#include <iterator>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "runtime/runtime.h"

namespace lens {

// The log of the runtime can be taken only once, but the panel and an AI both read it. Any thread may use this.
class LogTap {
public:
    struct Line {
        std::uint64_t number{};  // counts up from 1, in order of arrival
        LogKind kind{};
        LogSource source{};
        std::string text;
    };
    explicit LogTap(IRuntime& rt) : rt_(rt) {}

    // For the panel: moves out what arrived since the last call.
    void take(std::vector<LogEntry>& out) {
        std::lock_guard lock(mutex_);
        pull();
        out.assign(std::make_move_iterator(waiting_.begin()), std::make_move_iterator(waiting_.end()));
        waiting_.clear();
    }
    // How many lines may wait for the panel while it is paused.
    void keep(std::size_t lines) {
        std::lock_guard lock(mutex_);
        most_waiting_ = lines;
    }
    // The newest number so far, or 0.
    std::uint64_t last() {
        std::lock_guard lock(mutex_);
        pull();
        return count_;
    }
    // The lines after that number which are still kept.
    std::vector<Line> after(std::uint64_t number) {
        std::lock_guard lock(mutex_);
        pull();
        const auto from = std::find_if(lines_.begin(), lines_.end(), [&](const Line& l) { return l.number > number; });
        return {from, lines_.end()};
    }

    // The same without copying them. The function must not use this object.
    template <class F> void each_after(std::uint64_t number, F&& f) {
        std::lock_guard lock(mutex_);
        pull();
        auto from = lines_.end();
        while (from != lines_.begin() && std::prev(from)->number > number) --from;
        for (; from != lines_.end(); ++from) f(std::as_const(*from));
    }

private:
    static constexpr std::size_t kMost = 5000;
    void pull() {
        std::vector<LogEntry> fresh;
        rt_.take_log(fresh);
        for (auto& e : fresh) {
            lines_.push_back({++count_, e.kind, e.source, e.caller.empty() ? e.text : e.text + "   <- " + e.caller});
            waiting_.push_back(std::move(e));
        }
        while (lines_.size() > kMost) lines_.pop_front();
        while (waiting_.size() > most_waiting_) waiting_.pop_front();
    }

    IRuntime& rt_;
    std::mutex mutex_;
    std::deque<LogEntry> waiting_;
    std::deque<Line> lines_;
    std::uint64_t count_ = 0;
    std::size_t most_waiting_ = kMost;
};

}  // namespace lens
