// LudoLens.exe: start a game together with the debugger, or pick one that is running and inject it there.
#include <d3d11.h>
#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cwchar>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "common/inject_result.h"
#include "common/language.h"
#include "common/language_ui.h"
#include "common/version.h"
#include "imgui.h"
#include "backends/imgui_impl_dx11.h"
#include "backends/imgui_impl_win32.h"
#include "launcher/games.h"
#include "launcher/icons.h"
#include "launcher/processes.h"
#include "launcher/start.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace {

using Microsoft::WRL::ComPtr;
using namespace launcher;
using lens::tr;
namespace language = lens::language;

const ImVec4 kDim(0.60f, 0.60f, 0.60f, 1), kGood(0.45f, 0.85f, 0.50f, 1), kWarn(1.00f, 0.78f, 0.35f, 1), kBad(1.00f, 0.45f, 0.40f, 1);

std::wstring own_path() {
    wchar_t path[MAX_PATH];
    return std::wstring(path, GetModuleFileNameW(nullptr, path, MAX_PATH));
}

// Runs the injector of the right architecture without a console window.
int run_injector(DWORD pid, bool x86, bool starting) {
    std::wstring exe = own_path();
    exe.resize(exe.find_last_of(L'\\') + 1);
    exe += x86 ? L"ludolens-inject-x86.exe" : L"ludolens-inject-x64.exe";
    if (GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES) return kAgentMissing;
    std::wstring command = L"\"" + exe + L"\" " + std::to_wstring(pid) + (starting ? L" --starting" : L"");
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return kFailed;
    DWORD code = kTimedOut;
    if (WaitForSingleObject(pi.hProcess, 15000) == WAIT_OBJECT_0) GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return static_cast<int>(code);
}

const char* describe(int result) {
    switch (result) {
        case kInjected: return tr("Injected. The panel is inside the game window", "注入成功，面板在游戏画面里");
        case kProcessNotFound: return tr("The process has exited", "进程已经退出");
        case kAccessDenied: return tr("Access denied: the game may be running as administrator", "权限不足：游戏可能是以管理员身份运行的");
        case kWrongArchitecture: return tr("The injector does not match the game's architecture", "注入器位数和游戏不一致");
        case kAgentMissing: return tr("Files are missing: keep LudoLens.exe together with the files next to it, or rebuild", "缺少文件：请把 LudoLens.exe 和它旁边的文件放在一起，或重新编译");
        case kAgentRejected: return tr("The game refused to load LudoLens", "游戏拒绝加载 LudoLens");
        case kAlreadyInjected: return tr("Already injected", "已经注入过了");
        case kStillLoaded:
            return tr("The previous panel has not finished unloading. Try again in a moment, or restart the game", "上一个面板还没卸载完，请稍后再试，或重启游戏");
        case kTimedOut: return tr("Timed out: the game may be frozen", "等待超时：游戏可能卡住了");
        default: return tr("Injection failed", "注入失败");
    }
}

const char* type_name(Engine engine) {
    switch (engine) {
        case Engine::Il2Cpp: return "Unity IL2CPP";
        case Engine::Mono: return "Unity Mono";
        case Engine::Unreal: return "Unreal";
        default: return tr("Other", "其他");
    }
}

// A line of the list: an installed game, a running program, or both.
struct Row {
    const Game* game = nullptr;
    const Process* process = nullptr;

    Engine engine() const { return process ? process->engine : game->engine; }
    bool x86() const { return process ? process->x86 : game->x86; }
    bool anti_cheat() const { return (game && game->anti_cheat) || (process && process->anti_cheat); }
    bool injected() const { return process && process->injected; }
    const std::filesystem::path& path() const { return process ? process->path : game->exe; }
    const std::string& name() const { return game ? game->name : process->title; }
};

// Why nothing can be done with it, or null.
const char* obstacle(const Row& row) {
    if (row.engine() == Engine::Other) return tr("Not a Unity or Unreal game", "不是 Unity 或虚幻引擎游戏");
    return nullptr;
}

