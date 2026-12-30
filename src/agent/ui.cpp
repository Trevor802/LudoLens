#include "agent/ui.h"

#include <d3d11.h>
#include <dcomp.h>
#include <dxgi1_3.h>
#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <cctype>
#include <climits>
#include <map>
#include <optional>
#include <set>
#include <tuple>
#include <unordered_set>

#include "agent/asset_view.h"
#include "agent/game_asset_view.h"
#include "agent/game_pause.h"
#include "agent/game_volume.h"
#include "agent/saves_view.h"
#include "agent/borderless.h"
#include "agent/favorites.h"
#include "agent/ai_link.h"
#include "agent/chat_view.h"
#include "agent/click_hint.h"
#include "agent/console_view.h"
#include "agent/layout.h"
#include "agent/log_view.h"
#include "agent/main_thread.h"
#include "agent/mouse.h"
#include "agent/object_picker.h"
#include "agent/pick.h"
#include "agent/pin_view.h"
#include "agent/drawings.h"
#include "agent/requests.h"
#include "agent/scene.h"
#include "agent/sounds.h"
#include "agent/mod_view.h"
#include "agent/script_view.h"
#include "agent/style.h"
#include "agent/thumbtack.h"
#include "backends/imgui_impl_dx11.h"
#include "backends/imgui_impl_win32.h"
#include "common/language.h"
#include "common/language_ui.h"
#include "common/version.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "misc/cpp/imgui_stdlib.h"
#include "script/files.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace lens {
namespace {

using Microsoft::WRL::ComPtr;

const ImGuiTableFlags kTable = ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_ScrollY;

// A transparent, frameless canvas that exactly covers the game's picture. ImGui panels drawn on it
// look like in-game UI, but it has its own thread, so it keeps working while the game is stopped.
// It is deliberately not owned by the game window: that would tie both input queues together.
struct Canvas {
    // Without this, Windows lets several finished pictures wait in line, and all that follows the mouse lags behind it.
    static constexpr UINT kChainFlags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;

    HWND hwnd = nullptr;
    HANDLE shown = nullptr;  // signaled once for each picture that has left the line
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGISwapChain1> chain;
    ComPtr<IDCompositionDevice> composition;
    ComPtr<IDCompositionTarget> scene;
    ComPtr<IDCompositionVisual> visual;
    ComPtr<ID3D11RenderTargetView> target;
    UINT width = 0, height = 0;

    ~Canvas() {
        if (shown) CloseHandle(shown);
    }
    void present() {
        chain->Present(1, 0);
        wait();
    }
    // Once for each picture, after it: what comes next then starts from the newest place of the mouse.
    void wait() {
        if (shown) WaitForSingleObject(shown, 100);
    }
    void keep_line_short() {
        ComPtr<IDXGISwapChain2> newer;
        if (FAILED(chain.As(&newer)) || FAILED(newer->SetMaximumFrameLatency(1))) return;
        shown = newer->GetFrameLatencyWaitableObject();
        wait();  // it starts out signaled, which would let a second picture into the line
    }
    void resize(UINT w, UINT h) {
        width = w;
        height = h;
        context->OMSetRenderTargets(0, nullptr, nullptr);
        target.Reset();
        chain->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN, kChainFlags);
        make_target();
    }
    void make_target() {
        ComPtr<ID3D11Texture2D> back;
        if (SUCCEEDED(chain->GetBuffer(0, IID_PPV_ARGS(&back)))) device->CreateRenderTargetView(back.Get(), nullptr, &target);
    }
};

LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;  // Overlay decides when the panel takes focus
    if (msg == WM_CLOSE) return 0;                      // only the unload button ends the session
    // The mouse moves above a panel, so Windows can show its own cursor now. ImGui would keep it hidden for as long as it draws one.
    if (msg == WM_SETCURSOR && LOWORD(lparam) == HTCLIENT && ImGui::GetCurrentContext() && ImGui::GetIO().MouseDrawCursor) {
        SetCursor(LoadCursorW(nullptr, IDC_ARROW));
        return TRUE;
    }
    if (ImGui::GetCurrentContext() && ImGui_ImplWin32_WndProcHandler(hwnd, msg, wparam, lparam)) return 1;
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

// What Insert goes through, one after the other.
enum class Mode {
    Game,    // the game has mouse and keyboard, as if there were no panel
    Panel,   // the panel is there; the game hears nothing of mouse and keyboard
    Cursor,  // no panel, but the game hears nothing either: the user points at it and clicks for scripts
};

// Keeps the canvas glued to the game and decides who gets mouse and keyboard.
class Overlay {
public:
    explicit Overlay(Canvas& c) : c_(c), game_(main_thread::game_window()) { mouse::install(); }
    ~Overlay() {
        // Destroying the foreground window would make Windows activate some other program.
        if (GetForegroundWindow() == c_.hwnd) SetForegroundWindow(game_);
        relock_cursor();
        main_thread::set_click_mode(false);
        main_thread::free_cursor(false);
        const HWND front = GetForegroundWindow();
        mouse::set_free(false, front == game_ || front == c_.hwnd);
        mouse::uninstall();
    }

    // Returns false while nothing should be drawn. `floating`: there is something to see even during play.
    bool update(bool floating) {
        if (!IsWindow(game_)) return false;
        const HWND front = GetForegroundWindow();
        // Windows has no foreground window for a moment while focus changes hands. That says nothing
        // about the user leaving the game, so keep the previous answer.
        if (front) ours_ = front == game_ || front == c_.hwnd;
        const bool ours = ours_;
        const bool toggle = ours && (GetAsyncKeyState(VK_INSERT) & 0x8000);
        if (toggle && !toggle_down_) {
            set_mode(mode_ == Mode::Game ? Mode::Panel : mode_ == Mode::Panel ? Mode::Cursor : Mode::Game);
        }
        toggle_down_ = toggle;

        RECT client{};
        POINT origin{};
        GetClientRect(game_, &client);
        ClientToScreen(game_, &origin);
        const bool show = ours && (mode_ != Mode::Game || floating) && !IsIconic(game_) && client.right > 0 && client.bottom > 0;
        if (show) {
            if (origin.x != origin_.x || origin.y != origin_.y || static_cast<UINT>(client.right) != c_.width ||
                static_cast<UINT>(client.bottom) != c_.height) {
                origin_ = origin;
                SetWindowPos(c_.hwnd, HWND_TOPMOST, origin.x, origin.y, client.right, client.bottom, SWP_NOACTIVATE);
                c_.resize(client.right, client.bottom);
            }
        }
        if (show != visible_) {
            visible_ = show;
            if (!show) {
                ImGui::ClearActiveID();
                set_solid(false);
                // Hiding the foreground window would make Windows activate some other program.
                if (front == c_.hwnd) SetForegroundWindow(game_);
            }
            ShowWindow(c_.hwnd, show ? SW_SHOWNOACTIVATE : SW_HIDE);
        }
        const bool free = show && mode_ != Mode::Game;
        main_thread::set_click_mode(show && mode_ == Mode::Cursor);
        main_thread::free_cursor(free);
        mouse::set_free(free, ours);
        if (free) unlock_cursor();
        else if (ours) relock_cursor();
        if (show) share_keyboard(front, mode_ != Mode::Panel);
        else main_thread::set_typing(false);
        return show;
    }

    Mode mode() const { return mode_; }
    void set_mode(Mode mode) {
        if (mode != Mode::Panel && ImGui::GetCurrentContext()) ImGui::ClearActiveID();
        mode_ = mode;
    }

    // The canvas ignores the mouse except above a panel. While it does, no mouse messages
    // arrive, so the position is polled.
    void share_mouse() {
        ImGuiIO& io = ImGui::GetIO();
        if (mode_ == Mode::Game) {  // what is drawn then is only to look at
            io.MouseDrawCursor = false;
            io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
            set_solid(false);
            return;
        }
        POINT at;
        // Some games hide the cursor without locking it. Changes that last only a moment would make it flicker.
        unseen_frames_ = mouse::is_hidden() ? unseen_frames_ + 1 : 0;
        // Above a panel the cursor is ours, whatever the game does with its own. A drawn one always lags a little, so give
        // the real one some frames to appear. If the mouse rests, it only comes with the next movement; see wnd_proc.
        io.MouseDrawCursor = unseen_frames_ > (mouse::is_withheld() && !solid_ ? 0 : 10);
        if (GetCursorPos(&at)) io.AddMousePosEvent(static_cast<float>(at.x - origin_.x), static_cast<float>(at.y - origin_.y));
        // Turn solid at once, but let go only after a few quiet frames: ImGui briefly forgets the
        // mouse when focus changes, and a click in that gap would land in the game.
        quiet_frames_ = io.WantCaptureMouse || ImGui::IsAnyMouseDown() ? 0 : quiet_frames_ + 1;
        if (quiet_frames_ == 0) set_solid(true);
        else if (quiet_frames_ > 3) set_solid(false);
    }

private:
    void set_solid(bool solid) {
        if (solid == solid_) return;
        solid_ = solid;
        unseen_frames_ = 0;  // it is another window's cursor now
        const LONG_PTR style = GetWindowLongPtrW(c_.hwnd, GWL_EXSTYLE);
        SetWindowLongPtrW(c_.hwnd, GWL_EXSTYLE, solid ? style & ~WS_EX_TRANSPARENT : style | WS_EX_TRANSPARENT);
        main_thread::set_solid_overlay(solid ? c_.hwnd : nullptr);
    }

    // Games that pin the cursor to one spot would leave the panels out of reach.
    void unlock_cursor() {
        RECT clip;
        if (!GetClipCursor(&clip) || clip.right - clip.left > 2 || clip.bottom - clip.top > 2) return;
        lock_ = clip;
        locked_ = true;
        ClipCursor(nullptr);
        // Regaining focus made the game pin the cursor again, which also moved it.
        if (GetTickCount64() < resume_until_) SetCursorPos(resume_at_.x, resume_at_.y);
    }

    // Never while another program is in front: that would trap the cursor there.
    void relock_cursor() {
        if (!locked_) return;
        locked_ = false;
        const HWND front = GetForegroundWindow();
        if (front == game_ || front == c_.hwnd) ClipCursor(&lock_);
    }

    // The panel takes the keyboard when it is clicked, and keeps it until it goes away.
    // A click on the game takes it back too: there the canvas lets the click through to the game.
    void share_keyboard(HWND front, bool away) {
        const bool typing = ImGui::GetIO().WantTextInput;
        main_thread::set_typing(typing);
        // Decide a few frames after the click, when it is known what it did.
        if (ImGui::GetIO().WantCaptureMouse && ImGui::IsAnyMouseDown()) settling_ = 4;
        else if (settling_ > 0) --settling_;
        const bool clicked = settling_ == 1 && !away;
        const bool left = typing && front == game_ && last_front_ == c_.hwnd;  // the user clicked back into the game
        last_front_ = front;
        if (front == c_.hwnd && GetCursorPos(&resume_at_)) resume_until_ = GetTickCount64() + 1000;
        if (left) ImGui::ClearActiveID();
        else if ((typing || clicked) && front == game_) SetForegroundWindow(c_.hwnd);
        // Not in the middle of a click: losing focus would make ImGui drop it.
        else if (away && front == c_.hwnd && !ImGui::IsAnyMouseDown()) SetForegroundWindow(game_);
    }

    Canvas& c_;
    HWND game_;
    HWND last_front_ = nullptr;
    POINT origin_{LONG_MIN, LONG_MIN};
    RECT lock_{};
    POINT resume_at_{};  // where the cursor was while the panel last had the keyboard
    ULONGLONG resume_until_ = 0;
    int quiet_frames_ = 0, unseen_frames_ = 0, settling_ = 0;
    Mode mode_ = Mode::Panel;
    bool locked_ = false;
    bool ours_ = false, visible_ = false, toggle_down_ = false, solid_ = false;
};

constexpr float kCodeOpacity = 0.85f;  // at least, behind code

class Ui {
public:
    Ui(IRuntime& rt, script::ScriptHost& scripts, std::shared_ptr<WatchMemory> memory, std::string open_class, bool show_scripts, ID3D11Device* device)
        : rt_(rt), open_class_(std::move(open_class)), memory_(memory), host_(scripts), log_(rt, tap_, memory), ai_(rt, scripts, tap_, {[scene = scene_](const SceneRequest& q) { return scene->walk(q); }, [scene = scene_](const ObjectPtr& o) { return scene->path_to(o); }},
              settings::shared()), pin_view_(rt, [&rt, scene = scene_](const ObjectPtr& o) {
              std::string place;
              for (const auto& parent : scene->path_to(o)) place += rt.text_of(parent) + "/";
              return place;
          }), scripts_(scripts), console_(scripts, tap_), mods_(rt, scripts, scripts_.editor()), assets_(scripts, device), game_assets_(rt, device), saves_(rt, scripts) {
        if (show_scripts) layout_.page = Layout::Page::Files, layout_.files = Layout::Files::Scripts;
        else if (!open_class_.empty()) layout_.page = Layout::Page::Inspect;
        scripts_.assist(rt);
        console_.assist(rt);
        classes_job_.start([&rt] { return rt.classes(); });
        capture_job_.start([&rt] { return rt.capture_game_log(); });
    }
    ~Ui() {
        keep_layout(true);
        requests::select(nullptr);
        main_thread::post([scene = scene_] { scene->close(); });
    }

    // Returns false once the user asked to unload.
    bool draw(Mode mode) {
        poll();
        draw_frame();
        draw_lines();
        follow_sounds();
        if (mode == Mode::Cursor) draw_hint();
        else draw_windows(mode == Mode::Panel);
        keep_layout();
        return !unload_ || !scripts_.editor().unsaved().empty();
    }

    // Whether something is to be seen without the panel.
    bool floating() const { return shows_pinned() || (features_.actors && framed_) || drawings::any(); }
    // In the panel only: in click mode the user points at a game that goes on. It also stays while another program is in front.
    void pause_in(Mode mode) { pause_.want(mode == Mode::Panel && layout_.pause && !unload_ && !quit_at_ && !saves_.busy()); }
    bool wants_panel() { return std::exchange(wants_panel_, false); }
    // While nothing is drawn. True if there are values to follow.
    bool idle() {
        answer_scripts();
        update_frame();
        pin_view_.update();
        chat_.keep();
        keep_layout();
        return follow_sounds() | pin_view_.following();
    }

private:
    // ---- the main window and the parts that are taken out of it ----

    // Where a window was put, to tell whether the user has moved it since.
    struct Fit {
        ImVec2 view{};  // the size of the picture then
        ImVec4 at{};    // position and size
    };

    static Layout read_layout(const std::filesystem::path& file) {
        const Json json = settings::read(file);
        return Layout::read(json.find("layout"));
    }

    // Saves the arrangement a moment after the user has changed it.
    void keep_layout(bool at_once = false) {
        if (!(layout_ == noticed_)) noticed_ = layout_, noticed_at_ = GetTickCount64();
        if (noticed_ == kept_ || (!at_once && GetTickCount64() - noticed_at_ < 1000)) return;
        kept_ = noticed_;
        settings::update(own_settings_, [this](Json& json) { json.put("layout", kept_.write()); });
    }

    static std::size_t index(Pane p) { return static_cast<std::size_t>(p); }
    bool is_empty(Pane p) const { return p == Pane::Editor && !scripts_.editor().is_open(); }
    bool shows_pinned() const {
        if (layout_.tacked) return true;
        for (std::size_t i = 0; i < kPanes; ++i)
            if (layout_.out[i] && !is_empty(static_cast<Pane>(i))) return true;
        return false;
    }

