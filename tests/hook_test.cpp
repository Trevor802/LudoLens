// Checks argument and result decoding for every way the calling convention passes values.
#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <thread>

#include "hook/hub.h"

using namespace lens::hook;

struct Vec2 { float x, y; };
struct Vec3 { float x, y, z; };
struct Vec4 { float x, y, z, w; };
struct Small { short a; };

#define TARGET static __declspec(noinline)
static volatile int g_sink;
TARGET int tiny() { return 7; }  // too short to patch
TARGET int add(int a, int b) { g_sink = a; g_sink = b; g_sink = a; return a + b; }
TARGET float scale(float a, double b, int c, float d) { g_sink = c; return static_cast<float>(a * b + c + d); }
TARGET double wide(double a, long long b) { g_sink = 1; return a + static_cast<double>(b); }
TARGET Vec3 cross(void* self, Vec3 a, Vec3 b, bool flip, Vec4 c) { g_sink = flip; return {a.x + b.x, a.y + b.y + (self ? 1 : 0), a.z + b.z + c.w}; }
TARGET Vec2 pair(Vec2 v, Small s) { g_sink = s.a; return {v.y, v.x + s.a}; }
TARGET long long big(long long a, int b, long long c, int d, long long e, float f) { g_sink = b; return a + b + c + d + e + static_cast<long long>(f); }
TARGET void thrower(int n) { g_sink = n; if (n > 0) throw std::runtime_error("boom"); }
TARGET int recurse(int n) { g_sink = n; return n <= 0 ? 0 : n + recurse(n - 1); }

static int g_failures, g_enters, g_leaves;
static void check(bool ok, const char* what) { std::printf("%s %s\n", ok ? "ok  " : "FAIL", what); g_failures += !ok; }

struct Seen { unsigned char args[8][16]; unsigned char result[16]; };
struct Probe { std::size_t sizes[8]; std::size_t count, result; Seen seen{}; };
static void enter(void* user, const Frame& f) {
    if (!user) return;
    auto& p = *static_cast<Probe*>(user);
    InterlockedIncrement(reinterpret_cast<long*>(&g_enters));
    for (std::size_t i = 0; i < p.count; ++i) std::memcpy(p.seen.args[i], f.argument(i), p.sizes[i]);
    SetLastError(1234);  // must not leak into the program
}
static void leave(void* user, const Frame& f) {
    if (!user) return;
    auto& p = *static_cast<Probe*>(user);
    InterlockedIncrement(reinterpret_cast<long*>(&g_leaves));
    std::uintptr_t scratch;
    if (p.result) std::memcpy(p.seen.result, f.returned(scratch), p.result);
}
template <class T> T at(const unsigned char* p) { T v; std::memcpy(&v, p, sizeof(T)); return v; }

static std::unique_ptr<Hook> hook(void* f, Probe& p, std::initializer_list<Shape> args, bool returns = false, Shape result = {}) {
    p.count = args.size();
    p.result = returns ? result.size : 0;
    std::size_t i = 0;
    for (const Shape& s : args) p.sizes[i++] = s.size;
    std::string error;
    auto h = Hook::install(f, {args, returns, result}, &p, enter, leave, error);
    if (!h) check(false, error.c_str());
    return h;
}