class Launcher {
public:
    Launcher(DWORD preselect, ID3D11Device* device) : selected_pid_(preselect), icons_(device) { look_for_games(); }

    // Returns false to quit.
    bool draw() {
        const auto now = std::chrono::steady_clock::now();
        if (now >= next_scan_) {
            processes_ = list_processes();
            next_scan_ = now + std::chrono::seconds(1);
        }
        if (search_.valid() && search_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) games_ = search_.get();
        finish_injection();
        follow_start();

        const ImGuiViewport* view = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(view->WorkPos);
        ImGui::SetNextWindowSize(view->WorkSize);
        ImGui::Begin("launcher", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(tr("Choose a game", "选择游戏"));
        ImGui::SameLine();
        if (ImGui::Button(tr("Add game…", "添加游戏…"))) ask_for_game();
        ImGui::SetItemTooltip("%s", tr("For games that are not from Steam, Epic or GOG: choose the program", "不是从 Steam、Epic 或 GOG 安装的游戏：选择它的程序"));
        ImGui::SameLine();
        ImGui::BeginDisabled(search_.valid());
        if (ImGui::Button(tr("Refresh", "刷新"))) look_for_games();
        ImGui::EndDisabled();
        const float box = ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x + ImGui::CalcTextSize(tr("Show other programs", "显示其他程序")).x;
        const float languages = ImGui::GetFontSize() * 10;
        ImGui::SameLine(ImGui::GetContentRegionMax().x - box - ImGui::GetStyle().ItemSpacing.x - languages);
        ImGui::Checkbox(tr("Show other programs", "显示其他程序"), &show_all_);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(languages);
        if (language::combo("##language")) message_.clear();  // it is in the previous language
        ImGui::SetItemTooltip("%s\nLudoLens " LUDOLENS_VERSION, tr("Language", "语言"));

        const float footer = ImGui::GetTextLineHeightWithSpacing() + ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y;
        const std::optional<Row> current = draw_table(rows(), -footer);
        draw_footer(current);
        draw_question(current);
        ImGui::End();
        if (!removed_.empty()) {  // not while the rows still point to it
            remove_game(removed_);
            removed_.clear();
            look_for_games();
        }
        return !quit_;
    }

private:
    // What runs comes first, then the other games, then the other programs.
    std::vector<Row> rows() const {
        std::vector<Row> out;
        std::vector<bool> runs(games_.size());
        for (const Process& p : processes_) {
            if (p.engine == Engine::Other) continue;
            Row row{nullptr, &p};
            for (std::size_t i = 0; i < games_.size(); ++i)
                if (same_file(games_[i].exe, p.path)) row.game = &games_[i], runs[i] = true;
            out.push_back(row);
        }
        for (std::size_t i = 0; i < games_.size(); ++i)
            if (!runs[i]) out.push_back({&games_[i], nullptr});
        for (const Process& p : processes_)
            if (p.engine == Engine::Other && show_all_) out.push_back({nullptr, &p});
        return out;
    }

    bool is_selected(const Row& row) const {
        if (row.process && row.process->pid == selected_pid_) return true;
        return !selected_path_.empty() && same_file(row.path(), selected_path_) && (!row.process || !selected_pid_);
    }
    void select(const Row& row) {
        selected_pid_ = row.process ? row.process->pid : 0;
        selected_path_ = row.path();
    }

    std::optional<Row> draw_table(const std::vector<Row>& rows, float height) {
        std::optional<Row> current;
        constexpr ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuter | ImGuiTableFlags_BordersInnerV |
                                          ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable;
        if (!ImGui::BeginTable("games", 5, flags, ImVec2(0, height))) return current;
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn(tr("Game", "游戏"), ImGuiTableColumnFlags_WidthStretch, 3.6f);
        ImGui::TableSetupColumn(tr("Program", "程序"), ImGuiTableColumnFlags_WidthStretch, 3);
        ImGui::TableSetupColumn(tr("From", "来源"), ImGuiTableColumnFlags_WidthStretch, 1);
        ImGui::TableSetupColumn(tr("Type", "类型"), ImGuiTableColumnFlags_WidthStretch, 2.4f);
        ImGui::TableSetupColumn(tr("Status", "状态"), ImGuiTableColumnFlags_WidthStretch, 1.5f);
        ImGui::TableHeadersRow();
        // The process of the selected game has ended: the game itself stays selected.
        if (selected_pid_ && !selected_path_.empty() && std::none_of(rows.begin(), rows.end(), [&](const Row& r) { return r.process && r.process->pid == selected_pid_; })) selected_pid_ = 0;
        // The text of a row is in the middle of its height, next to the icon.
        const float text = ImGui::GetTextLineHeight(), side = std::floor(text * 1.4f);
        const auto next_cell = [&] {
            ImGui::TableNextColumn();
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (side - text) / 2);
        };
        icons_.new_frame();
        int index = 0;
        for (const Row& row : rows) {
            ImGui::PushID(index++);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            const bool dim = obstacle(row) != nullptr, chosen = !current && is_selected(row);
            if (dim) ImGui::PushStyleColor(ImGuiCol_Text, kDim);
            if (ImGui::Selectable("##row", chosen, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowDoubleClick, ImVec2(0, side))) {
                select(row);
                message_.clear();
                denied_ = false;
                if (ImGui::IsMouseDoubleClicked(0)) row.anti_cheat() && !row.injected() ? void(ask_ = true) : act(row);  // the button has the warning next to it
            }
            if (row.game && row.game->source == Game::Source::Added && ImGui::BeginPopupContextItem()) {
                if (ImGui::MenuItem(tr("Remove from the list", "从列表中移除"))) removed_ = row.game->exe;
                ImGui::EndPopup();
            }
            ImGui::SameLine(0, 0);
            const ImVec2 corner = ImGui::GetCursorScreenPos();
            if (ID3D11ShaderResourceView* icon = icons_.get(row.path(), static_cast<int>(side)))
                ImGui::GetWindowDrawList()->AddImage(static_cast<ImTextureID>(reinterpret_cast<std::uintptr_t>(icon)), corner, ImVec2(corner.x + side, corner.y + side),
                                                     ImVec2(0, 0), ImVec2(1, 1), dim ? IM_COL32(255, 255, 255, 110) : IM_COL32_WHITE);
            ImGui::SetCursorScreenPos(ImVec2(corner.x + side + ImGui::GetStyle().ItemInnerSpacing.x * 1.5f, corner.y + (side - text) / 2));
            ImGui::TextUnformatted(row.name().c_str());
            next_cell();
            ImGui::TextUnformatted(to_utf8(row.path().filename().wstring()).c_str());
            next_cell();
            if (row.game) ImGui::TextUnformatted(source_name(row.game->source));
            next_cell();
            ImGui::Text("%s · %s", type_name(row.engine()), row.x86() ? tr("32-bit", "32 位") : tr("64-bit", "64 位"));
            if (dim) ImGui::PopStyleColor();
            next_cell();
            if (row.injected()) ImGui::TextColored(kGood, "%s", tr("Injected", "已注入"));
            else if (dim) ImGui::TextColored(kDim, "%s", tr("Unsupported", "不支持"));
            else if (row.anti_cheat()) ImGui::TextColored(kWarn, "%s", tr("Anti-cheat", "有反作弊"));
            else if (row.process) ImGui::Text("%s %lu", tr("Running", "运行中"), row.process->pid);
            else if (start_ && !start_->over() && same_file(start_->game().exe, row.game->exe)) ImGui::TextUnformatted(tr("Starting…", "正在启动…"));
            else ImGui::TextColored(kDim, "%s", tr("Not running", "未运行"));
            ImGui::PopID();
            if (chosen) {
                select(row);  // it may have started meanwhile
                current = row;
            }
        }
        if (rows.empty()) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextColored(kDim, "%s", search_.valid() ? tr("Looking for games…", "正在查找游戏…") : tr("No Unity or Unreal games found", "没有找到 Unity 或虚幻引擎游戏"));
            ImGui::TableNextColumn();
            if (!search_.valid()) ImGui::TextColored(kDim, "%s", tr("Add one, or start it and it will appear here", "可以手动添加，或启动游戏后自动出现"));
        }
        ImGui::EndTable();
        return current;
    }

    static const char* source_name(Game::Source source) {
        switch (source) {
            case Game::Source::Steam: return "Steam";
            case Game::Source::Epic: return "Epic";
            case Game::Source::Gog: return "GOG";
            default: return tr("Added", "手动添加");
        }
    }

    bool busy() const { return pending_.valid() || (start_ && !start_->over()); }

    void draw_footer(const std::optional<Row>& current) {
        const char* why = current ? obstacle(*current) : nullptr;
        const bool starting = start_ && !start_->over();
        if (pending_.valid()) ImGui::TextColored(kDim, "%s", tr("Injecting…", "正在注入…"));
        else if (starting) {
            if (start_->state() == Start::State::Injected) ImGui::TextColored(kGood, tr("Injected into %s before it started; waiting for its window…", "已在启动前注入 %s，正在等它的窗口出现…"), start_->game().name.c_str());
            else ImGui::TextColored(kDim, tr("Starting %s… If its store asks something, answer there", "正在启动 %s……如果商店弹出提示，请先处理"), start_->game().name.c_str());
        } else if (!message_.empty() && (failed_ || (current && current->injected()))) ImGui::TextColored(failed_ ? kBad : kGood, "%s", message_.c_str());
        else if (why) ImGui::TextColored(kDim, "%s", why);
        else if (!current) ImGui::TextColored(kDim, "%s", tr("Select a game first", "先选中一个游戏"));
        else if (current->injected()) ImGui::TextColored(kGood, "%s", tr("Injected. Switch to the game to see the panel; Insert hides or shows it", "已注入。切回游戏即可看到面板；按 Insert 隐藏或显示"));
        else if (current->anti_cheat()) ImGui::TextColored(kWarn, "%s", risk());
        else if (current->process) ImGui::TextColored(kDim, "%s", tr("Click Inject, or double-click the game", "点“注入”，或双击游戏"));
        else ImGui::TextColored(kDim, "%s", tr("Click Start, or double-click the game. LudoLens and your mods are in place before it begins", "点“启动”，或双击游戏。LudoLens 和 mod 会在游戏开始前就位"));

        if (starting) {
            if (ImGui::Button(tr("Stop waiting", "不再等待"))) start_.reset();
        } else if (current && current->injected()) {
            if (ImGui::Button(tr("Switch to game", "切换到游戏"))) focus(*current->process);
        } else {
            ImGui::BeginDisabled(!current || why || busy());
            if (ImGui::Button(current && !current->process ? tr("Start with LudoLens", "启动并注入") : tr("Inject", "注入"))) act(*current);
            ImGui::EndDisabled();
        }
        if (denied_ && !busy()) {
            ImGui::SameLine();
            if (ImGui::Button(tr("Reopen as administrator", "以管理员身份重新打开"))) restart_elevated();
        }
    }

    static const char* risk() { return tr("This game has anti-cheat. Turn it off and stay offline, or your account may be banned", "这个游戏带有反作弊。请关掉反作弊、只玩单机，否则可能被封号"); }

    // After a double click on a game with anti-cheat.
    void draw_question(const std::optional<Row>& current) {
        constexpr char kId[] = "###anti-cheat";
        if (std::exchange(ask_, false) && !busy()) ImGui::OpenPopup(kId);
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
        if (!ImGui::BeginPopupModal((std::string(tr("Anti-cheat", "有反作弊")) + kId).c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove)) return;
        if (!current) ImGui::CloseCurrentPopup();
        else {
            ImGui::TextUnformatted(current->name().c_str());
            ImGui::PushTextWrapPos(ImGui::GetFontSize() * 30);
            ImGui::TextColored(kWarn, "%s", risk());
            ImGui::PopTextWrapPos();
            ImGui::Spacing();
            if (ImGui::Button(current->process ? tr("Inject", "注入") : tr("Start with LudoLens", "启动并注入"))) {
                act(*current);
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button(tr("Cancel", "取消")) || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    // Starts the game, or injects if it runs.
    void act(const Row& row) {
        if (busy() || obstacle(row) || row.injected()) return;
        message_.clear();
        denied_ = false;
        guarded_ = row.anti_cheat();
        if (row.process) {
            target_ = *row.process;
            pending_ = std::async(std::launch::async, run_injector, target_.pid, target_.x86, false);
        } else start_ = std::make_unique<Start>(*row.game, [](DWORD pid, bool x86) { return run_injector(pid, x86, true); });
    }

    void report(int result) {
        message_ = describe(result);
        failed_ = result != kInjected;
        denied_ = result == kAccessDenied;
        if (denied_ && guarded_) {  // more rights are not the answer then
            denied_ = false;
            message_ = tr("The anti-cheat of the game seems to block LudoLens. Start the game without it", "游戏的反作弊似乎拦住了 LudoLens，请不带反作弊启动游戏");
        }
        next_scan_ = {};
    }

    void finish_injection() {
        if (!pending_.valid() || pending_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
        report(pending_.get());
        if (!failed_) focus(target_);  // the panel is only visible while the game is in front
    }

    void follow_start() {
        if (!start_ || !start_->over()) return;
        const std::string& name = start_->game().name;
        switch (start_->state()) {
            case Start::State::Ready: report(kInjected); break;
            case Start::State::Failed: report(start_->result()); break;
            case Start::State::NotStarted: report(kFailed), message_ = tr("Cannot start ", "无法启动 ") + name; break;
            default: report(kFailed), message_ = name + tr(" has not started, or has ended again", " 没有启动，或启动后又退出了"); break;
        }
        start_.reset();
    }

    void look_for_games() {
        if (!search_.valid()) search_ = std::async(std::launch::async, find_games);
    }

    void ask_for_game() {
        wchar_t path[1024] = {};
        OPENFILENAMEW ask{sizeof(ask)};
        ask.hwndOwner = GetActiveWindow();
        const std::wstring filter = lens::file_filter(tr("Programs", "程序"), L"*.exe", L"*.exe");
        ask.lpstrFilter = filter.c_str();
        ask.lpstrFile = path;
        ask.nMaxFile = 1024;
        ask.Flags = OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
        if (!GetOpenFileNameW(&ask)) return;
        std::filesystem::path exe = path;
        failed_ = !add_game(exe);
        message_ = failed_ ? tr("Not a Unity or Unreal game", "不是 Unity 或虚幻引擎游戏") : "";
        if (failed_) return;
        selected_pid_ = 0;
        selected_path_ = exe;
        if (search_.valid()) games_ = search_.get();  // it began before
        look_for_games();
    }

    static void focus(const Process& p) {
        if (IsIconic(p.window)) ShowWindowAsync(p.window, SW_RESTORE);
        SetForegroundWindow(p.window);
    }

    void restart_elevated() {
        const std::wstring exe = own_path(), args = std::to_wstring(selected_pid_);
        if (reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"runas", exe.c_str(), args.c_str(), nullptr, SW_SHOWNORMAL)) > 32) quit_ = true;
    }

    std::vector<Process> processes_;
    std::vector<Game> games_;
    std::future<std::vector<Game>> search_;
    std::unique_ptr<Start> start_;
    Icons icons_;
    std::chrono::steady_clock::time_point next_scan_{};
    DWORD selected_pid_;  // 0 if it does not run
    std::filesystem::path selected_path_, removed_;
    Process target_;
    std::future<int> pending_;
    std::string message_;
    bool show_all_ = false, failed_ = false, denied_ = false, guarded_ = false, ask_ = false, quit_ = false;
};

struct Graphics {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGISwapChain> chain;
    ComPtr<ID3D11RenderTargetView> target;

    bool create(HWND hwnd) {
        DXGI_SWAP_CHAIN_DESC desc{};
        desc.BufferCount = 2;
        desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.OutputWindow = hwnd;
        desc.SampleDesc.Count = 1;
        desc.Windowed = TRUE;
        desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        for (const auto driver : {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP})
            if (SUCCEEDED(D3D11CreateDeviceAndSwapChain(nullptr, driver, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &desc, &chain, &device,
                                                        nullptr, &context))) {
                make_target();
                return true;
            }
        return false;
    }
    void make_target() {
        ComPtr<ID3D11Texture2D> back;
        if (SUCCEEDED(chain->GetBuffer(0, IID_PPV_ARGS(&back)))) device->CreateRenderTargetView(back.Get(), nullptr, &target);
    }
    void resize() {
        target.Reset();
        chain->ResizeBuffers(0, 0, 0, DXGI_FORMAT_UNKNOWN, 0);
        make_target();
    }
};

bool g_resized = false;

LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    if (ImGui::GetCurrentContext() && ImGui_ImplWin32_WndProcHandler(hwnd, msg, wparam, lparam)) return 1;
    if (msg == WM_SIZE && wparam != SIZE_MINIMIZED) g_resized = true;
    if (msg == WM_DESTROY) PostQuitMessage(0);
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE self, HINSTANCE, PWSTR args, int) {
    language::load();
    ImGui_ImplWin32_EnableDpiAwareness();
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = self;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    const auto icon = [self](int metric) {  // resource 1 in launcher.rc
        const int size = GetSystemMetrics(metric);
        return static_cast<HICON>(LoadImageW(self, MAKEINTRESOURCEW(1), IMAGE_ICON, size, size, LR_SHARED));
    };
    wc.hIcon = icon(SM_CXICON);
    wc.hIconSm = icon(SM_CXSMICON);
    wc.lpszClassName = L"LudoLensLauncher";
    RegisterClassExW(&wc);
    const float scale = ImGui_ImplWin32_GetDpiScaleForMonitor(MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY));
    const HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"LudoLens", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                                      static_cast<int>(900 * scale), static_cast<int>(480 * scale), nullptr, nullptr, self, nullptr);
    Graphics gfx;
    if (!hwnd || !gfx.create(hwnd)) {
        MessageBoxW(nullptr, L"Cannot create the window or a D3D11 device", L"LudoLens", MB_OK | MB_ICONERROR);
        return 1;
    }
    language::Fonts fonts;  // outlives the context, which uses its files
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.ScaleAllSizes(scale);
    style.FontSizeBase = 16.0f;
    style.FontScaleDpi = scale;
    fonts.update();
    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(gfx.device.Get(), gfx.context.Get());
    ShowWindow(hwnd, SW_SHOWNORMAL);
    {
        Launcher app(std::wcstoul(args, nullptr, 10), gfx.device.Get());
        for (bool running = true; running;) {
            // Full speed only while in use, so an open launcher does not take time from the game.
            if (GetForegroundWindow() != hwnd) MsgWaitForMultipleObjects(0, nullptr, FALSE, 200, QS_ALLINPUT);
            MSG msg;
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
                if (msg.message == WM_QUIT) running = false;
            }
            if (!running) break;
            if (IsIconic(hwnd)) {
                Sleep(50);
                continue;
            }
            if (g_resized) {
                g_resized = false;
                gfx.resize();
            }
            fonts.update();
            ImGui_ImplDX11_NewFrame();
            ImGui_ImplWin32_NewFrame();
            ImGui::NewFrame();
            running = app.draw();
            ImGui::Render();
            gfx.context->OMSetRenderTargets(1, gfx.target.GetAddressOf(), nullptr);
            ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
            gfx.chain->Present(1, 0);
        }
    }
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    return 0;
}
