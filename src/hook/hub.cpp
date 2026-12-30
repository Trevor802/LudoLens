#include "hook/hub.h"

#include <algorithm>

#include "common/language.h"

namespace lens::hook {
namespace {

thread_local int t_quiet = 0;

// Where the stack of another thread ends now, or 0 if the thread is gone.
std::uintptr_t stack_top(DWORD id) {
    const HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, id);
    if (!thread) return 0;
    CONTEXT context{};
    context.ContextFlags = CONTEXT_CONTROL;
    std::uintptr_t top = 1;  // assume alive if anything fails
    if (SuspendThread(thread) != static_cast<DWORD>(-1)) {
        if (GetThreadContext(thread, &context)) {
#ifdef _WIN64
            top = context.Rsp;
#else
            top = context.Esp;
#endif
        }
        ResumeThread(thread);
    }
    CloseHandle(thread);
    return top;
}

// Calls that ended with an exception never reach on_leave. Their frames lie below the live stack.
void drop_dead(std::vector<const std::uintptr_t*>& stack, std::uintptr_t live_from) {
    while (!stack.empty() && reinterpret_cast<std::uintptr_t>(stack.back()) <= live_from) stack.pop_back();
}

}  // namespace

Hub::Quiet::Quiet() { ++t_quiet; }
Hub::Quiet::~Quiet() { --t_quiet; }

std::string Hub::attach(const Point& point, const Signature& signature, std::shared_ptr<Listener> listener, const MakeDetour& detour) {
    std::lock_guard lock(mutex_);
    for (const auto& site : sites_) {
        if (site->target != point.target) continue;
        // The compiler merges equal functions, even when their declarations differ.
        if (site->signature != signature)
            return tr("A different method with the same machine code is already hooked", "机器码相同的另一个方法已被挂钩");
        auto list = std::make_shared<std::map<const void*, Listeners>>(*site->listeners.load());
        (*list)[point.key].push_back(std::move(listener));
        site->listeners = std::move(list);
        return {};
    }
    if (!started_) startup();
    started_ = true;
    auto site = std::make_unique<Site>();
    site->hub = this;
    site->target = point.target;
    site->key_of = point.key_of;
    site->signature = signature;
    site->listeners = std::make_shared<const std::map<const void*, Listeners>>(std::map<const void*, Listeners>{{point.key, {std::move(listener)}}});
    std::string error;
    site->hook = Hook::install(point.target, signature, site.get(), on_enter, on_leave, error, detour, point.pointer);
    if (!site->hook) return error;
    sites_.push_back(std::move(site));
    return {};
}

void Hub::retire(std::size_t index) {
    sites_[index]->hook->remove();
    retired_.push_back(std::move(sites_[index]));
    sites_.erase(sites_.begin() + static_cast<std::ptrdiff_t>(index));
}

void Hub::detach(const Listener* listener) {
    std::lock_guard lock(mutex_);
    for (std::size_t i = sites_.size(); i-- > 0;) {
        const auto is_it = [&](const auto& l) { return l.get() == listener; };
        const auto now = sites_[i]->listeners.load();
        if (std::none_of(now->begin(), now->end(), [&](const auto& entry) { return std::any_of(entry.second.begin(), entry.second.end(), is_it); })) continue;
        auto list = std::make_shared<std::map<const void*, Listeners>>(*now);
        for (auto& [key, some] : *list) std::erase_if(some, is_it);
        std::erase_if(*list, [](const auto& entry) { return entry.second.empty(); });
        const bool last = list->empty();
        sites_[i]->listeners = std::move(list);
        if (last) retire(i);
    }
}

template <class F> void Hub::Site::each(const Frame& frame, F&& visit) const {
    const auto all = listeners.load();
    if (const auto some = all->find(key_of ? key_of(frame) : nullptr); some != all->end()) visit(some->second);
}

void Hub::on_enter(void* user, const Frame& frame) {
    Site& site = *static_cast<Site*>(user);
    {
        std::lock_guard lock(site.hub->active_mutex_);
        auto& stack = site.hub->active_[GetCurrentThreadId()];
        drop_dead(stack, reinterpret_cast<std::uintptr_t>(frame.slots));
        stack.push_back(frame.slots);
    }
    if (t_quiet) return;
    site.each(frame, [&](const Listeners& some) {
        for (const auto& l : some) l->enter(frame);
    });
}

void Hub::on_leave(void* user, const Frame& frame) {
    Site& site = *static_cast<Site*>(user);
    if (!t_quiet)
        site.each(frame, [&](const Listeners& some) {
            for (auto l = some.rbegin(); l != some.rend(); ++l) (*l)->leave(frame);
        });
    std::lock_guard lock(site.hub->active_mutex_);
    drop_dead(site.hub->active_[GetCurrentThreadId()], reinterpret_cast<std::uintptr_t>(frame.slots));
}

bool Hub::stop() {
    {
        std::lock_guard lock(mutex_);
        while (!sites_.empty()) {
            sites_.back()->listeners = std::make_shared<const std::map<const void*, Listeners>>();
            retire(sites_.size() - 1);
        }
        if (!started_) return true;
    }
    Sleep(20);  // a thread may have entered a stub without having reached on_enter yet
    bool busy = false;
    {
        std::lock_guard lock(active_mutex_);
        for (auto& [thread, stack] : active_) {
            if (stack.empty()) continue;
            const std::uintptr_t here = reinterpret_cast<std::uintptr_t>(&busy);
            const std::uintptr_t top = thread == GetCurrentThreadId() ? here : stack_top(thread);
            if (top) drop_dead(stack, top);
            else stack.clear();
            busy |= !stack.empty();
        }
    }
    if (busy) return false;
    std::lock_guard lock(mutex_);
    shutdown();
    started_ = false;
    return true;
}

}  // namespace lens::hook