static LONG CALLBACK report(EXCEPTION_POINTERS* e) {
    if (e->ExceptionRecord->ExceptionCode == 0xE06D7363) return EXCEPTION_CONTINUE_SEARCH;  // C++
    std::printf("exception %08lX at %p (module base %p)\n", e->ExceptionRecord->ExceptionCode, e->ExceptionRecord->ExceptionAddress,
                static_cast<void*>(GetModuleHandleW(nullptr)));
    return EXCEPTION_CONTINUE_SEARCH;
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    AddVectoredExceptionHandler(1, report);
    startup();
    std::printf("started\n");
    const Shape i4{4}, i8{8}, f4{4, true}, f8{8, true}, ptr{};
    {
        std::string error;
        auto h = Hook::install(&tiny, {{}, true, i4}, nullptr, enter, leave, error);
        check(!error.empty() == !h && tiny() == 7, "short function refused or hooked, never broken");
    }
    {
        Probe p; auto h = hook(&add, p, {i4, i4}, true, i4);
        SetLastError(77);
        const int r = add(3, 4);
        check(GetLastError() == 77, "last error preserved");
        check(r == 7 && at<int>(p.seen.args[1]) == 4 && at<int>(p.seen.result) == 7, "int");
        h->remove();
        const int before = g_enters;
        check(add(1, 2) == 3 && g_enters == before, "removed");
    }
    {
        Probe p; auto h = hook(&scale, p, {f4, f8, i4, f4}, true, f4);
        check(scale(1.5f, 2.0, 3, 0.25f) == 6.25f && at<float>(p.seen.args[0]) == 1.5f && at<double>(p.seen.args[1]) == 2.0 &&
              at<int>(p.seen.args[2]) == 3 && at<float>(p.seen.args[3]) == 0.25f && at<float>(p.seen.result) == 6.25f, "float");
    }
    {
        Probe p; auto h = hook(&wide, p, {f8, i8}, true, f8);
        check(wide(0.5, 1LL << 40) == 0.5 + (1LL << 40) && at<long long>(p.seen.args[1]) == 1LL << 40 && at<double>(p.seen.result) == 0.5 + (1LL << 40), "double");
    }
    {
        Probe p; auto h = hook(&cross, p, {ptr, {12}, {12}, {1}, {16}}, true, {12});
        const Vec3 r = cross(&p, {1, 2, 3}, {4, 5, 6}, true, {7, 8, 9, 10});
        const Vec3 b = at<Vec3>(p.seen.args[2]), seen = at<Vec3>(p.seen.result);
        check(r.x == 5 && r.y == 8 && r.z == 19, "struct call");
        check(at<void*>(p.seen.args[0]) == &p && b.y == 5 && at<bool>(p.seen.args[3]) && at<Vec4>(p.seen.args[4]).w == 10 && seen.z == 19, "struct decode");
    }
    {
        Probe p; auto h = hook(&pair, p, {{8}, {2}}, true, {8});
        const Vec2 r = pair({1, 2}, {3});
        check(r.x == 2 && r.y == 4 && at<Vec2>(p.seen.args[0]).y == 2 && at<short>(p.seen.args[1]) == 3 && at<Vec2>(p.seen.result).y == 4, "small struct");
    }
    {
        Probe p; auto h = hook(&big, p, {i8, i4, i8, i4, i8, f4}, true, i8);
        check(big(1LL << 33, 2, 3, 4, 5, 6) == (1LL << 33) + 20 && at<long long>(p.seen.args[4]) == 5 && at<float>(p.seen.args[5]) == 6 &&
              at<long long>(p.seen.result) == (1LL << 33) + 20, "long and stack arguments");
    }
    {
        Probe p; auto h = hook(&thrower, p, {i4});
        g_enters = g_leaves = 0;
        int caught = 0;
        for (int i = 0; i < 1000; ++i) try { thrower(1); } catch (const std::runtime_error& e) { caught += !std::strcmp(e.what(), "boom"); }
        thrower(0);
        check(caught == 1000 && g_enters == 1001 && g_leaves == 1, "exceptions pass through");
    }
    {
        Probe p; auto h = hook(&recurse, p, {i4}, true, i4);
        g_enters = g_leaves = 0;
        const int r = recurse(50);
        check(r == 1275 && g_enters >= 1 && g_enters == g_leaves, "recursion");
        g_enters = g_leaves = 0;
        std::thread t[4];
        std::atomic<int> bad{0};
        for (auto& x : t) x = std::thread([&bad] { for (int i = 0; i < 20000; ++i) bad += recurse(3) != 6; });
        for (auto& x : t) x.join();
        check(!bad && g_enters == g_leaves && g_enters >= 80000, "four threads");
    }
    {
        Probe p; bool ok = true;
        for (int i = 0; i < 100; ++i) { auto h = hook(&add, p, {i4, i4}, true, i4); ok &= add(i, 1) == i + 1; h.reset(); ok &= add(i, 2) == i + 2; }
        check(ok, "hook and unhook 100 times");
    }
    {
        struct Change : Hub::Listener {
            int entered = 0, left = 0;
            void enter(const Frame& f) override { ++entered; const float a = 10; const int c = 1; std::memcpy(f.argument(0), &a, 4); std::memcpy(f.argument(2), &c, 4); }
            void leave(const Frame& f) override { ++left; const float r = 2.5f; std::uintptr_t s; seen = *static_cast<const float*>(f.returned(s)); f.set_returned(&r); }
            float seen = 0;
        };
        struct Watch : Hub::Listener {
            float first = 0, result = 0;
            void enter(const Frame& f) override { std::memcpy(&first, f.argument(0), 4); }
            void leave(const Frame& f) override { std::uintptr_t s; std::memcpy(&result, f.returned(s), 4); }
        };
        Hub hub;
        const auto a = std::make_shared<Change>();
        const auto b = std::make_shared<Watch>();
        const Signature s{{f4, f8, i4, f4}, true, f4};
        check(hub.attach(&scale, s, a).empty() && hub.attach(&scale, s, b).empty(), "two listeners on one function");
        check(scale(1.5f, 2.0, 3, 0.25f) == 2.5f && a->seen == 21.25f && b->first == 10 && b->result == 21.25f, "arguments and result replaced");
        check(!hub.attach(&scale, {{i4}, false, {}}, b).empty(), "different signature refused");
        { const Hub::Quiet quiet; check(scale(1.5f, 2.0, 3, 0.25f) == 6.25f && a->entered == 1, "quiet"); }
        hub.detach(a.get());
        check(scale(1.5f, 2.0, 3, 0.25f) == 6.25f && a->entered == 1 && b->first == 1.5f, "one listener detached");
        struct Vector : Hub::Listener {
            void enter(const Frame& f) override { const Vec3 v{10, 20, 30}; std::memcpy(f.argument(1), &v, 12); }
            void leave(const Frame& f) override { std::uintptr_t t; Vec3 v; std::memcpy(&v, f.returned(t), 12); v.x += 100; f.set_returned(&v); }
        };
        check(hub.attach(&cross, {{ptr, {12}, {12}, {1}, {16}}, true, {12}}, std::make_shared<Vector>()).empty(), "struct function hooked");
        const Vec3 original{1, 2, 3};
        const Vec3 r = cross(nullptr, original, {4, 5, 6}, true, {7, 8, 9, 10});
        check(r.x == 114 && r.y == 25 && r.z == 46, "struct argument and result replaced");
        check(hub.stop() && scale(1.5f, 2.0, 3, 0.25f) == 6.25f && b->first == 1.5f, "hub stopped");
        check(hub.attach(&scale, s, b).empty() && scale(3, 2.0, 3, 0.25f) == 9.25f && b->first == 3 && hub.stop(), "hub used again");
    }
    {  // a variable that points to a function, and a function that runs others
        struct Count : Hub::Listener {
            int entered = 0, left = 0, last = 0;
            void enter(const Frame& f) override { ++entered; last = *static_cast<int*>(f.argument(0)); *static_cast<int*>(f.argument(0)) += 10; }
            void leave(const Frame&) override { ++left; }
        };
        static Detour detours[2];
        static int made;
        made = 0;
        using Run = int (*)(int, int);
        constexpr auto relay = []<int N>() {
            return +[](int what, int x) {
                std::uintptr_t slots[] = {reinterpret_cast<std::uintptr_t>(&x), reinterpret_cast<std::uintptr_t>(&what), 0};
                const Detour& d = detours[N];
                reinterpret_cast<void(__cdecl*)(void*, std::uintptr_t*, std::uint8_t*)>(d.enter)(d.hook, slots, nullptr);
                const int r = reinterpret_cast<Run>(*d.original)(what, x);
                reinterpret_cast<void(__cdecl*)(void*, std::uintptr_t*, void*)>(d.leave)(d.hook, slots, slots);
                return r;
            };
        };
        const MakeDetour make = [&](const Detour& d, std::string&) -> void* {
            detours[made] = d;
            return reinterpret_cast<void*>(made++ ? relay.operator()<1>() : relay.operator()<0>());
        };
        static const auto run = +[](int what, int x) { return what * 1000 + x; };
        static Run volatile variable = run;
        const Signature s{{i4, i4}, false, {}};
        Hub hub;
        Point point = const_cast<Run*>(&variable);
        point.pointer = true;
        const auto a = std::make_shared<Count>(), b = std::make_shared<Count>(), c = std::make_shared<Count>();
        check(hub.attach(point, s, a, make).empty() && variable != run && variable(1, 5) == 1015 && a->last == 5 && a->left == 1, "pointer replaced");
        hub.detach(a.get());
        check(variable == run && variable(1, 5) == 1005 && a->entered == 1, "pointer restored");
        point.key_of = [](const Frame& f) { return reinterpret_cast<const void*>(static_cast<std::intptr_t>(*static_cast<int*>(f.argument(1)))); };
        point.key = reinterpret_cast<const void*>(std::intptr_t{1});
        check(hub.attach(point, s, b, make).empty(), "one of several functions");
        point.key = reinterpret_cast<const void*>(std::intptr_t{2});
        check(hub.attach(point, s, c, make).empty() && made == 2, "another shares the hook");
        const int one = variable(1, 1), two = variable(2, 2), three = variable(3, 3);
        check(one == 1011 && two == 2012 && three == 3003 && b->entered == 1 && b->last == 1 && c->entered == 1 && c->last == 2, "each sees its own calls");
        hub.detach(b.get());
        check(variable != run && variable(1, 1) == 1001 && variable(2, 2) == 2012 && c->left == 2, "the other one stays");
        check(hub.stop() && variable == run, "all removed");
    }
    shutdown();
    std::printf(g_failures ? "%d FAILED\n" : "ALL PASSED\n", g_failures);
    return g_failures != 0;
}
