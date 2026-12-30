#include <windows.h>

#include <share.h>

#include <algorithm>
#include <cstdio>
#include <memory>
#include <string>

#include "agent/borderless.h"
#include "agent/early.h"
#include "agent/log_file.h"
#include "agent/main_thread.h"
#include "agent/selftest.h"
#include "agent/sounds.h"
#include "agent/ui.h"
#include "agent/watch_memory.h"
#include "common/alive.h"
#include "common/language.h"
#include "common/settings.h"
#include "runtime/runtime.h"
#include "script/folders.h"
#include "script/host.h"

namespace {

std::wstring beside(HMODULE self, const wchar_t* name) {
    wchar_t path[MAX_PATH];
    const DWORD n = GetModuleFileNameW(self, path, MAX_PATH);
    std::wstring p(path, n);
    return p.substr(0, p.find_last_of(L'\\') + 1) + name;
}

// The injector leaves its option next to the DLL: "--selftest", a script's file name or a class name.
std::string take_option(HMODULE self) {
    const std::wstring path = beside(self, L"ludolens-start.txt");
    std::string option;
    if (FILE* f = nullptr; _wfopen_s(&f, path.c_str(), L"r") == 0 && f) {
        char line[512] = {};
        if (std::fgets(line, sizeof(line), f)) option = line;
        std::fclose(f);
        DeleteFileW(path.c_str());
    }
    if (option.starts_with("\xEF\xBB\xBF")) option.erase(0, 3);
    while (!option.empty() && (option.back() == '\n' || option.back() == '\r')) option.pop_back();
    return option;
}

void show_error(const std::string& text) {
    lens::log_file().note(lens::LogKind::Error, text);
    std::wstring wide(MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, wide.data(), static_cast<int>(wide.size()));
    MessageBoxW(nullptr, wide.c_str(), L"LudoLens", MB_OK | MB_ICONWARNING);
}

// Has the game draw a frame around one object after the other.
void test_frame(const std::shared_ptr<lens::IRuntime>& rt, const std::shared_ptr<lens::Scene>& scene, FILE* f) {
    std::vector<lens::ObjectPtr> objects;
    lens::Async<std::vector<lens::ObjectPtr>> listed;
    listed.start([scene] { return lens::scene_objects(*scene); });
    while (!listed.take(objects)) Sleep(5);
    size_t kinds[5] = {}, turned = 0, dashed = 0, gone = 0, hiders = 0, failed = 0, tried = 0;
    double slowest = 0;
    const size_t step = std::max<size_t>(1, objects.size() / 60);
    for (size_t i = 0; i < objects.size(); i += step, ++tried) {
        lens::main_thread::post([scene, o = objects[i]] { scene->frame(o); });
        Sleep(60);
        const lens::FrameState s = scene->frame_state();
        if (s.kind == lens::FrameState::None && s.error.empty()) {  // the game may have destroyed it meanwhile, by loading a scene
            lens::Async<bool> job;
            job.start([rt, o = objects[i]] {
                const lens::ClassInfo unity = rt->find_class("UnityEngine.Object");
                for (const auto& m : rt->methods(unity))
                    if (m.name == "get_name") return !rt->call(o, m, {}).error.empty();
                return false;
            });
            bool dead = false;
            while (!job.take(dead)) Sleep(5);
            if (dead) {
                ++gone;
                continue;
            }
        }
        ++kinds[s.kind];
        dashed += s.dashed;
        hiders = std::max(hiders, s.hiders);
        turned += s.turned && (s.kind == lens::FrameState::Renderers || s.kind == lens::FrameState::Colliders);
        if (tried) slowest = std::max(slowest, s.milliseconds);
        if (!s.error.empty() && ++failed <= 5) std::fprintf(f, "  frame: %s\n", s.error.c_str());
    }
    std::fprintf(f, "%s frame: %zu objects; none %zu, renderers %zu, colliders %zu, ui %zu, position %zu; turning %zu, dashed %zu, at most %zu hiding; destroyed meanwhile %zu; failed %zu, slowest %.2f ms\n",
                 tried && !failed && !kinds[0] ? "ok" : "WRONG", tried, kinds[0], kinds[1], kinds[2], kinds[3], kinds[4], turned, dashed, hiders, gone, failed, slowest);
    lens::main_thread::post([scene] { scene->close(); });
}

// Returns whether the DLL can be unloaded safely.
bool run(HMODULE self) {
    lens::language::load();
    std::string option = take_option(self), error;
    const struct Closing {
        ~Closing() { lens::log_file().close(); }
    } closing;
    if (!option.starts_with("--selftest") && lens::log_file().open()) {  // that has a file of its own, and floods the log
        const lens::Json shared = lens::settings::read(lens::settings::shared());
        const lens::Json* log = shared.find("log");
        const lens::Json* calls = log ? log->find("calls") : nullptr;
        lens::log_file().set_calls(calls && calls->truth);
        wchar_t game[MAX_PATH];
        const std::wstring path(game, GetModuleFileNameW(nullptr, game, MAX_PATH));
        lens::log_file().note(lens::LogKind::Info, "Game: " + lens::script::utf8(std::filesystem::path(path).filename()) + ", process " + std::to_string(GetCurrentProcessId()) + (sizeof(void*) == 8 ? ", 64-bit" : ", 32-bit") +
                                                       (option.empty() ? "" : ", started with " + option));
    }
    std::unique_ptr<lens::EarlyStart> early;
    if (option == "--starting") {
        option.clear();
        early = std::make_unique<lens::EarlyStart>();
        if (!early->wait(error)) {
            early.reset();
            show_error(error);
            return lens::EarlyStart::finished() && lens::main_thread::abandon();
        }
    }
    std::shared_ptr<lens::IRuntime> rt = lens::create_runtime(error);
    if (early && !rt) {  // an Unreal game may show its window before it has all of its classes
        early->let_go();
        for (int i = 0; i < 60 && !rt; ++i) {
            Sleep(500);
            rt = lens::create_runtime(error);
        }
    }
    if (!rt || (!early && !lens::main_thread::install(error))) {
        early.reset();
        show_error(error);
        return lens::EarlyStart::finished() && lens::main_thread::abandon();
    }
    rt->set_log_sink([](const lens::LogEntry& e) { lens::log_file().write(e); });
    const std::filesystem::path memory = lens::settings::of_game(lens::script::game_names().front());
    auto scripts = std::make_unique<lens::script::ScriptHost>(*rt, beside(self, L"scripts"), lens::script::recycle, memory);
    const auto watches = std::make_shared<lens::WatchMemory>(*rt, memory);
    if (!option.starts_with("--selftest")) scripts->start_remembered();
    if (early) {
        for (int i = 0; i < 1000 && !scripts->settled(); ++i) Sleep(10);
    }
    if (!option.starts_with("--selftest")) {
        lens::Async<bool> restored;
        restored.start([rt, watches] {
            watches->restore();
            return true;
        });
        bool done = false;
        for (int i = 0; early && i < 1000 && !restored.take(done); ++i) Sleep(10);  // while the game still stands
    }
    if (early) {
        early.reset();
        lens::main_thread::post([host = scripts.get()] { host->retry_failed(); });  // runs when the first scene is there
    }
    if (lens::script::ScriptHost::is_script(option)) scripts->start(option);
    if (option == "--selftest-assets") {
        FILE* f = nullptr;
        if ((f = _wfsopen(beside(self, L"ludolens-selftest.log").c_str(), L"w", _SH_DENYWR)) != nullptr) {
            std::setvbuf(f, nullptr, _IONBF, 0);
            lens::Async<bool> looked;
            looked.start([rt, f] {
                lens::survey_assets(*rt, f);
                std::fprintf(f, "DONE\n");
                return true;
            });
            for (bool done = false; !looked.take(done);) Sleep(10);
            std::fclose(f);
        }
    } else if (option == "--selftest" && !rt->features().frame) {
        // Others may read along
        FILE* f = nullptr;
        if ((f = _wfsopen(beside(self, L"ludolens-selftest.log").c_str(), L"w", _SH_DENYWR)) != nullptr) {
            lens::Async<bool> looked;
            std::setvbuf(f, nullptr, _IONBF, 0);  // keep partial output if a check faults
            looked.start([rt, f, scene = std::make_shared<lens::Scene>(*rt)] {
                lens::run_survey(*rt, f);
                lens::survey_actors(*scene, *rt, f);
                lens::survey_assets(*rt, f);
                return true;
            });
            for (bool done = false; !looked.take(done);) Sleep(10);
            for (const auto step : {lens::begin_call_survey, lens::end_call_survey}) {
                lens::Async<bool> monitored;
                monitored.start([rt, f, step] {
                    step(*rt, f);
                    return true;
                });
                for (bool done = false; !monitored.take(done);) Sleep(10);
                if (step == lens::begin_call_survey) Sleep(5000);
            }
            lens::Async<bool> framed;  // last, because the game must be in front by then: others have no picture
            framed.start([rt, f] {
                lens::Scene scene(*rt);
                lens::survey_frames(scene, *rt, f);
                std::fprintf(f, "DONE\n");
                return true;
            });
            for (bool done = false; !framed.take(done);) Sleep(10);
            std::fclose(f);
        }
    } else if (option == "--selftest") {
        FILE* f = nullptr;
        if ((f = _wfsopen(beside(self, L"ludolens-selftest.log").c_str(), L"w", _SH_DENYWR)) != nullptr) {
            std::setvbuf(f, nullptr, _IONBF, 0);  // keep partial output if a check faults
            lens::Async<bool> tested;
            auto scene = std::make_shared<lens::Scene>(*rt);
            tested.start([rt, scene, f] {
                lens::run_selftest(*rt, *scene, f);
                lens::survey_assets(*rt, f);
                return true;
            });
            for (bool done = false; !tested.take(done);) Sleep(10);
            test_frame(rt, scene, f);
            scripts->start("selftest.lua");  // a copy from tests/, if there is one
            Sleep(4000);
            scripts->stop("selftest.lua");
            Sleep(500);
            lens::main_thread::post([rt, f] {
                lens::print_script_log(*rt, f);
                lens::begin_live_test(*rt, f);
            });
            Sleep(4000);
            lens::main_thread::post([rt, f] {
                lens::end_live_test(*rt, f);
                std::fclose(f);
            });
        }
    } else if (!lens::run_ui(*rt, *scripts, watches, option, error)) {
        show_error(error);
    }
    watches->end_trial(true);
    // Scripts go first: they need the main thread, and they hold hooks.
    const bool clean = scripts->shutdown();
    if (!clean) scripts.release();  // deliberately kept: the game may still be inside a script
    lens::sounds::shutdown();
    const bool started = lens::EarlyStart::finished();
    // Monitored calls return through our code, so wait until the last one has.
    bool stopped = false;
    for (int i = 0; i < 10 && !stopped; ++i) {
        lens::Async<bool> job;
        job.start([rt] { return rt->stop_watching(); });
        for (int t = 0; t < 200 && !job.take(stopped); ++t) Sleep(10);
        if (!stopped) Sleep(100);
    }
    stopped &= clean && started && lens::Borderless::removed();
    if (!stopped) new std::shared_ptr<lens::IRuntime>(rt);  // deliberately kept: the DLL stays loaded
    // The last job owns the runtime, so a stuck game can still finish queued work later.
    return lens::main_thread::uninstall([rt = std::move(rt)] { rt->collect(); }) && stopped;
}

DWORD WINAPI agent_main(void* param) {
    const auto self = static_cast<HMODULE>(param);
    const HANDLE alive = CreateMutexW(nullptr, FALSE, lens::alive::name(GetCurrentProcessId()).c_str());
    const bool unload = run(self);
    if (alive) CloseHandle(alive);
    if (unload) FreeLibraryAndExitThread(self, 0);
    return 0;
}

}  // namespace

BOOL APIENTRY DllMain(HMODULE self, DWORD reason, void* process_ends) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(self);
        // Never do real work under the loader lock.
        if (HANDLE t = CreateThread(nullptr, 0, agent_main, self, 0, nullptr)) CloseHandle(t);
        else return FALSE;
    } else if (reason == DLL_PROCESS_DETACH && process_ends) {
        lens::log_file().process_ends();  // some Unity games end themselves in a way that does not come by here
    }
    return TRUE;
}