    static const char* title(Pane p) {
        switch (p) {
            case Pane::Files: return tr("Scripts & mods###files", "脚本和 Mod###files");
            case Pane::Editor: return tr("Editor###editor", "编辑器###editor");
            case Pane::Ai: return "AI###ai";
            case Pane::Log: return "Log###log";
            case Pane::Console: return tr("Console###console", "控制台###console");
            default: return tr("Variables###variables", "变量监视###variables");
        }
    }

    // Brings a part into view, wherever it is.
    void show(Pane p) {
        if (layout_.is_out(p)) front_ = p;
        else if (p == Pane::Files || p == Pane::Editor) layout_.page = Layout::Page::Files;
        else if (p == Pane::Ai) open_ai(true);
        else layout_.bottom = true, layout_.bottom_pane = p;
    }

    void take_out(Pane p) {
        if (p == Pane::Ai) open_ai(false);
        layout_.out[index(p)] = true;
        fits_[index(p)] = {};
        front_ = p;
        // The place at the bottom goes to one that is still there.
        if (p != layout_.bottom_pane) return;
        for (const Pane other : {Pane::Log, Pane::Console, Pane::Variables})
            if (!layout_.is_out(other)) return void(layout_.bottom_pane = other);
        layout_.bottom = false;
    }

    void put_back(Pane p) {
        layout_.out[index(p)] = false;
        show(p);
    }

    // The main window grows to the right for the AI as far as there is room, and shrinks again.
    void open_ai(bool on) {
        if (layout_.ai == on) return;
        layout_.ai = on;
        const ImVec2 view = ImGui::GetMainViewport()->WorkSize;
        const Layout::Place now = main_place();
        if (view.x <= 0) return;
        const float want = layout_.ai_width * ImGui::GetFontSize() / view.x, before = now.w;
        Layout::Place next = now;
        if (on) {
            next.w = std::max(before, std::min(before + want, 0.99f - now.x));
            layout_.widened = next.w - before;
        } else {
            next.w = std::max(before - layout_.widened, 0.1f);
            layout_.widened = 0;
        }
        if (next == now) return;
        layout_.main = next;
        fits_[kPanes] = {};
    }

    Layout::Place main_place() const {
        if (layout_.main.known()) return layout_.main;
        const ImVec2 view = ImGui::GetMainViewport()->WorkSize;
        return {20 / std::max(view.x, 100.0f), 20 / std::max(view.y, 100.0f), 0.72f, 0.85f};
    }

    // At the right edge at first, as the main window is at the left. Small, as they are seen during play.
    static Layout::Place usual_place(Pane p) {
        const ImVec2 view = ImGui::GetMainViewport()->WorkSize;
        const float font = ImGui::GetFontSize();
        const auto at = [&](float w, float h, float right, float down) {
            const float width = std::min(w * font / view.x, 0.9f), height = std::min(h * font / view.y, 0.9f);
            return Layout::Place{(1 - width) * right, (1 - height) * down, width, height};
        };
        switch (p) {
            case Pane::Files: return at(26, 20, 0.5f, 0.03f);
            case Pane::Editor: return at(44, 28, 0.99f, 0.97f);
            case Pane::Ai: return at(26, 26, 0.99f, 0.97f);
            case Pane::Log: return at(40, 12, 0.01f, 0.97f);
            case Pane::Console: return at(34, 12, 0.6f, 0.97f);
            default: return at(26, 16, 0.99f, 0.03f);
        }
    }

    // Puts the next window in its place if the picture has another size than before. A game that has just started may still
    // change that, so the place is kept as a part of the picture until the user moves the window. True if it was put there.
    static bool put(Fit& fit, const Layout::Place& p) {
        const ImGuiViewport* view = ImGui::GetMainViewport();
        if (fit.view.x == view->WorkSize.x && fit.view.y == view->WorkSize.y) return false;
        fit.view = view->WorkSize;
        ImGui::SetNextWindowPos(ImVec2(view->WorkPos.x + p.x * view->WorkSize.x, view->WorkPos.y + p.y * view->WorkSize.y));
        ImGui::SetNextWindowSize(ImVec2(p.w * view->WorkSize.x, p.h * view->WorkSize.y));
        return true;
    }
    static void follow_window(Fit& fit, bool placed, Layout::Place& p) {
        const ImGuiViewport* view = ImGui::GetMainViewport();
        const ImGuiWindow* window = ImGui::GetCurrentWindow();
        const ImVec4 at(window->Pos.x, window->Pos.y, window->SizeFull.x, window->SizeFull.y);
        const bool moved = at.x != fit.at.x || at.y != fit.at.y || at.z != fit.at.z || at.w != fit.at.w;
        fit.at = at;
        if (placed || !moved) return;
        p = {(at.x - view->WorkPos.x) / view->WorkSize.x, (at.y - view->WorkPos.y) / view->WorkSize.y, at.z / view->WorkSize.x, at.w / view->WorkSize.y};
    }

    // During play only those that are pinned are drawn, to look at.
    void draw_windows(bool all) {
        chat_.keep();
        if (auto mod = mods_.take_assets()) {
            assets_.choose(std::move(*mod));
            layout_.files = Layout::Files::Assets;
        }
        if (const std::string file = chat_.take_file(); !file.empty()) scripts_.editor().open(file);
        if (scripts_.editor().take_opened()) show(Pane::Editor);
        if (all || layout_.tacked) draw_main();
        for (std::size_t i = 0; i < kPanes; ++i)
            if (layout_.out[i] && !is_empty(static_cast<Pane>(i))) draw_floating(static_cast<Pane>(i), !all);
        front_.reset();
        if (all && unload_) confirm_unload();
        if (all && quit_) confirm_quit();
    }

