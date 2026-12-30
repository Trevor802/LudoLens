#include "runtime/monitor.h"

#include <algorithm>

#include "common/language.h"

namespace lens {
namespace {

constexpr size_t kMaxEntries = 5000;
constexpr int kMaxPerSecond = 100;  // detailed records per method; calls beyond that are only counted
constexpr int kMaxUndecided = 5000;  // the same for calls that are prepared in case their result meets the condition

std::int64_t ticks() {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}

double milliseconds(std::int64_t from) {
    static const double frequency = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return static_cast<double>(f.QuadPart); }();
    return static_cast<double>(ticks() - from) * 1000.0 / frequency;
}

struct DecodeCall {
    const Monitor::Decode& decode;
    const hook::Frame& frame;
    LogEntry& entry;
};

void decode_cpp(DecodeCall* c) {
    try {
        c->decode(c->frame, c->entry);
    } catch (...) {  // managed exceptions raised while reading values
        c->entry.text += " <?>";
    }
}

// The game may pass anything; a bad pointer must not take it down.
bool decode_guarded(DecodeCall* c) {
    __try {
        decode_cpp(c);
        return true;
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return false;
    }
}

void decode(const Monitor::Decode& how, const hook::Frame& frame, LogEntry& entry) {
    if (!how) return;
    DecodeCall call{how, frame, entry};
    if (!decode_guarded(&call)) entry.text += " <unreadable>";
}

struct TestCall {
    const Condition& condition;
    const hook::Frame& frame;
    Condition::Values& values;
    bool returned;
    std::optional<bool> met;
};

bool test_guarded(TestCall* t) {
    __try {
        [t] { t->met = t->returned ? t->condition.leave(t->frame, t->values) : t->condition.enter(t->frame, t->values); }();
        return true;
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return false;
    }
}

// Values that cannot be read do not meet a condition.
std::optional<bool> test(const Condition& condition, const hook::Frame& frame, Condition::Values& values, bool returned) {
    TestCall t{condition, frame, values, returned, false};
    return test_guarded(&t) ? t.met : false;
}

}  // namespace

bool Monitor::Quota::take(int most) {
    const std::uint64_t now = GetTickCount64() / 1000;
    if (second.exchange(now) != now) used = 0;
    return used.fetch_add(1) < most;
}

bool Monitor::Watch::admit(const hook::Frame& frame) {
    if ((target.hidden && target.hidden(frame) ? hidden : shown).take(kMaxPerSecond)) return true;
    ++skipped;
    return false;
}

std::string Monitor::add(Target target) {
    std::lock_guard lock(mutex_);
    for (const auto& w : watches_)
        if (w->target.key == target.key) return {};
    // Both would log every call of either one.
    for (const auto& w : watches_)
        if (w->target.address == target.address && !w->target.internal && !target.internal) return tr("Another method with the same machine code is already monitored", "机器码相同的另一个方法已在监听中");
    auto watch = std::make_shared<Watch>();
    watch->owner = this;
    watch->target = std::move(target);
    const std::string error = hub_.attach(watch->target.address, watch->target.signature, watch, watch->target.detour);
    if (!error.empty()) return error;
    watches_.push_back(std::move(watch));
    return {};
}

void Monitor::remove(Handle key) {
    std::lock_guard lock(mutex_);
    const auto it = std::find_if(watches_.begin(), watches_.end(), [key](const auto& w) { return w->target.key == key; });
    if (it == watches_.end()) return;
    hub_.detach(it->get());
    retired_.push_back(std::move(*it));  // calls in progress still refer to it
    watches_.erase(it);
}

void Monitor::set_condition(Handle key, std::shared_ptr<const Condition> condition) {
    std::lock_guard lock(mutex_);
    for (auto& w : watches_)
        if (w->target.key == key) {
            w->condition = std::move(condition);
            w->unmatched = 0;
            return;
        }
}

std::vector<WatchInfo> Monitor::list() {
    std::lock_guard lock(mutex_);
    std::vector<WatchInfo> out;
    for (const auto& w : watches_)
        if (!w->target.internal) {
            const auto condition = w->condition.load();
            out.push_back({w->target.key, w->target.label, w->calls, w->skipped, w->unmatched, condition ? condition->text() : "", w->target.names, w->target.shared});
        }
    return out;
}

void Monitor::take(std::vector<LogEntry>& out) {
    std::lock_guard lock(mutex_);
    out.insert(out.end(), std::make_move_iterator(log_.begin()), std::make_move_iterator(log_.end()));
    log_.clear();
}

void Monitor::set_sink(std::function<void(const LogEntry&)> sink) {
    std::lock_guard lock(mutex_);
    sink_ = std::move(sink);
}

void Monitor::push(LogEntry entry) {
    if (sink_) sink_(entry);
    log_.push_back(std::move(entry));
    if (log_.size() > kMaxEntries) log_.pop_front();
}