    void draw_floating(Pane p, bool look_only) {
        const ImGuiViewport* view = ImGui::GetMainViewport();
        const float font = ImGui::GetFontSize(), opacity = static_cast<float>(layout_.opacity) / 100;
        Layout::Place& place = layout_.places[index(p)];
        Fit& fit = fits_[index(p)];
        const bool placed = put(fit, place.known() ? place : usual_place(p));
        const float least = p == Pane::Ai ? 18.0f : 14.0f;
        ImGui::SetNextWindowSizeConstraints(ImVec2(font * least, font * (p == Pane::Ai && !look_only ? 16.0f : 5.0f)), view->WorkSize);
        ImGui::SetNextWindowBgAlpha(p == Pane::Editor ? std::max(opacity, kCodeOpacity) : opacity);
        if (front_ == p) ImGui::SetNextWindowFocus();
        const bool visible = ImGui::Begin(title(p), nullptr, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        follow_window(fit, placed, place);
        const bool back = title_thumbtack(true, tr("Pinned: stays in view while you play. Click to put it back into the main window", "已钉住：游戏时也显示。点击放回主窗口"));
        if (visible) draw_pane(p, look_only);
        ImGui::End();
        if (back) put_back(p);
    }

    // Fills the current window with one of the parts.
    void draw_pane(Pane p, bool look_only) {
        switch (p) {
            case Pane::Files:
                if (!look_only) draw_file_tabs();
                if (layout_.files == Layout::Files::Scripts) scripts_.draw(look_only);
                else if (layout_.files == Layout::Files::Mods) mods_.draw(look_only);
                else assets_.draw(look_only);
                break;
            case Pane::Editor: scripts_.draw_editor(look_only); break;
            case Pane::Ai: chat_.draw(selected(), shows_asset() ? game_assets_.label() : view_.label.empty() ? view_.cls.full_name() : view_.label, look_only); break;
            case Pane::Log:
                if (const ObjectPtr follow = log_.draw(look_only)) open_from_log(follow);
                break;
            case Pane::Console: console_.draw(look_only); break;
            case Pane::Variables:
                if (const ObjectPtr follow = pin_view_.draw(look_only)) open_from_log(follow);
                break;
        }
    }

    void draw_file_tabs() {
        const auto tab = [this](const char* label, Layout::Files which, const char* tip) {
            if (switch_button(label, layout_.files == which)) layout_.files = which;
            ImGui::SetItemTooltip("%s", tip);
            ImGui::SameLine();
        };
        tab(tr("Scripts", "脚本"), Layout::Files::Scripts, tr("Single files of Lua", "单个 Lua 文件"));
        tab(tr("Mods", "Mod"), Layout::Files::Mods, tr("Scripts together with their files, which start by themselves", "脚本和它的文件放在一起，可以自动启动"));
        tab(tr("Assets", "资源"), Layout::Files::Assets, tr("Your own pictures and other files, for scripts to load", "你自己的图片等文件，给脚本读取"));
        if (!layout_.is_out(Pane::Files)) {
            to_the_right(ImGui::GetFontSize());
            if (thumbtack_button("##take out")) take_out(Pane::Files);
        } else ImGui::NewLine();
    }

    // Leaves so much room up to the right edge, unless something is there already.
    static void to_the_right(float width) { ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - width)); }

    void draw_main() {
        const ImGuiViewport* view = ImGui::GetMainViewport();
        const float font = ImGui::GetFontSize();
        Fit& fit = fits_[kPanes];
        const bool placed = put(fit, main_place());
        const float least = std::min(font * (26 + (layout_.ai ? 18.0f : 0.0f)), view->WorkSize.x);
        ImGui::SetNextWindowSizeConstraints(ImVec2(least, font * 18), view->WorkSize);
        ImGui::SetNextWindowBgAlpha(static_cast<float>(layout_.opacity) / 100);
        // Always behind the windows that were taken out of it.
        const bool visible = ImGui::Begin("LudoLens", nullptr, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoBringToFrontOnFocus);
        follow_window(fit, placed, layout_.main);
        if (title_thumbtack(layout_.tacked, layout_.tacked ? tr("Pinned: stays in view while you play. Click to unpin", "已钉住：游戏时也显示。点击取消") : tr("Pin: keep the whole window in view while you play", "钉住：游戏时也显示整个窗口"))) layout_.tacked = !layout_.tacked;
        if (visible) draw_panel();
        ImGui::End();
    }

    void draw_hint() {
        const bool asset = shows_asset();
        const std::string label = !selected() ? "" : asset ? game_assets_.label() : view_.label.empty() ? view_.cls.full_name() : view_.label;
        draw_click_hint(label, !asset && view_.alive && view_.destroyed, host_.list(), host_.console());
    }

    // What scripts asked for with Lens.show and Lens.frame.
    void answer_scripts() {
        for (auto& r : requests::take()) {
            if (!r.open) {
                if (r.object) marked_ = r.object, marked_by_ = r.owner;
                else if (marked_by_ == r.owner) marked_ = nullptr, marked_by_ = nullptr;
                continue;
            }
            marked_ = nullptr;
            path_job_.start([scene = scene_, o = r.object] { return scene->path_to(o); });
            open_from_log(std::move(r.object));
            show_frame_ = wants_panel_ = true;
        }
    }

    // Unloading would lose what was not saved.
    void confirm_unload() {
        EditorView& editor = scripts_.editor();
        const auto files = editor.unsaved();
        if (files.empty()) return;
        if (!ImGui::IsPopupOpen("###unload")) ImGui::OpenPopup("###unload");
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        if (!ImGui::BeginPopupModal(tr("Unsaved changes###unload", "有未保存的修改###unload"), nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) return;
        ImGui::TextUnformatted(tr("These scripts have changes that are not saved:", "这些脚本有未保存的修改："));
        for (const auto& file : files) ImGui::BulletText("%s", script::shown(file).c_str());
        if (ImGui::Button(tr("Save and unload", "保存并卸载")) && !editor.save_all()) unload_ = false;
        ImGui::SameLine();
        if (ImGui::Button(tr("Unload anyway", "不保存，直接卸载"))) editor.discard_all();
        ImGui::SameLine();
        if (ImGui::Button(tr("Cancel", "取消"))) unload_ = false;
        if (!unload_ || editor.unsaved().empty()) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    // The game is asked to close, as by the X of its window, so that it can save and clean up. It may refuse, ask first or hang.
    void confirm_quit() {
        EditorView& editor = scripts_.editor();
        if (!ImGui::IsPopupOpen("###quit")) ImGui::OpenPopup("###quit");
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        if (!ImGui::BeginPopupModal(tr("Quit the game###quit", "退出游戏###quit"), nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) return;
        const auto ask = [this] {
            quit_at_ = GetTickCount64();
            PostMessageW(main_thread::game_window(), WM_CLOSE, 0, 0);
        };
        if (!quit_at_) {
            ImGui::TextUnformatted(tr("Progress that the game has not saved will be lost.", "游戏里还没存档的进度会丢失。"));
            const auto files = editor.unsaved();
            if (!files.empty()) ImGui::TextUnformatted(tr("These scripts have changes that are not saved:", "这些脚本有未保存的修改："));
            for (const auto& file : files) ImGui::BulletText("%s", script::shown(file).c_str());
            if (files.empty()) {
                if (ImGui::Button(tr("Quit", "退出"))) ask();
            } else {
                if (ImGui::Button(tr("Save scripts and quit", "保存脚本并退出"))) {
                    if (editor.save_all()) ask();
                    else quit_ = false;
                }
                ImGui::SameLine();
                if (ImGui::Button(tr("Quit without saving", "不保存，直接退出"))) ask();
            }
        } else if (GetTickCount64() - quit_at_ < kQuitPatience) {
            ImGui::TextUnformatted(tr("The game is closing...", "正在退出游戏……"));
        } else {
            ImGui::TextUnformatted(tr("The game has not closed yet. It may be waiting for an answer, or hang.", "游戏还没有退出，可能在等你确认，也可能卡住了。"));
            if (ImGui::Button(tr("Force it to close", "强制结束"))) TerminateProcess(GetCurrentProcess(), 0);
            ImGui::SetItemTooltip(tr("Ends it at once. What it is saving right now can be damaged", "立即结束。正在写入的存档可能会损坏"));
        }
        ImGui::SameLine();
        if (ImGui::Button(tr("Cancel", "取消"))) quit_ = false;
        if (!quit_) {
            quit_at_ = 0;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    // An edge to drag, between two parts next to or above each other. `size` is that of the one behind it, or in front of it
    // if `before`, as a multiple of the font size.
    static void edge(const char* id, bool upright, bool before, float& size, float least, float most) {
        const ImVec2 at = ImGui::GetCursorScreenPos(), room = ImGui::GetContentRegionAvail();
        const float thick = ImGui::GetStyle().ItemSpacing.x;
        ImGui::InvisibleButton(id, upright ? ImVec2(thick, std::max(room.y, 1.0f)) : ImVec2(std::max(room.x, 1.0f), thick));
        const bool active = ImGui::IsItemActive(), hovered = ImGui::IsItemHovered();
        if (active || hovered) ImGui::SetMouseCursor(upright ? ImGuiMouseCursor_ResizeEW : ImGuiMouseCursor_ResizeNS);
        if (active) {
            const ImVec2 by = ImGui::GetIO().MouseDelta;
            const float step = (upright ? by.x : by.y) / ImGui::GetFontSize();
            if (step != 0) size = std::clamp(std::clamp(size, least, most) + (before ? step : -step), least, most);
        }
        const ImU32 color = ImGui::GetColorU32(active ? ImGuiCol_SeparatorActive : hovered ? ImGuiCol_SeparatorHovered : ImGuiCol_Separator);
        const float middle = thick / 2;
        if (upright) ImGui::GetWindowDrawList()->AddLine(ImVec2(at.x + middle, at.y), ImVec2(at.x + middle, at.y + room.y), color);
        else ImGui::GetWindowDrawList()->AddLine(ImVec2(at.x, at.y + middle), ImVec2(at.x + room.x, at.y + middle), color);
    }

    void draw_panel() {
        const ImGuiStyle& style = ImGui::GetStyle();
        const float font = ImGui::GetFontSize();
        draw_top();
        ImGui::Separator();
        // What is left for the pages after the row at the bottom, and what is open below that.
        const float row = ImGui::GetFrameHeight(), room = ImGui::GetContentRegionAvail().y - row - style.ItemSpacing.y - (layout_.bottom ? style.ItemSpacing.x + style.ItemSpacing.y : 0);
        const float most = std::max(room / font - 7, 4.0f);
        const float bottom = layout_.bottom ? std::min(layout_.bottom_height, most) * font : 0;
        ImGui::BeginChild("upper", ImVec2(0, std::max(room - bottom - (layout_.bottom ? style.ItemSpacing.y : 0), 1.0f)));
        // The page is always in the same child window, or else its columns would lose their widths. While the main window is
        // still to grow for the AI, that waits for one frame, or else they would be squeezed.
        const bool ai_shown = layout_.ai && fits_[kPanes].view.x > 0;
        const float width = ImGui::GetContentRegionAvail().x, widest = std::max(width / font - 14, 14.0f);
        const float ai = std::min(layout_.ai_width, widest) * font;
        ImGui::BeginChild("page", ImVec2(ai_shown ? std::max(width - ai - style.ItemSpacing.x, 1.0f) : 0, 0));
        draw_page();
        ImGui::EndChild();
        if (ai_shown) {
            ImGui::SameLine(0, 0);
            edge("##ai edge", true, false, layout_.ai_width, 14, widest);
            ImGui::SameLine(0, 0);
            ImGui::BeginChild("ai", ImVec2(0, 0), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
            draw_pane(Pane::Ai, false);
            ImGui::EndChild();
        }
        ImGui::EndChild();
        if (layout_.bottom) edge("##bottom edge", false, false, layout_.bottom_height, 4, most);
        const bool open = layout_.bottom;
        const Pane shown = layout_.bottom_pane;
        draw_bottom_row();
        if (open) {
            ImGui::PushID(static_cast<int>(shown));  // each keeps its own state
            ImGui::BeginChild("bottom", ImVec2(0, 0), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
            if (!layout_.is_out(shown)) draw_pane(shown, false);
            ImGui::EndChild();
            ImGui::PopID();
        }
        if (auto stopped = log_.take_unwatched(); !stopped.empty()) unwatch(std::move(stopped));
    }

    // The pages at the left; the AI, its thumbtack and the menu at the right.
    void draw_top() {
        const ImGuiStyle& style = ImGui::GetStyle();
        if (switch_button(tr("Inspect", "检查"), layout_.page == Layout::Page::Inspect)) layout_.page = Layout::Page::Inspect;
        ImGui::SetItemTooltip("%s", tr("Classes and objects of the game", "游戏里的类和对象"));
        ImGui::SameLine();
        if (switch_button(tr("Game assets", "游戏资源"), layout_.page == Layout::Page::GameAssets)) layout_.page = Layout::Page::GameAssets;
        ImGui::SetItemTooltip("%s", tr("Textures, models, sounds and so on that belong to the game", "游戏自带的贴图、模型、声音等"));
        ImGui::SameLine();
        if (switch_button(tr("Saves", "存档"), layout_.page == Layout::Page::Saves)) layout_.page = Layout::Page::Saves;
        ImGui::SetItemTooltip("%s", tr("Back up the saves of the game, and go back to them", "备份游戏的存档，随时回到以前的进度"));
        ImGui::SameLine();
        if (switch_button(tr("Scripts & mods", "脚本和 Mod"), layout_.page == Layout::Page::Files)) layout_.page = Layout::Page::Files;
        if (const std::size_t unsaved = scripts_.editor().unsaved().size()) {
            ImGui::SameLine();
            ImGui::TextColored(kWarn, tr("%zu unsaved", "%zu 个未保存"), unsaved);
        }
        ImGui::SameLine();
        const char* menu = tr("Menu", "菜单");
        const auto width = [&](const char* text) { return ImGui::CalcTextSize(text).x + style.FramePadding.x * 2; };
        to_the_right(width("AI") + width(menu) + ImGui::GetFontSize() + style.ItemSpacing.x * 2);
        const bool on = ai_.on(), out = layout_.is_out(Pane::Ai);
        if (out || on) ImGui::PushStyleColor(ImGuiCol_Text, out ? kWarn : kGood);
        if (switch_button("AI", layout_.ai && !out)) {
            if (out) show(Pane::Ai);
            else open_ai(!layout_.ai);
            if (out || layout_.ai) chat_.focus();
        }
        if (out || on) ImGui::PopStyleColor();
        ImGui::SetItemTooltip("%s", out ? kOut() : on ? tr("Talk to your AI. It can use LudoLens now", "和你的 AI 聊天。它现在可以使用 LudoLens") : tr("Talk to your own AI, or connect it over MCP", "和你自己的 AI 聊天，或通过 MCP 连接它"));
        ImGui::SameLine();
        if (out) ImGui::Dummy(ImVec2(ImGui::GetFontSize(), ImGui::GetFrameHeight()));
        else if (thumbtack_button("##take out ai")) take_out(Pane::Ai);
        ImGui::SameLine();
        if (ImGui::Button(menu)) ImGui::OpenPopup("menu");
        draw_menu();
    }

    static const char* kOut() { return tr("It has a window of its own. Click to bring that to the front", "它现在是单独的窗口。点击切到那个窗口"); }

    void draw_menu() {
        if (!ImGui::BeginPopup("menu")) return;
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10);
        if (language::combo("##language")) language_changed();
        ImGui::SetItemTooltip("%s", tr("Language", "语言"));
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10);
        ImGui::SliderInt("##opacity", &layout_.opacity, 10, 100, tr("Opacity %d%%", "不透明 %d%%"), ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoInput);
        draw_volume();
        draw_pause();
        if (ImGui::MenuItem(tr("Reset the layout", "恢复默认布局"))) {
            const Layout before = layout_;
            layout_ = {};
            layout_.opacity = before.opacity;
            layout_.pause = before.pause;
            fits_ = {};
        }
        ImGui::Separator();
        if (ImGui::MenuItem(tr("Unload", "卸载"))) unload_ = true;
        ImGui::SetItemTooltip(tr("Remove LudoLens from the game", "从游戏里移除 LudoLens"));
        if (ImGui::MenuItem(tr("Quit the game...", "退出游戏…"))) quit_ = true;
        ImGui::Separator();
        ImGui::TextDisabled("LudoLens " LUDOLENS_VERSION);
        ImGui::EndPopup();
    }

    void draw_pause() {
        ImGui::Checkbox(tr("Pause the game while the panel is open", "打开面板时暂停游戏"), &layout_.pause);
        ImGui::SetItemTooltip("%s", tr("Goes on in click mode and during play. Some things may still move, and sounds may play on", "切到点击模式或回到游戏就继续。个别画面和声音可能不会停"));
        if (const std::string error = pause_.error(); !error.empty()) ImGui::TextColored(kWarn, "%s", error.c_str());
    }

    void draw_volume() {
        const auto now = volume_.look();
        const bool known = now && now->exists;
        int percent = known ? now->percent : 100;
        bool muted = known && now->muted;
        ImGui::BeginDisabled(!known);
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10);
        // Moving it also turns the sound on again, as in Windows.
        if (ImGui::SliderInt("##volume", &percent, 0, 100, known ? tr("Game volume %d%%", "游戏音量 %d%%") : tr("Game volume", "游戏音量"),
                             ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoInput)) volume_.set(percent, false);
        ImGui::SetItemTooltip("%s", tr("The same as in the volume mixer of Windows, which remembers it for this game", "和 Windows 音量合成器里的是同一个，Windows 会为这个游戏记住它"));
        ImGui::SameLine();
        if (ImGui::Checkbox(tr("Mute", "静音"), &muted)) volume_.set(percent, muted);
        ImGui::EndDisabled();
        if (now && !known && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", tr("The game has not opened a sound device yet", "游戏还没有打开声音设备"));
    }

    void draw_page() {
        if (layout_.page == Layout::Page::Inspect) return draw_inspect();
        if (layout_.page == Layout::Page::GameAssets) {
            if (ObjectPtr follow = game_assets_.draw()) open_from_log(std::move(follow));
            return;
        }
        if (layout_.page == Layout::Page::Saves) return saves_.draw();
        const float font = ImGui::GetFontSize();
        const bool files = !layout_.is_out(Pane::Files), editor = !layout_.is_out(Pane::Editor) && scripts_.editor().is_open();
        if (!files && !editor) {
            ImGui::TextColored(kDim, "%s", tr("The list has a window of its own.", "列表现在是单独的窗口。"));
            if (ImGui::Button(tr("Put it back here", "放回这里"))) put_back(Pane::Files);
            return;
        }
        const float width = ImGui::GetContentRegionAvail().x, widest = std::max(width / font - 16, 10.0f);
        if (files) {
            const float list = std::min(layout_.files_width, widest) * font;
            ImGui::BeginChild("files", ImVec2(editor ? list : 0, 0), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
            draw_pane(Pane::Files, false);
            ImGui::EndChild();
        }
        if (!editor) return;
        if (files) {
            ImGui::SameLine(0, 0);
            edge("##files edge", true, true, layout_.files_width, 10, widest);
            ImGui::SameLine(0, 0);
        }
        // Code has to stay readable: darkens what the window leaves of the game's picture.
        const float opacity = static_cast<float>(layout_.opacity) / 100;
        ImVec4 back = ImGui::GetStyleColorVec4(ImGuiCol_WindowBg);
        back.w = opacity < kCodeOpacity ? 1 - (1 - kCodeOpacity) / (1 - opacity) : 0;
        ImGui::PushStyleColor(ImGuiCol_ChildBg, back);
        ImGui::BeginChild("editor", ImVec2(0, 0), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::PopStyleColor();
        bool out = false;
        scripts_.draw_editor(false, &out);
        ImGui::EndChild();
        if (out) take_out(Pane::Editor);
    }

    // Tells what is at the bottom, whether that is open or not, and the last message.
    void draw_bottom_row() {
        const ImGuiStyle& style = ImGui::GetStyle();
        const auto tab = [&](Pane p, const char* label) {
            const bool out = layout_.is_out(p), here = !out && layout_.bottom && layout_.bottom_pane == p;
            if (out) ImGui::PushStyleColor(ImGuiCol_Text, kWarn);
            if (switch_button(label, here)) {
                if (here) layout_.bottom = false;
                else show(p);
            }
            if (out) {
                ImGui::PopStyleColor();
                ImGui::SetItemTooltip("%s", kOut());
            }
            ImGui::SameLine();
        };
        tab(Pane::Log, "Log");
        if (log_.unseen_errors()) {
            ImGui::TextColored(kBad, "(%d)", log_.unseen_errors());
            ImGui::SameLine();
        }
        tab(Pane::Console, tr("Console", "控制台"));
        char variables[64];
        if (pin_view_.count()) std::snprintf(variables, sizeof(variables), tr("Variables (%zu)###variables", "变量监视（%zu）###variables"), pin_view_.count());
        else std::snprintf(variables, sizeof(variables), "%s", tr("Variables###variables", "变量监视###variables"));
        tab(Pane::Variables, variables);
        if (layout_.bottom && !layout_.is_out(layout_.bottom_pane)) {
            if (thumbtack_button("##take out bottom")) take_out(layout_.bottom_pane);
            ImGui::SameLine();
        }
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(status_bad_ ? kBad : kGood, "%s", status_.c_str());
        // The hint only where there is room for it.
        const char* hint = tr("Insert: panel > free cursor > game", "Insert：面板 > 自由光标 > 游戏");
        const float width = ImGui::CalcTextSize(hint).x;
        ImGui::SameLine();
        if (ImGui::GetContentRegionAvail().x > width + style.ItemSpacing.x) {
            to_the_right(width);
            ImGui::TextColored(kDim, "%s", hint);
        } else ImGui::NewLine();
    }

    void draw_inspect() {
        // Classes, the instances of the chosen class, and details of one of them.
        const float width = ImGui::GetContentRegionAvail().x, least = ImGui::GetFontSize() * 6;
        const auto column = [&](const char* name, float share) {
            ImGui::SetNextWindowSizeConstraints(ImVec2(least, 0), ImVec2(std::max(least, width * 0.4f), FLT_MAX));
            ImGui::BeginChild(name, ImVec2(width * share, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeX);
        };
        column("left", 0.25f);
        if (ImGui::BeginTabBar("browse")) {
            if (ImGui::BeginTabItem(tr("Classes###classes", "类###classes"))) {
                show_hierarchy_ = false;
                draw_classes();
                ImGui::EndTabItem();
            }
            if ((features_.frame || features_.actors) && ImGui::BeginTabItem(tr("Hierarchy###hierarchy", "层级###hierarchy"), nullptr, focus_hierarchy_ ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None)) {
                show_hierarchy_ = true;
                draw_hierarchy();
                ImGui::EndTabItem();
            }
            focus_hierarchy_ = false;
            ImGui::EndTabBar();
        }
        ImGui::EndChild();
        ImGui::SameLine();
        if (selected_.handle && show_instances_ && !show_hierarchy_) {
            column("middle", 0.27f);
            draw_instances();
            ImGui::EndChild();
            ImGui::SameLine();
        }
        ImGui::BeginChild("right", ImVec2(0, 0), ImGuiChildFlags_Borders);
        if (selected_.handle) draw_class();
        else ImGui::TextColored(kDim, "%s", show_hierarchy_ ? tr("Select an object on the left", "从左侧选择一个物体") : tr("Select a class on the left", "从左侧选择一个类"));
        ImGui::EndChild();
    }

    // What the user is looking at: for scripts and the AI.
    bool shows_asset() const { return layout_.page == Layout::Page::GameAssets && game_assets_.selected(); }
    ObjectPtr selected() const { return shows_asset() ? game_assets_.selected() : path_.empty() ? nullptr : path_.back(); }

    void say(std::string text, bool bad = false) {
        status_ = std::move(text);
        status_bad_ = bad;
    }

    // Shows an object from the log together with its class.
    void open_from_log(ObjectPtr object) {
        layout_.page = Layout::Page::Inspect;
        open(std::move(object), true);
        select_opened_ = scroll_to_instance_ = true;
    }

    void watch(std::vector<MethodHit> methods) {
        if (methods.empty()) return;
        watch_job_.start([&rt = rt_, memory = memory_, methods = std::move(methods)] {
            size_t done = 0;
            std::vector<MethodHit> started;
            std::string first;
            for (const auto& [c, m] : methods) {
                const std::string error = rt.watch(c, m);
                if (error.empty()) ++done, started.push_back({c, m});
                else if (first.empty()) first = m.name + ": " + error;
            }
            memory->add(started);
            std::string text = done ? tr("Monitoring ", "开始监听：") + (methods.size() == 1 ? methods[0].method.name : std::to_string(done) + tr(" methods", " 个方法")) : "";
            if (!first.empty() && methods.size() > 1)
                text += (done ? tr("; ", "；") : "") + std::to_string(methods.size() - done) + tr(" skipped (", " 个跳过（") + first + tr(")", "）");
            else text += first;
            return std::make_pair(std::move(text), done == 0);
        });
        show(Pane::Log);
    }

    void unwatch(std::vector<Handle> methods) {
        unwatch_job_.start([memory = memory_, methods = std::move(methods)] {
            memory->stop(methods);
            return true;
        });
    }

    std::string ready_text() const { return std::string(rt_.backend()) + tr(": ", "：已解析 ") + std::to_string(classes_.size()) + tr(" classes", " 个类"); }
    std::string unloaded_text() const { return unloaded_ + tr(" was unloaded by the game", " 已被游戏卸载"); }
    void say_ready() {
        say(ready_text());
    }

    void language_changed() {
        // Replace the texts that were stored in the previous language.
        if (!classes_.empty()) say_ready();
        if (selected_.handle) find_instances();
    }

    // To be called when classes_ or blueprints_ have changed. Keeps what is folded.
    void list_classes() {
        dormant_.clear();
        if (!blueprints_.empty()) {
            // The engine does not keep apart names that differ in case only.
            const auto key = [](const ClassInfo& c) {
                std::string name = c.full_name();
                for (char& ch : name) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                return name;
            };
            std::unordered_set<std::string> loaded;
            for (const auto& c : classes_) loaded.insert(key(c));
            for (const auto& c : blueprints_)
                if (!loaded.contains(key(c))) dormant_.push_back(c);
        }
        std::map<std::string, int> images;
        for (const auto* list : {&classes_, &dormant_})
            for (const auto& c : *list) ++images[c.image];
        images_.assign(images.begin(), images.end());
        if (!images.contains(image_)) image_.clear();
        const auto toggled = toggled_;
        filter();
        toggled_ = toggled;
    }

    // Those of the last time whose class has been loaded only now.
    void restore_watches() {
        if (memory_->waits_for(classes_)) main_thread::post([memory = memory_] { memory->restore(); });
    }

    // Classes were loaded or unloaded.
    void adopt(std::vector<ClassInfo> classes) {
        const bool ready = status_ == ready_text();
        classes_ = std::move(classes);
        list_classes();
        restore_watches();
        pinned_ = favorites_.among(classes_);
        const bool back = !unloaded_.empty() && std::any_of(classes_.begin(), classes_.end(), [this](const ClassInfo& c) { return c.full_name() == unloaded_; });
        if (ready || (back && status_ == unloaded_text())) say_ready();
        if (back) unloaded_.clear();
        if (!selected_.handle) return;
        const auto same = [this](const ClassInfo& c) { return c.handle == selected_.handle && c.full_name() == selected_.full_name(); };
        if (std::any_of(classes_.begin(), classes_.end(), same)) return;
        // Loading a level again makes new classes of the same names.
        const auto again = std::find_if(classes_.begin(), classes_.end(), [this](const ClassInfo& c) { return c.full_name() == selected_.full_name(); });
        if (again != classes_.end()) return select(ClassInfo(*again));
        unloaded_ = selected_.full_name();
        select({});
        say(unloaded_text(), true);
    }

    void poll() {
        answer_scripts();
        requests::select(selected());
        if (bool locked = false; lock_job_.take(locked)) mouse::tell_locked(locked);
        if (!lock_job_.pending() && ImGui::GetTime() - asked_lock_ > 0.2) {
            asked_lock_ = ImGui::GetTime();
            lock_job_.start([picker = pointer_] { return picker->game_locks_cursor(); });
        }
        pin_view_.update();
        if (classes_job_.take(classes_)) {
            std::map<std::string, int> images;
            for (const auto& c : classes_) ++images[c.image];
            images_.assign(images.begin(), images.end());
            image_ = images.contains("Assembly-CSharp.dll") ? "Assembly-CSharp.dll" : "";
            filter();
            pinned_ = favorites_.among(classes_);
            restore_watches();
            say_ready();
            for (const auto& c : classes_)
                if (!open_class_.empty() && c.full_name() == open_class_) { select(c); break; }
        }
        if (ClassLook look; look_job_.take(look)) {
            look_due_ = look.done ? ImGui::GetTime() + 2 : 0;
            if (look.changed && !classes_.empty()) adopt(std::move(look.classes));
        }
        if (ClassLook list; blueprints_job_.take(list)) {
            blueprints_listed_ = list.done;
            if (list.changed) {
                blueprints_ = std::move(list.classes);
                list_classes();
            }
        }
        if (features_.actors && !classes_.empty() && !blueprints_listed_ && !blueprints_job_.pending()) blueprints_job_.start([&rt = rt_] { return rt.list_blueprints(); });
        if (features_.actors && !classes_.empty() && !look_job_.pending() && ImGui::GetTime() >= look_due_) look_job_.start([&rt = rt_] { return rt.look_for_classes(); });
        log_.update();
        console_.update();
        memory_->end_trial();
        if (std::string error; capture_job_.take(error) && !error.empty())
            say(tr("The game's own log is not available: ", "无法读取游戏自身的日志：") + error, true);
        if (std::pair<std::string, bool> result; watch_job_.take(result)) say(std::move(result.first), result.second);
        if (bool done; unwatch_job_.take(done)) say(tr("Stopped monitoring", "已停止监听"), false);
        if (std::string text; copy_job_.take(text)) copy(text);
        if (Members members; members_job_.take(members)) {
            methods_ = std::move(members.methods);
            declared_ = std::move(members.fields);
        }
        if (jump_ && !methods_.empty()) {  // chosen in the method search
            for (size_t i = 0; i < methods_.size(); ++i)
                if (methods_[i].method.handle == jump_) choose_method(static_cast<int>(i));
            method_search_.clear();
            jump_ = nullptr;
            focus_methods_ = scroll_to_method_ = true;
        }
        if (hits_job_.take(hits_) || field_hits_job_.take(field_hits_)) tree_dirty_ = true;
        if (find_ != Find::Classes && search_dirty_ && !classes_.empty() && !hits_job_.pending() && !field_hits_job_.pending()) {
            search_dirty_ = false;
            const MemberSearch q{search_, image_, show_generated_};
            if (find_ == Find::Methods) hits_job_.start([&rt = rt_, q] { return rt.find_methods(q); });
            else field_hits_job_.start([&rt = rt_, q] { return rt.find_fields(q); });
        }
        statics_job_.take(statics_);
        if (view_job_.take(view_) && select_opened_) {
            select_opened_ = false;
            if (view_.alive && view_.cls.handle != selected_.handle) select(ClassInfo(view_.cls));
            focus_object_ = !show_hierarchy_ || !show_methods_;
        }
        if (params_job_.take(arg_classes_))
            for (size_t i = 0; i < arg_classes_.size() && i < args_.size(); ++i)
                if (arg_classes_[i]) args_[i].text = "null";
        poll_hierarchy();
        update_frame();
        if (std::pair<std::vector<Instance>, std::string> found; instances_job_.take(found)) {
            instances_ = std::move(found.first);
            instances_error_ = std::move(found.second);
            show_instances_ = instances_error_.empty();
            // Nearly all are of the chosen class, so only name the others.
            const std::string suffix = " : " + selected_.full_name();
            for (auto& i : instances_)
                if (i.label.size() > suffix.size() && i.label.ends_with(suffix)) i.label.resize(i.label.size() - suffix.size());
            filter_instances();
        }
        if (std::string error; write_job_.take(error)) {
            say(error.empty() ? tr("Written", "已写入") : tr("Write failed: ", "写入失败：") + error, !error.empty());
            if (written_.getter && !written_.automatic) read_property(written_);
            written_ = {};
            refresh();
        }
        if (Property p; property_job_.take(p)) read_[p.getter] = std::move(p);
        if (InvokeResult r; invoke_job_.take(r)) {
            say((r.ok ? tr("Returned: ", "返回：") : tr("Call failed: ", "执行失败：")) + r.text, !r.ok);
            result_ = std::move(r);
            result_of_ = invoked_;
            refresh();
        }
        if (auto_refresh_ && ImGui::GetTime() - refreshed_ > 0.25) refresh();
    }

    // ---- hierarchy ----
    void walk() {
        scene_job_.start([scene = scene_, q = request_] { return scene->walk(q); });
    }

    void restart_walk(bool rescan) {
        ++request_.revision;
        request_.rescan = rescan;
        walk();
    }

    // Shows an object in the hierarchy, given with its parents.
    void reveal(const std::vector<ObjectPtr>& path) {
        if (path.empty()) return;
        for (size_t i = 0; i + 1 < path.size(); ++i) request_.open.insert(path[i]->identity());
        request_.search.clear();
        request_.folded.clear();
        scroll_to_row_ = path.back()->identity();
        scroll_tries_ = 3;
        focus_hierarchy_ = true;
        restart_walk(true);
    }

    void poll_hierarchy() {
        if (std::vector<ObjectPtr> path; path_job_.take(path)) reveal(path);
        if (SceneTree tree; scene_job_.take(tree)) {
            if (!tree.done) return walk();
            scene_ready_ = true;
            tree_view_ = std::move(tree);
            walk_due_ = ImGui::GetTime() + 0.5;
        }
        if (search_due_ > 0 && ImGui::GetTime() >= search_due_) {
            search_due_ = 0;
            restart_walk(false);
        }
        // A search reads every object, so it is only repeated on request.
        if (show_hierarchy_ && !scene_job_.pending() && ImGui::GetTime() >= walk_due_ && (!scene_ready_ || (auto_refresh_ && request_.search.empty()))) restart_walk(false);
    }

    // The game draws a frame around the object that is shown, or around the last one that has a place in the scene.
    void update_frame() {
        const ObjectPtr shown = marked_ ? marked_ : show_frame_ && !path_.empty() ? path_.back() : nullptr;
        if (shown == framed_) return;
        framed_ = shown;
        if (!shown || (!marked_ && path_.size() == 1))
            main_thread::post([scene = scene_, shown] {
                if (!scene->frame(shown)) scene->frame(nullptr);
            });
        else main_thread::post([scene = scene_, shown] { scene->frame(shown); });
    }

    void draw_hierarchy() {
        if (ImGui::Button(tr("Refresh###rescan", "刷新###rescan"))) restart_walk(true);
        ImGui::SameLine();
        ImGui::BeginDisabled(request_.open.empty());
        if (ImGui::Button(tr("Fold all", "全部折叠"))) {
            request_.open.clear();
            restart_walk(false);
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (!scene_ready_) ImGui::TextColored(kDim, "%s", tr("Reading…", "读取中…"));
        else ImGui::TextColored(kDim, tr("%zu objects", "%zu 个物体"), tree_view_.objects);
        ImGui::SetNextItemWidth(-1);
        if (ImGui::InputTextWithHint("##object search", tr("Search objects…", "搜索物体名…"), &request_.search)) search_due_ = ImGui::GetTime() + 0.25;
        if (!tree_view_.error.empty()) ImGui::TextColored(kBad, "%s", tree_view_.error.c_str());
        if (tree_view_.cut) ImGui::TextColored(kWarn, "%s", tr("Too many matches; only the first are listed", "结果太多，只列出前面一部分"));

        ImGui::BeginChild("objects", ImVec2(0, 0), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar);
        const auto& rows = tree_view_.rows;
        const bool searching = !request_.search.empty();
        const float line = ImGui::GetTextLineHeightWithSpacing(), step = ImGui::GetFontSize() * 0.9f, height = ImGui::GetWindowHeight();
        const void* const shown = path_.empty() ? nullptr : path_.front()->identity();
        const auto row_of = [&](const void* identity) {
            const auto it = std::find_if(rows.begin(), rows.end(), [&](const SceneRow& r) { return r.object && r.object->identity() == identity; });
            return it == rows.end() ? -1 : static_cast<int>(it - rows.begin());
        };
        int chosen = -1, toggled = -1;
        if (!rows.empty() && ImGui::IsWindowFocused() && !ImGui::GetIO().WantTextInput) {
            const int current = row_of(shown), move = static_cast<int>(ImGui::IsKeyPressed(ImGuiKey_DownArrow)) - static_cast<int>(ImGui::IsKeyPressed(ImGuiKey_UpArrow));
            if (move) {
                int next = current + move;
                while (next >= 0 && next < static_cast<int>(rows.size()) && !rows[next].object) next += move;  // skip scenes
                if (next >= 0 && next < static_cast<int>(rows.size())) chosen = next;
                const float top = static_cast<float>(chosen) * line;
                if (chosen >= 0 && top < ImGui::GetScrollY()) ImGui::SetScrollY(top);
                else if (chosen >= 0 && top + line > ImGui::GetScrollY() + height) ImGui::SetScrollY(top + line - height);
            }
            if (current >= 0 && rows[current].children && !searching && ImGui::IsKeyPressed(rows[current].open ? ImGuiKey_LeftArrow : ImGuiKey_RightArrow)) toggled = current;
        }
        if (scroll_to_row_ && !scene_job_.pending()) {
            if (const int at = row_of(scroll_to_row_); at >= 0) {
                ImGui::SetScrollY((static_cast<float>(at) + 0.5f) * line - height / 2);
                scroll_to_row_ = nullptr;
            } else if (!--scroll_tries_) {
                scroll_to_row_ = nullptr;
            }
        }
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(rows.size()), line);
        while (clipper.Step())
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                const SceneRow& r = rows[i];
                const float indent = step * static_cast<float>(r.depth);
                ImGui::PushID(i);
                if (indent > 0) ImGui::Indent(indent);
                ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_NoTreePushOnOpen | ImGuiTreeNodeFlags_SpanAvailWidth;
                if (!r.children) flags |= ImGuiTreeNodeFlags_Leaf;
                if (r.object) flags |= ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_OpenOnDoubleClick;
                if (r.object && r.object->identity() == shown) flags |= ImGuiTreeNodeFlags_Selected;
                ImGui::SetNextItemOpen(r.open);
                const bool faint = !r.active || (searching && !r.match);
                ImGui::PushStyleColor(ImGuiCol_Text, faint ? kDim : ImGui::GetStyleColorVec4(ImGuiCol_Text));
                ImGui::TreeNodeEx("##object", flags, "%s", r.name.empty() ? tr("(no name)", "（无名称）") : r.name.c_str());
                ImGui::PopStyleColor();
                if (ImGui::IsItemToggledOpen()) toggled = i;
                else if (r.object && ImGui::IsItemClicked()) chosen = i;
                if (r.children && !r.open) {
                    ImGui::SameLine();
                    ImGui::TextColored(kDim, "%d", r.children);
                }
                if (indent > 0) ImGui::Unindent(indent);
                ImGui::PopID();
            }
        ImGui::EndChild();
        if (toggled >= 0 && !searching) {
            const SceneRow& r = rows[toggled];
            const auto flip = [](auto& set, const auto& key) { if (!set.erase(key)) set.insert(key); };
            if (r.object) flip(request_.open, r.object->identity());
            else flip(request_.folded, r.name);
            restart_walk(false);
        } else if (chosen >= 0) {
            open(ObjectPtr(rows[chosen].object), true);
            focus_object_ = !show_methods_;
            select_opened_ = true;
        }
    }

    // Unreal games do not draw the frame themselves, so it is drawn here, behind the panel.
    void draw_frame() {
        if (!features_.actors) return;
        if (!framed_) {
            frame_view_ = {};
            return;
        }
        frame_job_.take(frame_view_);
        // A job that failed never ends.
        if (!frame_job_.pending() || ImGui::GetTime() > frame_asked_ + 1) {
            frame_asked_ = ImGui::GetTime();
            frame_job_.start([scene = scene_] { return scene->frame_lines(); });
        }
        const ImVec2 size = ImGui::GetIO().DisplaySize;
        for (const FrameLine& l : frame_view_.lines)
            ImGui::GetBackgroundDrawList()->AddLine(ImVec2(l.x0 * size.x, l.y0 * size.y), ImVec2(l.x1 * size.x, l.y1 * size.y), IM_COL32(51, 255, 89, 255), std::max(1.0f, size.y * 2.6f / 1080));
    }

    // The lines of scripts.
    void draw_lines() {
        drawn_job_.take(drawn_view_);
        if (!drawings::any()) {
            drawn_view_ = {};
            return;
        }
        if (!drawn_job_.pending() || ImGui::GetTime() > drawn_asked_ + 1) {
            drawn_asked_ = ImGui::GetTime();
            drawn_job_.start([scene = scene_] { return scene->drawn_lines(); });
        }
        if (drawn_view_.error != drawn_error_ && !(drawn_error_ = drawn_view_.error).empty()) rt_.write_log(LogKind::Warning, LogSource::Script, drawn_error_);
        const ImVec2 size = ImGui::GetIO().DisplaySize;
        for (const DrawnLine& l : drawn_view_.lines)
            ImGui::GetBackgroundDrawList()->AddLine(ImVec2(l.x0 * size.x, l.y0 * size.y), ImVec2(l.x1 * size.x, l.y1 * size.y), IM_COL32(l.color >> 16 & 255, l.color >> 8 & 255, l.color & 255, 255), std::max(1.0f, size.y * 1.6f / 1080));
    }

    // Keeps the sounds of scripts in their places. True while there are any.
    bool follow_sounds() {
        for (const std::string& m : sounds::take_messages()) rt_.write_log(LogKind::Warning, LogSource::Script, m);
        std::string error;
        if (sound_job_.take(error) && error != sound_error_ && !(sound_error_ = error).empty()) rt_.write_log(LogKind::Warning, LogSource::Script, error);
        if (!sounds::any()) return false;
        sounds::update();
        if (!sound_job_.pending()) sound_job_.start([scene = scene_] { return scene->place_sounds(); });
        return true;
    }

    // What the frame is drawn around.
    void draw_frame_state() {
        ImGui::Checkbox(tr("Frame", "线框"), &show_frame_);
        ImGui::SetItemTooltip("%s", tr("Draws a frame around the shown object in the game, dashed where it is hidden", "在游戏画面里用线框标出当前物体，被遮挡的部分画成虚线"));
        if (!show_frame_ || path_.empty()) return;
        const FrameState s = scene_->frame_state();
        std::string text;
        switch (s.kind) {
            case FrameState::None: break;
            case FrameState::Renderers: text = s.turned ? tr("around what it shows", "按显示的外形") : tr("around what it shows; does not turn with it", "按显示的外形，不随它旋转"); break;
            case FrameState::Colliders: text = s.turned ? tr("around its colliders", "按碰撞体") : tr("around its colliders; does not turn with it", "按碰撞体，不随它旋转"); break;
            case FrameState::Ui: text = tr("around the UI element", "按界面元素"); break;
            case FrameState::Position: text = tr("at its position; it shows nothing", "只标位置，它没有可见的外形"); break;
        }
        if (s.kind != FrameState::None && s.kind != FrameState::Ui && !s.dashed) text += tr("; does not tell what is hidden", "，不区分遮挡");
        if (s.close) text = tr("larger than the view; its edges may be outside", "比画面还大，边缘可能在画面外");
        if (!s.error.empty()) text = s.error;
        if (text.empty()) return;
        ImGui::SameLine();
        ImGui::TextColored(s.error.empty() ? kDim : kBad, "%s", text.c_str());
    }

    void refresh() {
        refreshed_ = ImGui::GetTime();
        if (selected_.handle && show_statics_ && !statics_job_.pending()) statics_job_.start([&rt = rt_, c = selected_] { return rt.statics(c); });
        if (!path_.empty() && !view_job_.pending()) view_job_.start([&rt = rt_, o = path_.back(), first = first_] { return rt.inspect(o, first); });
    }

    void choose_method(int index) {
        method_ = index;
        args_.assign(methods_[index].method.params.size(), {});
        arg_classes_.clear();
        result_of_ = nullptr;
        params_job_.start([&rt = rt_, m = methods_[index].method] { return rt.object_params(m); });
    }

    // A checkbox that starts or stops monitoring. Returns the running watch, or null.
    const WatchInfo* watch_box(const ClassInfo& cls, const MethodInfo& m) {
        const auto& watches = log_.watches();
        const auto found = std::find_if(watches.begin(), watches.end(), [&m](const WatchInfo& w) { return w.method == m.handle; });
        bool watched = found != watches.end();
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0, 0));
        ImGui::BeginDisabled(!features_.monitor || !m.has_code || watch_job_.pending() || unwatch_job_.pending());
        if (ImGui::Checkbox("##watch", &watched)) {
            if (watched) watch({{cls, m}});
            else unwatch({m.handle});
        }
        ImGui::EndDisabled();
        ImGui::PopStyleVar();
        return found != watches.end() ? &*found : nullptr;
    }

    static std::string signature(const MethodInfo& m, bool full = true) {
        std::string text = (full && m.is_static ? "static " : "") + m.name + "(";
        for (size_t p = 0; p < m.params.size(); ++p) text += (p ? ", " : "") + m.params[p].type + (full ? " " + m.params[p].name : "");
        return text + ")";
    }

    void filter() {
        search_dirty_ = tree_dirty_ = true;
        toggled_.clear();
        shown_.clear();
        // Matches in the class name itself come before matches in the namespace.
        std::vector<std::tuple<bool, std::string, size_t>> found;
        for (size_t i = 0; i < classes_.size() + dormant_.size(); ++i) {
            const ClassInfo& c = listed(i);
            if ((!show_generated_ && c.name.starts_with('<')) || (!image_.empty() && c.image != image_)) continue;
            if (std::string name = c.full_name(); contains(name, search_)) found.emplace_back(!contains(c.name, search_), std::move(name), i);
        }
        std::sort(found.begin(), found.end());
        shown_dormant_ = 0;
        for (const auto& [elsewhere, name, i] : found) {
            shown_.push_back(i);
            shown_dormant_ += i >= classes_.size();
        }
    }
    // The classes, then those that are not loaded.
    const ClassInfo& listed(size_t i) const { return i < classes_.size() ? classes_[i] : dormant_[i - classes_.size()]; }

    // Such a class has nothing to show until it is loaded, which is left to the game and to scripts.
    void draw_dormant(const ClassInfo& cls) {
        ImGui::PushStyleColor(ImGuiCol_Text, kDim);
        if (ImGui::Selectable(cls.name.c_str())) say(cls.name + tr(" is not loaded. Right-click to copy its path for a script", " 还没有加载，可以右键复制路径，在脚本里加载"));
        ImGui::PopStyleColor();
        if (ImGui::BeginPopupContextItem("##dormant")) {
            if (ImGui::MenuItem(tr("Copy path", "复制路径"))) copy(cls.path);
            ImGui::EndPopup();
        }
        ImGui::SetItemTooltip(tr("Not loaded\n%s", "未加载\n%s"), cls.path.c_str());
    }

    void select(const ClassInfo& cls) {
        // Keep the object if it is what the class was chosen for.
        if (!view_.alive || view_.cls.handle != cls.handle) {
            path_.clear();
            chain_.clear();
            forget_view();
        }
        selected_ = cls;
        methods_.clear();
        declared_.clear();
        statics_.clear();
        instances_.clear();
        instance_search_.clear();
        filter_instances();
        instances_error_.clear();
        statics_job_.cancel();
        method_ = -1;
        jump_ = found_field_ = nullptr;
        members_job_.cancel();
        instances_job_.cancel();
        if (!cls.handle) return;
        members_job_.start([&rt = rt_, cls] { return members_of(rt, cls); });
        find_instances();
    }

    // Of a class and those it derives from, its own first.
    struct Members {
        std::vector<FieldHit> fields;  // without static ones
        std::vector<MethodHit> methods;
    };
    static Members members_of(IRuntime& rt, const ClassInfo& cls) {
        Members out;
        std::set<std::string> seen;
        const auto parent = rt.parent_of();
        Handle c = cls.handle;
        for (int depth = 0; c && depth < 64; ++depth, c = parent(c)) {
            const ClassInfo info = depth ? rt.class_info(c) : cls;
            for (auto& f : rt.fields(info))
                if (!f.is_static) out.fields.push_back({info, std::move(f)});
            for (auto& m : rt.methods(info)) {
                if (depth && m.name.starts_with(".c")) continue;  // constructors are not inherited
                if (!seen.insert(signature(m, false)).second && depth) continue;  // overridden
                out.methods.push_back({info, std::move(m)});
            }
        }
        return out;
    }

    void filter_instances() {
        matching_.clear();
        for (const auto& i : instances_)
            if (contains(i.label, instance_search_)) matching_.push_back(i);
    }

    void find_instances() {
        instances_job_.start([&rt = rt_, c = selected_] {
            std::pair<std::vector<Instance>, std::string> out;
            out.first = rt.instances(c, out.second);
            return out;
        });
    }

    // `from`: the field or property that led here.
    void open(ObjectPtr object, bool root, std::optional<Step> from = std::nullopt) {
        if (root) path_.clear(), chain_.clear();
        picker_.remember(object);
        chain_.push_back({object, std::move(from)});
        path_.push_back(std::move(object));
        forget_view();
        refresh();
        focus_object_ = true;
    }

    // Methods stay in front, to be run on one instance after the other.
    void open_instance(const Instance& instance) {
        open(instance.object, true);
        focus_object_ = !show_methods_;
    }

    void forget_view() {
        view_job_.cancel();
        property_job_.cancel();
        write_job_.cancel();
        written_ = {};
        view_ = {};
        first_ = 0;
        scroll_to_element_ = -1;
        scroll_to_field_ = true;
        read_.clear();
        opened_ = ImGui::GetTime();
    }

    void read_property(const Property& p) {
        if (!path_.empty()) property_job_.start([&rt = rt_, o = path_.back(), p] { return rt.read_property(o, p); });
    }

    void toggle_favorite(const ClassInfo& cls) {
        if (!favorites_.toggle(cls)) say(tr("The favorites could not be saved", "收藏保存失败"), true);
        pinned_ = favorites_.among(classes_);
    }

    // Right-click menu of the item just drawn.
    void favorite_menu(const ClassInfo& cls) {
        if (!ImGui::BeginPopupContextItem("##favorite")) return;
        const auto copy_name = [&](const char* before, const char* after) {
            copy_job_.start([&rt = rt_, cls, before, after] { return before + rt.script_name(cls) + after; });
        };
        if (ImGui::MenuItem(tr("Copy name", "复制类名"))) copy_name("", "");
        if (ImGui::MenuItem(tr("Copy as Lens.class('…')", "复制为 Lens.class('…')"))) copy_name("Lens.class('", "')");
        ImGui::Separator();
        if (ImGui::MenuItem(favorites_.contains(cls) ? tr("Remove from favorites", "取消收藏") : tr("Add to favorites", "收藏"))) toggled_favorite_ = cls;
        ImGui::EndPopup();
    }

    void copy(const std::string& text) {
        ImGui::SetClipboardText(text.c_str());
        say(tr("Copied: ", "已复制：") + text);
    }

    // Right-click menus of the item just drawn, too.
    void field_menu(const std::string& name) {
        if (!ImGui::BeginPopupContextItem("##copy")) return;
        if (ImGui::MenuItem(tr("Copy name", "复制名字"))) copy(name);
        ImGui::EndPopup();
    }
    void method_menu(const MethodInfo& m) {
        if (!ImGui::BeginPopupContextItem("##copy")) return;
        if (ImGui::MenuItem(tr("Copy name", "复制名字"))) copy(m.name);
        if (ImGui::MenuItem(tr("Copy call", "复制调用写法"))) copy(call_of(m));
        ImGui::EndPopup();
    }

    // As in a script, which does not pass out parameters.
    static std::string call_of(const MethodInfo& m) {
        std::string text;
        for (const auto& p : m.params) {
            if (p.pass == ParamInfo::Out) continue;
            std::string name = p.name;
            for (char& c : name)
                if (static_cast<unsigned char>(c) < 0x80 && !std::isalnum(static_cast<unsigned char>(c))) c = '_';  // Blueprints allow spaces
            text += (text.empty() ? "" : ", ") + name;
        }
        const bool plain = !m.name.empty() && !std::isdigit(static_cast<unsigned char>(m.name[0])) &&
                           std::all_of(m.name.begin(), m.name.end(), [](char c) { return c == '_' || std::isalnum(static_cast<unsigned char>(c)); });
        if (plain) return m.name + "(" + text + ")";
        std::string quoted;  // Lua cannot write such a name after a colon
        for (char c : m.name) quoted += c == '\'' || c == '\\' ? std::string{'\\', c} : std::string{c};
        return "object['" + quoted + "'](object" + (text.empty() ? "" : ", ") + text + ")";
    }

    void draw_favorites() {
        if (toggled_favorite_.handle) toggle_favorite(std::exchange(toggled_favorite_, {}));  // not while a list is being drawn
        if (pinned_.empty()) return;
        ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0), ImVec2(FLT_MAX, ImGui::GetTextLineHeightWithSpacing() * 4));
        ImGui::BeginChild("favorites", ImVec2(0, 0), ImGuiChildFlags_AutoResizeY);
        const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x, gap = ImGui::GetFontSize() * 0.3f;
        for (size_t i = 0; i < pinned_.size(); ++i) {
            const ClassInfo& c = pinned_[i];
            const float width = ImGui::CalcTextSize(c.name.c_str()).x + ImGui::GetStyle().FramePadding.x * 2;
            if (i && ImGui::GetItemRectMax().x + gap + width <= right) ImGui::SameLine(0, gap);
            ImGui::PushID(c.handle);
            const bool current = c.handle == selected_.handle;
            if (current) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
            if (ImGui::SmallButton(c.name.c_str())) select(c);
            if (current) ImGui::PopStyleColor();
            ImGui::SetItemTooltip("%s\n%s", c.full_name().c_str(), tr("Right-click to copy its name or to remove it", "右键可复制类名或取消收藏"));
            favorite_menu(c);
            ImGui::PopID();
        }
        ImGui::EndChild();
    }

    void draw_classes() {
        draw_favorites();
        ImGui::SetNextItemWidth(-1);
        if (ImGui::BeginCombo("##image", image_.empty() ? tr("All assemblies", "全部程序集") : image_.c_str(), ImGuiComboFlags_HeightLarge)) {
            if (ImGui::Selectable(tr("All assemblies", "全部程序集"), image_.empty())) { image_.clear(); filter(); }
            for (const auto& [name, count] : images_)
                if (ImGui::Selectable((name + "  (" + std::to_string(count) + ")").c_str(), image_ == name)) { image_ = name; filter(); }
            ImGui::EndCombo();
        }
        const auto choice = [this](const char* name, Find what) {
            if (ImGui::RadioButton(name, find_ == what)) {
                find_ = what;
                search_dirty_ = tree_dirty_ = true;
            }
            ImGui::SameLine();
        };
        choice(tr("Classes", "类"), Find::Classes);
        choice(tr("Methods###find methods", "方法###find methods"), Find::Methods);
        choice(tr("Fields###find fields", "字段###find fields"), Find::Fields);
        ImGui::Checkbox(tr("Tree", "树状"), &tree_);
        ImGui::SetItemTooltip(tr("Group the results by namespace and class", "按命名空间和类分组显示结果"));
        ImGui::SetNextItemWidth(-1);
        const char* hint = find_ == Find::Methods ? tr("Search methods…", "搜索方法名…") : find_ == Find::Fields ? tr("Search fields…", "搜索字段名…") : tr("Search classes…", "搜索类名…");
        if (ImGui::InputTextWithHint("##search", hint, &search_)) filter();
        if (find_ == Find::Methods) ImGui::TextColored(kDim, tr("%zu methods", "%zu 个方法"), hits_.total);
        else if (find_ == Find::Fields) ImGui::TextColored(kDim, tr("%zu fields", "%zu 个字段"), field_hits_.total);
        else if (shown_dormant_) ImGui::TextColored(kDim, tr("%zu classes, %zu not loaded", "%zu 个类，%zu 个未加载"), shown_.size(), shown_dormant_);
        else ImGui::TextColored(kDim, tr("%zu classes", "%zu 个类"), shown_.size());
        ImGui::SameLine();
        if (ImGui::Checkbox(tr("Compiler-generated", "编译器生成的类"), &show_generated_)) filter();
        if (find_ != Find::Classes) {
            draw_hits();
            return;
        }
        ImGui::BeginChild("list");
        if (tree_) {
            draw_tree();
            ImGui::EndChild();
            return;
        }
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(shown_.size()));
        while (clipper.Step())
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                const ClassInfo& c = listed(shown_[i]);
                ImGui::PushID(i);
                if (!c.handle) {
                    draw_dormant(c);
                } else {
                    if (ImGui::Selectable(c.name.c_str(), c.handle == selected_.handle)) select(c);
                    favorite_menu(c);
                }
                if (!c.name_space.empty()) {
                    ImGui::SameLine();
                    ImGui::TextColored(kDim, "%s", c.name_space.c_str());
                }
                ImGui::PopID();
            }
        ImGui::EndChild();
    }

    // What the search for members found, methods or fields.
    size_t hit_count() const { return find_ == Find::Methods ? hits_.hits.size() : field_hits_.hits.size(); }
    const ClassInfo& hit_class(size_t i) const { return find_ == Find::Methods ? hits_.hits[i].cls : field_hits_.hits[i].cls; }
    void draw_hit(size_t i, bool with_class) {
        if (find_ == Find::Methods) draw_hit(hits_.hits[i], with_class);
        else draw_hit(field_hits_.hits[i], with_class);
    }

    void draw_hits() {
        const bool methods = find_ == Find::Methods;
        if (search_.empty()) {
            ImGui::PushTextWrapPos(0);
            ImGui::TextColored(kDim, "%s", methods ? tr("Type part of a method name, for example Update", "输入方法名的一部分，例如 Update")
                                                   : tr("Type part of a field name, for example health. Click a result to list the objects that have it.", "输入字段名的一部分，例如 health。点击结果会列出有这个字段的对象。"));
            ImGui::PopTextWrapPos();
            return;
        }
        constexpr size_t kMost = 200;  // each one costs the game a little time on every call
        if (methods) {
            ImGui::BeginDisabled(!features_.monitor || hits_.hits.empty() || hits_.total > kMost || watch_job_.pending());
            if (ImGui::Button(tr("Monitor all found", "监听全部结果"))) watch(hits_.hits);
            ImGui::EndDisabled();
            if (hits_.total > kMost) ImGui::SetItemTooltip(tr("Narrow the search to %zu methods or fewer", "请先把结果缩小到 %zu 个以内"), kMost);
        }
        const size_t count = hit_count(), total = methods ? hits_.total : field_hits_.total;
        ImGui::BeginChild("hits", ImVec2(0, 0), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar);
        if (tree_) {
            draw_tree();
        } else {
            ImGuiListClipper clipper;
            clipper.Begin(static_cast<int>(count));
            while (clipper.Step())
                for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) draw_hit(static_cast<size_t>(i), true);
        }
        if (total > count) ImGui::TextColored(kDim, tr("Only the first %zu are listed", "只列出前 %zu 个"), count);
        ImGui::EndChild();
    }

    // Click to list the objects of the class, each opened at that field.
    void draw_hit(const FieldHit& hit, bool with_class) {
        const auto& [cls, f] = hit;
        ImGui::PushID(f.handle);
        if (ImGui::Selectable((with_class ? cls.name + "." + f.name : f.name).c_str(), found_field_ == f.handle)) {
            select(cls);
            found_field_ = f.handle;
            scroll_to_field_ = true;
            (f.is_static ? focus_statics_ : focus_object_) = true;
        }
        field_menu(f.name);
        ImGui::SetItemTooltip("%s%s %s\n%s\n%s", f.is_static ? "static " : "", f.type.c_str(), f.name.c_str(), cls.full_name().c_str(), cls.image.c_str());
        ImGui::SameLine();
        ImGui::TextColored(kDim, "%s", f.type.substr(f.type.find_last_of('.') + 1).c_str());
        ImGui::PopID();
    }

    // Tick to monitor, click to open the class at that method.
    void draw_hit(const MethodHit& hit, bool with_class) {
        const auto& [cls, m] = hit;
        ImGui::PushID(m.handle);
        const WatchInfo* w = watch_box(cls, m);
        ImGui::SameLine();
        const bool current = cls.handle == selected_.handle && method_ >= 0 && method_ < static_cast<int>(methods_.size()) && methods_[method_].method.handle == m.handle;
        if (ImGui::Selectable((with_class ? cls.name + "." + m.name : m.name).c_str(), current)) {
            select(cls);
            jump_ = m.handle;
        }
        method_menu(m);
        ImGui::SetItemTooltip("%s\n%s\n%s", signature(m).c_str(), cls.full_name().c_str(), cls.image.c_str());
        if (w) {
            ImGui::SameLine();
            ImGui::TextColored(kGood, "%llu", static_cast<unsigned long long>(w->calls));
        }
        ImGui::PopID();
    }

    // One visible line of the tree. A class is a leaf in the class search and a group in the others.
    struct Branch {
        enum Kind { Namespace, Class, Member } kind;
        size_t index;     // into classes_ or what was found; for a group, its first entry
        size_t count;     // results inside a group, 0 for a leaf
        std::string key;  // identifies a group while the results stay the same
        bool open;
    };

    // Groups start open while searching, and closed when everything is listed.
    bool is_open(const std::string& key) const { return toggled_.contains(key) == search_.empty(); }

    void build_tree() {
        tree_dirty_ = false;
        branches_.clear();
        const bool members = find_ != Find::Classes;
        const auto cls = [&](size_t i) -> const ClassInfo& { return members ? hit_class(i) : listed(i); };
        std::vector<size_t> order;
        if (members)
            for (size_t i = 0; i < hit_count(); ++i) order.push_back(i);
        else order = shown_;
        // Stable, so that the members of a class keep their order, best matches first.
        std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
            const ClassInfo &x = cls(a), &y = cls(b);
            if (const int by = _stricmp(x.name_space.c_str(), y.name_space.c_str())) return by < 0;
            if (x.name_space != y.name_space) return x.name_space < y.name_space;
            if (const int by = _stricmp(x.name.c_str(), y.name.c_str())) return by < 0;
            return x.handle < y.handle;
        });
        for (size_t i = 0, end = 0; i < order.size(); i = end) {
            const std::string& space = cls(order[i]).name_space;
            while (end < order.size() && cls(order[end]).name_space == space) ++end;
            branches_.push_back({Branch::Namespace, order[i], end - i, space, is_open(space)});
            if (!branches_.back().open) continue;
            for (size_t j = i, stop = i; j < end; j = stop) {
                if (!members) {
                    branches_.push_back({Branch::Class, order[j], 0, {}, false});
                    stop = j + 1;
                    continue;
                }
                const Handle handle = cls(order[j]).handle;
                while (stop < end && cls(order[stop]).handle == handle) ++stop;
                std::string key = "class " + std::to_string(reinterpret_cast<std::uintptr_t>(handle));
                const bool open = is_open(key);
                branches_.push_back({Branch::Class, order[j], stop - j, std::move(key), open});
                for (size_t k = j; open && k < stop; ++k) branches_.push_back({Branch::Member, order[k], 0, {}, false});
            }
        }
    }

    void draw_tree() {
        if (tree_dirty_) build_tree();
        std::string toggle;
        bool toggled = false;
        const float step = ImGui::GetFontSize();
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(branches_.size()));
        while (clipper.Step())
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                const Branch& b = branches_[i];
                const float indent = step * static_cast<float>(b.kind + (b.kind == Branch::Member && find_ == Find::Fields));  // methods have a box in front
                if (indent > 0) ImGui::Indent(indent);
                if (b.kind == Branch::Member) {
                    draw_hit(b.index, false);
                } else {
                    const ClassInfo& c = find_ != Find::Classes ? hit_class(b.index) : listed(b.index);
                    const bool space = b.kind == Branch::Namespace;
                    ImGui::PushID(b.key.c_str());
                    ImGui::PushID(space ? nullptr : c.handle);
                    if (!b.count && !c.handle) {
                        ImGui::PushID(c.path.c_str());
                        draw_dormant(c);
                        ImGui::PopID();
                    } else if (!b.count) {
                        if (ImGui::Selectable(c.name.c_str(), c.handle == selected_.handle)) select(c);
                        favorite_menu(c);
                    } else {
                        ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_NoTreePushOnOpen | ImGuiTreeNodeFlags_SpanAvailWidth;
                        // The arrow folds a class; its name opens it.
                        if (!space) flags |= ImGuiTreeNodeFlags_OpenOnArrow;
                        if (!space && c.handle == selected_.handle) flags |= ImGuiTreeNodeFlags_Selected;
                        ImGui::SetNextItemOpen(b.open);
                        const char* name = !space ? c.name.c_str() : c.name_space.empty() ? tr("(no namespace)", "（无命名空间）") : c.name_space.c_str();
                        ImGui::TreeNodeEx("##group", flags, "%s", name);
                        if (ImGui::IsItemToggledOpen()) {
                            toggle = b.key;
                            toggled = true;
                        } else if (!space && ImGui::IsItemClicked()) {
                            select(c);
                        }
                        if (!space) favorite_menu(c);
                        ImGui::SameLine();
                        ImGui::TextColored(kDim, "%zu", b.count);
                    }
                    ImGui::PopID();
                    ImGui::PopID();
                }
                if (indent > 0) ImGui::Unindent(indent);
            }
        if (toggled) {
            if (!toggled_.erase(toggle)) toggled_.insert(toggle);
            tree_dirty_ = true;
        }
    }

    void draw_class() {
        const bool favorite = favorites_.contains(selected_);
        ImGui::PushStyleColor(ImGuiCol_Text, favorite ? kWarn : ImGui::GetStyleColorVec4(ImGuiCol_Text));
        if (ImGui::SmallButton(favorite ? "★###favorite" : "☆###favorite")) toggled_favorite_ = selected_;
        ImGui::PopStyleColor();
        ImGui::SetItemTooltip("%s", favorite ? tr("Remove from favorites", "取消收藏") : tr("Add to favorites", "收藏"));
        ImGui::SameLine();
        ImGui::TextUnformatted(selected_.full_name().c_str());
        favorite_menu(selected_);
        ImGui::SameLine();
        ImGui::TextColored(kDim, "%s", selected_.image.c_str());
        ImGui::SameLine();
        ImGui::Checkbox(tr("Auto refresh", "自动刷新"), &auto_refresh_);
        if (features_.frame || features_.actors) {
            ImGui::SameLine();
            draw_frame_state();
        }
        if (!ImGui::BeginTabBar("tabs")) return;
        const auto fields_flags = focus_object_ ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
        focus_object_ = false;
        if (ImGui::BeginTabItem(tr("Fields###object", "字段###object"), nullptr, fields_flags)) {
            draw_object();
            ImGui::EndTabItem();
        }
        const bool was = show_statics_;
        const auto statics_flags = focus_statics_ ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
        focus_statics_ = false;
        show_statics_ = features_.statics && ImGui::BeginTabItem(tr("Static fields###statics", "静态字段###statics"), nullptr, statics_flags);
        if (show_statics_) {
            if (!was) refresh();
            draw_statics();
            ImGui::EndTabItem();
        }
        const auto methods_flags = focus_methods_ ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
        focus_methods_ = false;
        show_methods_ = ImGui::BeginTabItem(tr("Methods###methods", "方法###methods"), nullptr, methods_flags);
        if (show_methods_) {
            draw_methods();
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }

    void draw_instances() {
        if (ImGui::Button(tr("Refresh", "重新查找"))) find_instances();
        ImGui::SameLine();
        if (instances_job_.pending()) ImGui::TextColored(kDim, "%s", tr("Searching…", "查找中…"));
        else if (instance_search_.empty()) ImGui::TextColored(kDim, tr("%zu instances", "%zu 个实例"), instances_.size());
        else ImGui::TextColored(kDim, tr("%zu of %zu", "%zu / %zu 个"), matching_.size(), instances_.size());
        ImGui::SetNextItemWidth(-1);
        if (ImGui::InputTextWithHint("##instance search", tr("Filter by name…", "按名称筛选…"), &instance_search_)) filter_instances();

        const bool all = instance_search_.empty();
        const auto show = [&](bool shown) { all ? log_.show_all(selected_.handle, instances_, shown) : log_.show_each(matching_, shown); };
        ImGui::BeginDisabled(!features_.monitor || matching_.empty());
        if (ImGui::Button(tr("All", "全选"))) show(true);
        ImGui::SetItemTooltip("%s", all ? tr("The log shows calls on ticked instances, and on ones created later", "Log 显示打勾实例的调用，之后新建的实例也显示")
                                        : tr("Ticks the instances listed below", "勾选下面列出的实例"));
        ImGui::SameLine();
        if (ImGui::Button(tr("None", "全不选"))) show(false);
        ImGui::SetItemTooltip("%s", all ? tr("Hides calls on all instances of this class, also ones created later; then tick those you want", "Log 不显示这个类所有实例的调用，包括之后新建的；再勾选想看的即可")
                                        : tr("Unticks the instances listed below", "取消勾选下面列出的实例"));
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::TextColored(kDim, "%s", tr("in the log", "在 Log 里显示"));

        ImGui::BeginChild("instances");
        const int count = static_cast<int>(matching_.size());
        const float line = ImGui::GetTextLineHeightWithSpacing(), height = ImGui::GetWindowHeight();
        const void* const shown = path_.empty() ? nullptr : path_.front()->identity();
        const auto current = [&] {
            const auto at = std::find_if(matching_.begin(), matching_.end(), [&](const Instance& i) { return i.object->identity() == shown; });
            return at == matching_.end() ? -1 : static_cast<int>(at - matching_.begin());
        };
        int chosen = -1;
        if (count && ImGui::IsWindowFocused() && !ImGui::GetIO().WantTextInput) {
            const int step = static_cast<int>(ImGui::IsKeyPressed(ImGuiKey_DownArrow)) - static_cast<int>(ImGui::IsKeyPressed(ImGuiKey_UpArrow));
            if (step) {
                chosen = std::clamp(current() + step, 0, count - 1);
                const float top = static_cast<float>(chosen) * line;
                if (top < ImGui::GetScrollY()) ImGui::SetScrollY(top);
                else if (top + line > ImGui::GetScrollY() + height) ImGui::SetScrollY(top + line - height);
            }
        }
        if (scroll_to_instance_ && count && !instances_job_.pending() && !select_opened_) {
            scroll_to_instance_ = false;
            if (const int at = current(); at >= 0) ImGui::SetScrollY((static_cast<float>(at) + 0.5f) * line - height / 2);
        }
        ImGuiListClipper clipper;
        clipper.Begin(count, line);
        while (clipper.Step())
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                ImGui::PushID(i);
                bool logged = log_.shows(matching_[i]);
                ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0, 0));
                if (ImGui::Checkbox("##show", &logged)) log_.show(matching_[i], logged);
                ImGui::PopStyleVar();
                ImGui::SetItemTooltip("%s", tr("Show calls on this instance in the log", "在 Log 里显示这个实例的调用"));
                ImGui::SameLine();
                if (ImGui::Selectable("##instance", matching_[i].object->identity() == shown)) chosen = i;
                const bool cut = ImGui::CalcTextSize(matching_[i].label.c_str()).x > ImGui::GetItemRectSize().x;
                if (cut) ImGui::SetItemTooltip("%s", matching_[i].label.c_str());
                ImGui::SameLine(0, 0);
                ImGui::TextUnformatted(matching_[i].label.c_str());  // names may contain anything, also ImGui's "##"
                ImGui::PopID();
            }
        ImGui::EndChild();
        if (chosen >= 0) open_instance(matching_[chosen]);
    }

    void draw_object() {
        if (path_.empty()) {
            ImGui::PushTextWrapPos(0);
            ImGui::TextColored(kDim, "%s", !show_instances_ ? instances_error_.c_str() : tr("Select an instance on the left to see its values", "从左边选择一个实例，可以看到它的值"));
            ImGui::PopTextWrapPos();
            draw_declared();
            return;
        }
        ImGui::BeginDisabled(path_.size() < 2);
        if (ImGui::Button(tr("Back", "返回"))) {
            path_.pop_back();
            chain_.pop_back();
            forget_view();
            refresh();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (view_job_.pending() && !view_.alive) {
            // Usually done in a moment, so do not flicker.
            ImGui::TextColored(kDim, "%s", ImGui::GetTime() - opened_ > 0.3 ? tr("Reading…", "读取中…") : "");
            return;
        }
        if (!view_.alive) {
            ImGui::TextColored(kBad, "%s", tr("The object no longer exists", "对象已被回收"));
            return;
        }
        ImGui::TextUnformatted(view_.label.c_str());
        if (view_.cls.handle != selected_.handle) {
            ImGui::SameLine();
            if (ImGui::SmallButton(tr("Go to class", "查看这个类"))) {
                const ObjectPtr object = path_.back();
                path_ = {object};  // it is now an instance of the chosen class
                scroll_to_instance_ = true;
                select(ClassInfo(view_.cls));
            }
        }
        if (!view_.destroyed && (view_.placed || std::any_of(view_.properties.begin(), view_.properties.end(), [](const Property& p) { return p.row.field.name == "gameObject" || p.row.field.name == "activeInHierarchy"; }))) {
            ImGui::SameLine();
            ImGui::BeginDisabled(path_job_.pending());
            if (ImGui::SmallButton(tr("Show in hierarchy", "在层级中显示"))) path_job_.start([scene = scene_, o = path_.back()] { return scene->path_to(o); });
            ImGui::EndDisabled();
        }
        if (view_.destroyed) ImGui::TextColored(kWarn, "%s", tr("The engine has destroyed this object; only its fields are left", "引擎已销毁这个对象，只剩下字段可看"));
        if (view_.array) draw_pages();
        if (!begin_rows()) return;
        const ObjectPtr owner = path_.back();
        Link follow;
        if (!view_.components.empty() || !view_.components_error.empty()) {
            section(tr("Components", "组件"), view_.components.size());
            if (!view_.components_error.empty()) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextColored(kBad, "%s", view_.components_error.c_str());
            }
            for (const auto& c : view_.components) {
                ImGui::PushID(c.object->identity());
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                // The last part of the name; the full one is in the last column.
                if (ImGui::TextLink((c.name.empty() ? c.type.substr(c.type.find_last_of('.') + 1) : c.name).c_str())) follow = {c.object, std::nullopt};
                ImGui::TableNextColumn();
                ImGui::TableNextColumn();
                ImGui::TextColored(kDim, "%s", c.type.c_str());
                ImGui::PopID();
            }
        }
        if (!view_.rows.empty()) {
            section(view_.array ? tr("Elements", "元素") : tr("Fields", "字段"), view_.array ? view_.elements : view_.rows.size());
            draw_fields(view_.rows, owner, follow);
        }
        if (!view_.properties.empty() && !view_.destroyed) {
            section(tr("Properties", "属性"), view_.properties.size());
            for (const auto& listed : view_.properties) draw_property(listed, owner, follow);
        }
        ImGui::EndTable();
        if (follow.object) open(follow.object, false, follow.from);
    }

    // What objects of the class have, also while there are none.
    void draw_declared() {
        if (declared_.empty() || !ImGui::BeginTable("declared", 3, kTable)) return;
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn(tr("Name", "名称"), ImGuiTableColumnFlags_WidthStretch, 1.4f);
        ImGui::TableSetupColumn(tr("Type", "类型"), ImGuiTableColumnFlags_WidthStretch, 1.2f);
        ImGui::TableSetupColumn(tr("Class", "所在的类"), ImGuiTableColumnFlags_WidthStretch, 0.9f);
        ImGui::TableHeadersRow();
        for (size_t i = 0; i < declared_.size(); ++i) {
            const auto& [cls, f] = declared_[i];
            ImGui::PushID(static_cast<int>(i));
            begin_row();
            if (f.handle == found_field_) {
                ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, ImGui::GetColorU32(ImGuiCol_Header));
                if (std::exchange(scroll_to_field_, false)) ImGui::SetScrollHereY();
            }
            ImGui::TextUnformatted(f.name.c_str());
            field_menu(f.name);
            ImGui::TableNextColumn();
            ImGui::TextColored(kDim, "%s", f.type.c_str());
            ImGui::TableNextColumn();
            ImGui::TextColored(kDim, "%s", cls.name.c_str());
            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    // Long arrays are shown in parts.
    void draw_pages() {
        const auto go = [this](size_t first) {
            first_ = first;
            view_job_.cancel();
            refresh();
        };
        if (view_.elements <= ObjectView::kPage) return;
        const size_t last = view_.first + view_.rows.size();
        ImGui::BeginDisabled(!view_.first);
        if (ImGui::ArrowButton("##previous", ImGuiDir_Left)) go(view_.first - std::min(view_.first, ObjectView::kPage));
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(last >= view_.elements);
        if (ImGui::ArrowButton("##next", ImGuiDir_Right)) go(last);
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::Text(tr("%zu to %zu of %zu", "第 %zu 到 %zu 个，共 %zu 个"), view_.first, last - 1, view_.elements);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 7);
        if (ImGui::InputTextWithHint("##index", tr("Go to index…", "跳到下标…"), &index_, ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CharsDecimal)) {
            const auto wanted = static_cast<size_t>(std::strtoull(index_.c_str(), nullptr, 10));
            const size_t index = std::min(wanted, view_.elements - 1);
            go(index / ObjectView::kPage * ObjectView::kPage);
            scroll_to_element_ = static_cast<int>(index);
            index_.clear();
        }
    }

    void draw_property(const Property& listed, const ObjectPtr& owner, Link& follow) {
        const auto found = read_.find(listed.getter);
        const Property& p = !listed.automatic && found != read_.end() ? found->second : listed;
        ImGui::PushID(p.getter);
        begin_row();
        if (listed.automatic) pin_box({owner, listed.row.field, listed});
        else no_pin_box();
        name_row(p.row);
        if (!p.automatic) {
            ImGui::BeginDisabled(property_job_.pending());
            if (ImGui::SmallButton(tr("Read", "读取"))) read_property(p);
            ImGui::EndDisabled();
            ImGui::SetItemTooltip("%s", tr("Runs the game's code for this property, which may have side effects. It is not refreshed by itself.",
                                           "会执行这个属性的游戏代码，可能有副作用。读取后不会自动刷新。"));
            if (p.read) ImGui::SameLine();
        }
        if (p.failed) {
            ImGui::TextColored(kBad, "%s", p.row.text.c_str());
            ImGui::SetItemTooltip("%s", p.row.text.c_str());
        } else if (p.read) {
            const bool followed = follow.object != nullptr;
            if (const auto value = draw_value(p.row, follow)) {
                write_job_.start([&rt = rt_, owner, p, v = *value] { return rt.write_property(owner, p, v); });
                written_ = p;
            }
            if (!followed && follow.object) follow.from->property = listed;
        }
        end_row(p.row);
        ImGui::PopID();
    }

    void draw_statics() {
        if (!begin_rows()) return;
        Link follow;
        draw_fields(statics_, nullptr, follow);
        ImGui::EndTable();
        if (follow.object) open(follow.object, true, follow.from);
    }

    void draw_fields(const std::vector<Row>& rows, const ObjectPtr& owner, Link& follow) {
        for (size_t i = 0; i < rows.size(); ++i) {
            const Row& row = rows[i];
            ImGui::PushID(static_cast<int>(i));
            begin_row();
            if (owner && view_.array && scroll_to_element_ == static_cast<int>(row.field.offset)) {
                ImGui::SetScrollHereY();
                scroll_to_element_ = -1;
            }
            if (row.field.handle && row.field.handle == found_field_) {
                ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, ImGui::GetColorU32(ImGuiCol_Header));
                if (std::exchange(scroll_to_field_, false)) ImGui::SetScrollHereY();
            }
            if (row.field.is_literal) no_pin_box();
            else pin_box({owner, row.field, std::nullopt});
            name_row(row);
            if (const auto value = draw_value(row, follow)) {
                write_job_.start([&rt = rt_, owner, f = row.field, v = *value] { return rt.write(owner, f, v); });
                written_ = {};
            }
            end_row(row);
            ImGui::PopID();
        }
    }

    static bool begin_rows() {
        if (!ImGui::BeginTable("rows", 3, kTable)) return false;
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn(tr("Name", "名称"), ImGuiTableColumnFlags_WidthStretch, 1.1f);
        ImGui::TableSetupColumn(tr("Value", "值"), ImGuiTableColumnFlags_WidthStretch, 1.5f);
        ImGui::TableSetupColumn(tr("Type", "类型"), ImGuiTableColumnFlags_WidthStretch, 1.2f);
        ImGui::TableHeadersRow();
        return true;
    }

    static void section(const char* title, size_t count) {
        ImGui::TableNextRow(ImGuiTableRowFlags_Headers);
        ImGui::TableNextColumn();
        ImGui::TextColored(kDim, "%s  %zu", title, count);
    }

    void pin_box(const Pin::Source& source) {
        if (pin_view_.box(source.object ? view_.label : selected_.name, source, chain_)) show(Pane::Variables);
        ImGui::SameLine();
    }

    static void no_pin_box() {
        ImGui::Dummy(ImVec2(ImGui::GetFontSize(), ImGui::GetFontSize()));
        ImGui::SameLine();
    }

    static void begin_row() {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
    }

    void name_row(const Row& row) {
        ImGui::TextUnformatted(row.field.name.c_str());
        field_menu(row.field.name);
        ImGui::TableNextColumn();
    }

    static void end_row(const Row& row) {
        ImGui::TableNextColumn();
        ImGui::TextColored(kDim, "%s", row.field.type.c_str());
    }

    // Returns what the user entered for a new value. Shows the live value, except while it is being typed into.
    std::optional<Argument> draw_value(const Row& row, Link& follow) {
        if (!row.writable) {
            if (!row.ref) ImGui::TextColored(kDim, "%s", row.text.c_str());
            else if (ImGui::TextLink(row.text.c_str())) follow = {row.ref, Step{row.field, std::nullopt, nullptr}};
            if (!row.accepts) return std::nullopt;
            ImGui::SetItemTooltip("%s", tr("Right-click to put another object here", "右键可换成别的对象"));
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) ImGui::OpenPopup("pick");
            ObjectPicker::Choice choice;
            std::optional<Argument> out;
            if (ImGui::BeginPopup("pick")) {
                if (picker_.draw(row.accepts, choice)) out = argument(choice);
                ImGui::EndPopup();
            }
            return out;
        }
        const ImGuiID id = ImGui::GetID("##value");
        std::string live = row.text;
        std::string& text = editing_ == id ? edit_ : live;
        ImGui::SetNextItemWidth(-1);
        if (ImGui::InputText("##value", &text, ImGuiInputTextFlags_EnterReturnsTrue)) {
            editing_ = 0;
            return text;
        }
        if (ImGui::IsItemActive()) {
            if (editing_ != id) edit_ = live;
            editing_ = id;
        } else if (editing_ == id) {
            editing_ = 0;
        }
        return std::nullopt;
    }

    static Argument argument(const ObjectPicker::Choice& choice) { return choice.object ? Argument(choice.object) : Argument("null"); }

    // Whether the list of methods has this one.
    bool lists(const MethodHit& hit) const {
        return (show_inherited_ || hit.cls.handle == selected_.handle) && contains(hit.method.name, method_search_);
    }

    void draw_methods() {
        const char* all = tr("Monitor all shown", "监听列出的全部");
        ImGui::SetNextItemWidth(-ImGui::CalcTextSize(all).x - ImGui::GetStyle().FramePadding.x * 2 - ImGui::GetStyle().ItemSpacing.x);
        ImGui::InputTextWithHint("##methods", tr("Filter methods…", "筛选方法…"), &method_search_);
        ImGui::SameLine();
        ImGui::BeginDisabled(!features_.monitor || watch_job_.pending());
        if (ImGui::Button(all)) {
            std::vector<MethodHit> list;
            for (const auto& hit : methods_)
                if (lists(hit)) list.push_back(hit);
            watch(std::move(list));
        }
        ImGui::EndDisabled();
        ImGui::Checkbox(tr("Inherited", "包括继承来的"), &show_inherited_);
        if (features_.calls && method_ >= 0 && method_ < static_cast<int>(methods_.size())) draw_invoke();
        if (!ImGui::BeginTable("methods", 4, kTable)) return;
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Log", ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_NoResize, ImGui::GetFrameHeight());
        ImGui::TableSetupColumn(tr("Method", "方法"), ImGuiTableColumnFlags_WidthStretch, 3.2f);
        ImGui::TableSetupColumn(tr("Returns", "返回"), ImGuiTableColumnFlags_WidthStretch, 1.2f);
        ImGui::TableSetupColumn(tr("Address", "地址"), ImGuiTableColumnFlags_WidthStretch, 0.8f);
        ImGui::TableHeadersRow();
        for (int i = 0; i < static_cast<int>(methods_.size()); ++i) {
            const auto& [cls, m] = methods_[i];
            if (!lists(methods_[i])) continue;
            ImGui::PushID(i);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            const WatchInfo* w = watch_box(cls, m);
            ImGui::TableNextColumn();
            if (ImGui::Selectable(signature(m).c_str(), method_ == i)) choose_method(i);
            method_menu(m);
            if (cls.handle != selected_.handle) ImGui::SetItemTooltip("%s", cls.full_name().c_str());
            if (method_ == i && scroll_to_method_) {
                ImGui::SetScrollHereY();
                scroll_to_method_ = false;
            }
            ImGui::TableNextColumn();
            ImGui::TextColored(kDim, "%s", m.return_type.c_str());
            ImGui::TableNextColumn();
            if (w) ImGui::TextColored(kGood, tr("%llu calls", "%llu 次"), static_cast<unsigned long long>(w->calls));
            else if (m.address) ImGui::TextColored(kDim, "%p", m.address);
            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    // Whether a class is the selected one or derives from it.
    bool derives(Handle cls) const {
        const auto parent = rt_.parent_of();
        for (int depth = 0; cls && depth < 64; ++depth, cls = parent(cls))
            if (cls == selected_.handle) return true;
        return false;
    }

    void draw_invoke() {
        const MethodInfo& m = methods_[method_].method;
        ImGui::SeparatorText(m.name.c_str());
        for (const auto& w : log_.watches())
            if (w.method == m.handle) {
                log_.condition_box(w, ImGui::GetContentRegionAvail().x);
                break;
            }
        for (size_t i = 0; i < m.params.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            const float width = ImGui::GetContentRegionAvail().x * 0.45f;
            if (m.params[i].pass == ParamInfo::Out) {
                ImGui::BeginDisabled();
                ImGui::Button(tr("given by the method", "由方法给出"), ImVec2(width, 0));
                ImGui::EndDisabled();
            } else if (i < arg_classes_.size() && arg_classes_[i]) {
                ObjectPicker::Choice choice;
                ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0, 0.5f));
                if (ImGui::Button((args_[i].text + "###object").c_str(), ImVec2(width, 0))) ImGui::OpenPopup("pick");
                ImGui::PopStyleVar();
                ImGui::SetItemTooltip("%s", tr("Click to choose an object", "点击选择对象"));
                if (ImGui::BeginPopup("pick")) {
                    if (picker_.draw(arg_classes_[i], choice)) {
                        args_[i] = argument(choice);
                        args_[i].text = choice.label;
                    }
                    ImGui::EndPopup();
                }
            } else {
                ImGui::SetNextItemWidth(width);
                ImGui::InputText("##arg", &args_[i].text);
            }
            ImGui::SameLine();
            ImGui::Text("%s", m.params[i].name.c_str());
            ImGui::SameLine();
            ImGui::TextColored(kDim, "%s", m.params[i].type.c_str());
            ImGui::PopID();
        }
        // Instance methods run on the inspected object, and only if it is of this class or one derived from it.
        const bool usable = m.is_static || (!path_.empty() && view_.alive && derives(view_.cls.handle));
        ImGui::BeginDisabled(!usable || invoke_job_.pending() || params_job_.pending());
        if (ImGui::Button(tr("Invoke", "执行"))) {
            invoked_ = m.handle;
            invoke_job_.start([&rt = rt_, o = m.is_static ? nullptr : path_.back(), m, a = args_] { return rt.invoke(o, m, a); });
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (!usable) ImGui::TextColored(kDim, tr("Select an instance of this class first", "先选择一个本类的实例"));
        else ImGui::TextColored(kDim, "%s", m.is_static ? "" : view_.label.c_str());
        if (result_of_ == m.handle) draw_result();
        ImGui::NewLine();
    }

    // What the last call gave back, with links to the objects.
    void draw_result() {
        ObjectPtr follow;
        const auto line = [&](const char* name, const std::string& text, const ObjectPtr& ref) {
            ImGui::PushID(name);
            ImGui::TextColored(kDim, "%s", name);
            ImGui::SameLine();
            if (!ref) ImGui::TextColored(result_.ok ? kGood : kBad, "%s", text.c_str());
            else if (ImGui::TextLink(text.c_str())) follow = ref;
            ImGui::PopID();
        };
        line(result_.ok ? tr("Returned", "返回") : tr("Failed", "失败"), result_.text.substr(0, result_.text.find_first_of("\r\n")), result_.ref);
        for (const auto& row : result_.outs) line(row.field.name.c_str(), row.text, row.ref);
        if (follow) open(follow, false);
    }

    IRuntime& rt_;
    const Features features_ = rt_.features();
    std::string open_class_;
    std::shared_ptr<Scene> scene_ = std::make_shared<Scene>(rt_);

    std::vector<ClassInfo> classes_;
    std::vector<ClassInfo> blueprints_, dormant_;  // all that the game has files of, and those that are not loaded
    bool blueprints_listed_ = false;
    Favorites favorites_{settings::shared(), settings::of_game(script::game_names().front())};
    std::vector<ClassInfo> pinned_;  // the favorites of this game
    ClassInfo toggled_favorite_;     // to add or remove with the next frame
    std::vector<std::pair<std::string, int>> images_;
    std::vector<size_t> shown_;  // see listed()
    size_t shown_dormant_ = 0;
    std::string image_, search_, method_search_;

    ClassInfo selected_;
    std::string unloaded_;  // the class that was selected until the game unloaded it
    std::vector<MethodHit> methods_;  // of the selected class, then inherited ones
    std::vector<FieldHit> declared_;
    std::vector<Row> statics_;
    std::vector<Instance> instances_, matching_;  // matching_: those the search leaves
    std::string instance_search_;
    std::string instances_error_;
    std::vector<ObjectPtr> path_;  // drill-down history; the last entry is shown
    std::vector<Link> chain_;      // the same with how each was reached; keeps the start when path_ is cut
    size_t first_ = 0;             // of an array: the first element that is shown
    int scroll_to_element_ = -1;
    std::string index_;
    ObjectPicker picker_{rt_};
    ObjectView view_;
    std::map<Handle, Property> read_;  // properties read on request, by getter
    Property written_;                 // the property being written, if it is one
    double opened_ = 0;
    bool show_instances_ = true, show_methods_ = false, scroll_to_instance_ = false;
    script::ScriptHost& host_;
    LogTap tap_{rt_};
    const std::shared_ptr<WatchMemory> memory_;
    LogView log_;
    AiLink ai_;
    ChatView chat_{ai_, settings::beside(L"chats") / script::from_utf8(script::game_names().front())};
    PinView pin_view_;
    ScriptView scripts_;
    ConsoleView console_;
    ModView mods_;
    AssetView assets_;
    GameAssetView game_assets_;
    SavesView saves_;

    const std::shared_ptr<Picker> pointer_ = std::make_shared<Picker>(rt_);
    Async<bool> lock_job_;
    double asked_lock_ = -1;

    SceneRequest request_;
    SceneTree tree_view_;
    ObjectPtr framed_, marked_;  // the second is what a script wants a frame around, which goes first
    const void* marked_by_ = nullptr;
    FrameView frame_view_;
    Async<FrameView> frame_job_;
    DrawnView drawn_view_;
    Async<DrawnView> drawn_job_;
    double drawn_asked_ = 0;
    std::string drawn_error_;
    Async<std::string> sound_job_;
    std::string sound_error_;
    double frame_asked_ = 0;
    const void* scroll_to_row_ = nullptr;
    int scroll_tries_ = 0;
    double walk_due_ = 0, search_due_ = 0;
    bool show_hierarchy_ = false, focus_hierarchy_ = false, scene_ready_ = false, show_frame_ = false;

    int method_ = -1;
    enum class Find { Classes, Methods, Fields } find_ = Find::Classes;  // what the search is for
    MethodHits hits_;
    FieldHits field_hits_;
    std::vector<Branch> branches_;
    std::set<std::string> toggled_;  // groups that are not in their initial state
    bool tree_ = true, tree_dirty_ = true;
    Handle jump_ = nullptr;  // method to show once its class has loaded
    Handle found_field_ = nullptr;  // chosen in the field search; marked wherever it is listed
    bool search_dirty_ = false, focus_methods_ = false, scroll_to_method_ = false, focus_statics_ = false, scroll_to_field_ = false;
    const std::filesystem::path own_settings_ = settings::of_game(script::game_names().front());
    Layout layout_ = read_layout(own_settings_), kept_ = layout_, noticed_ = layout_;  // now, in the settings, and when it was last looked at
    ULONGLONG noticed_at_ = 0;
    std::array<Fit, kPanes + 1> fits_;       // the last one is the main window
    std::optional<Pane> front_;              // to bring to the front with the next frame
    GameVolume volume_;
    GamePause pause_{rt_};
    bool unload_ = false, wants_panel_ = false;
    static constexpr ULONGLONG kQuitPatience = 8000;  // milliseconds until the game may be forced
    bool quit_ = false;      // the user wants to quit the game
    ULONGLONG quit_at_ = 0;  // when it was asked to close
    std::vector<Argument> args_;       // for an object, `text` is its name
    std::vector<Handle> arg_classes_;  // see IRuntime::object_params()
    InvokeResult result_;
    Handle invoked_ = nullptr, result_of_ = nullptr;  // the method that is running, and the one that gave the result
    ImGuiID editing_ = 0;
    std::string edit_;

    bool show_inherited_ = false;
    bool auto_refresh_ = true, show_generated_ = false, show_statics_ = false, focus_object_ = false, status_bad_ = false,
         select_opened_ = false;
    double refreshed_ = 0;
    std::string status_ = tr("Resolving…", "正在解析…");

    Async<std::vector<ClassInfo>> classes_job_;
    Async<ClassLook> blueprints_job_;
    Async<ClassLook> look_job_;
    double look_due_ = 0;
    Async<Members> members_job_;
    Async<std::string> copy_job_;
    Async<MethodHits> hits_job_;
    Async<FieldHits> field_hits_job_;
    Async<std::vector<Row>> statics_job_;
    Async<std::pair<std::vector<Instance>, std::string>> instances_job_;
    Async<ObjectView> view_job_;
    Async<std::string> write_job_;
    Async<Property> property_job_;
    Async<InvokeResult> invoke_job_;
    Async<std::vector<Handle>> params_job_;
    Async<std::string> capture_job_;
    Async<std::pair<std::string, bool>> watch_job_;
    Async<bool> unwatch_job_;
    Async<SceneTree> scene_job_;
    Async<std::vector<ObjectPtr>> path_job_;
};