// Calls that ended with an exception never reach on_leave. Their frames lie below the live stack.
void Monitor::drop_dead(std::vector<Active>& stack, std::uintptr_t live_from) {
    while (!stack.empty() && reinterpret_cast<std::uintptr_t>(stack.back().slots) <= live_from) {
        if (stack.back().undecided) {
            ++stack.back().watch->unmatched;
        } else if (auto& entry = stack.back().entry) {
            entry->text += tr("  did not return (exception)", "  没有正常返回（异常）");
            entry->kind = LogKind::Error;
            push(std::move(*entry));
        }
        stack.pop_back();
    }
}

// Not a call in progress: the user may monitor the same function, and then both are told about the same frame.
void Monitor::Watch::enter_internal(const hook::Frame& frame) {
    if (target.hidden && target.hidden(frame)) return;
    LogEntry entry;
    entry.source = LogSource::Game;
    entry.thread = GetCurrentThreadId();
    FILETIME now;
    GetSystemTimePreciseAsFileTime(&now);
    entry.time = (static_cast<std::uint64_t>(now.dwHighDateTime) << 32) | now.dwLowDateTime;
    {
        std::lock_guard lock(owner->mutex_);
        auto& stack = owner->active_[entry.thread];
        owner->drop_dead(stack, reinterpret_cast<std::uintptr_t>(frame.slots) - 1);
        entry.id = owner->next_id_++;
        entry.depth = static_cast<int>(stack.size());
    }
    entry.text = target.label;
    decode(target.enter, frame, entry);  // without the lock: it may allocate managed memory or run managed code
    std::lock_guard lock(owner->mutex_);
    owner->push(std::move(entry));
}

void Monitor::Watch::enter(const hook::Frame& frame) {
    const hook::Hub::Quiet guard;  // decoding may run managed code that is itself hooked
    if (target.internal) return enter_internal(frame);
    Watch& watch = *this;
    Monitor& self = *owner;
    ++watch.calls;
    const DWORD thread = GetCurrentThreadId();
    std::unique_ptr<Undecided> pending;
    bool wanted = true;
    if (auto rule = watch.condition.load()) {
        Condition::Values values;
        const auto met = test(*rule, frame, values, false);
        if (met == false) ++watch.unmatched, wanted = false;
        else if (!met) pending = std::make_unique<Undecided>(std::move(rule), std::move(values));
    }
    if (pending && !watch.undecided.take(kMaxUndecided)) ++watch.skipped, wanted = false, pending.reset();
    // Undecided calls only count against the limit once they are known to be wanted.
    auto entry = wanted && (pending || watch.admit(frame)) ? std::make_unique<LogEntry>() : nullptr;
    {
        std::lock_guard lock(self.mutex_);
        auto& stack = self.active_[thread];
        self.drop_dead(stack, reinterpret_cast<std::uintptr_t>(frame.slots));
        if (entry) {
            entry->id = self.next_id_++;
            entry->source = LogSource::Call;
            entry->depth = static_cast<int>(stack.size());
        }
        stack.push_back({frame.slots, &watch, 0, nullptr, std::move(pending)});
    }
    if (entry) {  // decoded without the lock: it may allocate managed memory or run managed code
        entry->thread = thread;
        FILETIME now;
        GetSystemTimePreciseAsFileTime(&now);
        entry->time = (static_cast<std::uint64_t>(now.dwHighDateTime) << 32) | now.dwLowDateTime;
        entry->text = watch.target.label;
        decode(watch.target.enter, frame, *entry);
    }
    std::lock_guard lock(self.mutex_);
    auto& call = self.active_[thread].back();
    call.entry = std::move(entry);
    call.start = ticks();
}

void Monitor::Watch::leave(const hook::Frame& frame) {
    if (target.internal) return;
    const hook::Hub::Quiet guard;
    Monitor& self = *owner;
    Active call;
    {
        std::lock_guard lock(self.mutex_);
        auto& stack = self.active_[GetCurrentThreadId()];
        self.drop_dead(stack, reinterpret_cast<std::uintptr_t>(frame.slots) - 1);
        if (stack.empty() || stack.back().slots != frame.slots) return;
        call = std::move(stack.back());
        stack.pop_back();
    }
    if (!call.entry) return;
    if (call.undecided) {
        if (!test(*call.undecided->condition, frame, call.undecided->values, true).value_or(false)) {
            ++call.watch->unmatched;
            return;
        }
        if (!call.watch->admit(frame)) return;
    }
    call.entry->milliseconds = milliseconds(call.start);
    decode(call.watch->target.leave, frame, *call.entry);
    std::lock_guard lock(self.mutex_);
    self.push(std::move(*call.entry));
}

void Monitor::write(LogEntry entry) {
    FILETIME now;
    GetSystemTimePreciseAsFileTime(&now);
    entry.time = (static_cast<std::uint64_t>(now.dwHighDateTime) << 32) | now.dwLowDateTime;
    entry.thread = GetCurrentThreadId();
    std::lock_guard lock(mutex_);
    entry.id = next_id_++;
    push(std::move(entry));
}

void Monitor::stop() {
    std::lock_guard lock(mutex_);
    for (auto& w : watches_) {
        hub_.detach(w.get());
        retired_.push_back(std::move(w));
    }
    watches_.clear();
    log_.clear();
}

}  // namespace lens