bool create_canvas(Canvas& c, HINSTANCE self, std::string& error) {
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = self;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"LudoLensWindow";
    RegisterClassExW(&wc);
    // Topmost from birth and hidden when the game is not in front: Windows ignores later topmost
    // requests for a window that was never active. A tool window stays out of the taskbar, and
    // NOACTIVATE keeps clicks from taking focus (SetForegroundWindow still works for typing).
    constexpr DWORD style = WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOREDIRECTIONBITMAP;
    c.hwnd = CreateWindowExW(style, wc.lpszClassName, L"LudoLens", WS_POPUP, 0, 0, 64, 64, nullptr, nullptr, self, nullptr);
    if (!c.hwnd) {
        error = tr("Cannot create the window", "无法创建窗口");
        return false;
    }
    SetLayeredWindowAttributes(c.hwnd, 0, 255, LWA_ALPHA);
    // DirectComposition blends our per-pixel alpha itself. An ordinary swap chain loses its
    // transparency in some games, which turns everything around the panels black.
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = desc.Height = 64;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    desc.Flags = Canvas::kChainFlags;
    desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;  // what ImGui's blending leaves on a cleared target
    for (const auto driver : {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP}) {
        ComPtr<IDXGIDevice> dxgi;
        ComPtr<IDXGIAdapter> adapter;
        ComPtr<IDXGIFactory2> factory;
        if (SUCCEEDED(D3D11CreateDevice(nullptr, driver, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                                        c.device.ReleaseAndGetAddressOf(), nullptr, c.context.ReleaseAndGetAddressOf())) &&
            SUCCEEDED(c.device.As(&dxgi)) && SUCCEEDED(dxgi->GetAdapter(&adapter)) &&
            SUCCEEDED(adapter->GetParent(IID_PPV_ARGS(&factory))) &&
            SUCCEEDED(factory->CreateSwapChainForComposition(c.device.Get(), &desc, nullptr, c.chain.ReleaseAndGetAddressOf())) &&
            SUCCEEDED(DCompositionCreateDevice(dxgi.Get(), IID_PPV_ARGS(c.composition.ReleaseAndGetAddressOf()))) &&
            SUCCEEDED(c.composition->CreateTargetForHwnd(c.hwnd, TRUE, c.scene.ReleaseAndGetAddressOf())) &&
            SUCCEEDED(c.composition->CreateVisual(c.visual.ReleaseAndGetAddressOf())) &&
            SUCCEEDED(c.visual->SetContent(c.chain.Get())) && SUCCEEDED(c.scene->SetRoot(c.visual.Get())) &&
            SUCCEEDED(c.composition->Commit())) {
            c.make_target();
            c.keep_line_short();
            return true;
        }
    }
    error = tr("Cannot create a D3D11 device", "无法创建 D3D11 设备");
    return false;
}

}  // namespace

bool run_ui(IRuntime& runtime, script::ScriptHost& scripts, std::shared_ptr<WatchMemory> memory, const std::string& option, std::string& error) {
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&run_ui), &self);
    Canvas c;
    const bool ok = create_canvas(c, self, error);
    if (ok) {
        language::Fonts fonts;  // outlives the context, which uses its files
        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.ConfigWindowsMoveFromTitleBarOnly = true;
        ImGui::StyleColorsDark();
        const float scale = ImGui_ImplWin32_GetDpiScaleForHwnd(main_thread::game_window());
        ImGuiStyle& style = ImGui::GetStyle();
        style.WindowRounding = 6;
        style.ScaleAllSizes(scale);
        style.FontSizeBase = 16.0f;
        style.FontScaleDpi = scale;
        fonts.update();
        g_code_font = fonts.code_font();
        ImGui_ImplWin32_Init(c.hwnd);
        ImGui_ImplDX11_Init(c.device.Get(), c.context.Get());
        {
            const bool script = script::ScriptHost::is_script(option);
            Ui ui(runtime, scripts, std::move(memory), script ? "" : option, script, c.device.Get());
            Borderless borderless(c.device.Get());  // outlives the overlay, which gives the game its focus back
            Overlay overlay(c);
            for (bool running = true; running;) {
                MSG msg;
                while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                    TranslateMessage(&msg);
                    DispatchMessageW(&msg);
                }
                borderless.update();
                if (ui.wants_panel()) overlay.set_mode(Mode::Panel);
                const bool seen = overlay.update(ui.floating());
                ui.pause_in(overlay.mode());
                if (!seen) {
                    Sleep(ui.idle() ? 10 : 30);
                    continue;
                }
                if (fonts.update()) g_code_font = fonts.code_font();
                ImGui_ImplDX11_NewFrame();
                ImGui_ImplWin32_NewFrame();
                overlay.share_mouse();
                ImGui::NewFrame();
                running = ui.draw(overlay.mode());
                ImGui::Render();
                const float clear[4] = {};
                c.context->OMSetRenderTargets(1, c.target.GetAddressOf(), nullptr);
                c.context->ClearRenderTargetView(c.target.Get(), clear);
                ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
                c.present();
            }
        }
        main_thread::set_solid_overlay(nullptr);
        ImGui_ImplDX11_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
    }
    if (c.hwnd) DestroyWindow(c.hwnd);
    UnregisterClassW(L"LudoLensWindow", self);
    return ok;
}

}  // namespace lens
