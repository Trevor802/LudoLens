#pragma once
#include <windows.h>

#include <functional>
#include <memory>
#include <mutex>
#include <string>

#include "agent/gamepad.h"

// Runs work on the thread that owns the game window, which is Unity's main thread.
// Work is delivered through the window's own message loop, so it runs between frames.
namespace lens::main_thread {

bool install(std::string& error);
void post(std::function<void()> job);
// Called on that thread: keeps the game where it is, running what is posted, until release() or for so long.
void hold(DWORD milliseconds);
void release();
HWND game_window();
bool is_current();  // whether the caller runs on that thread
// The overlay's window while it catches clicks, otherwise null.
void set_solid_overlay(HWND overlay);
// Whether the user is entering text into the overlay.
void set_typing(bool typing);

// ---- mouse and keyboard, for scripts and the overlay ----
// Keys are virtual-key codes; mouse buttons are among them.
struct Cursor {
    int x{}, y{};           // in the game's picture, from the top left
    int width{}, height{};  // of the picture
};
bool cursor(Cursor& out);  // false while there is no picture
bool over_overlay();       // whether the cursor is on a panel
// While this is on, mouse and keyboard are the user's own: the game hears nothing of them, except that what was held
// down is let go of. Scripts still do. See also mouse::set_free.
void free_cursor(bool free);
bool is_cursor_free();
// Whether the cursor is free without the panel, so that the user clicks and presses keys only for scripts.
void set_click_mode(bool on);
bool click_mode();
// Whether a key is down, for scripts: neither another program nor the overlay gets it.
bool key_down(int key);
// The wheel, as two keys beside the virtual-key codes. They are never down; each step of the wheel counts instead.
constexpr int kWheelUp = 0x100, kWheelDown = 0x101;
// How many steps it was turned that way so far, for scripts: as with keys, not those for another program or the overlay.
unsigned wheel_steps(int key);
// Keeps a key from the game while there are more calls with true than with false. Games that ask Windows for the
// state of a key instead of reading their messages still notice it, unless free_cursor() is on.
void hold_back(int key, bool on);
// The sticks and triggers of the gamepad, at rest while another program is in front; false if there is none.
bool gamepad_sticks(gamepad::Sticks& out);

// For giving up before anything was posted: removes the hook, if there is one. Returns true.
bool abandon();
// Runs `last`, removes the hook and waits. False means the game did not respond, so the
// DLL must stay loaded.
bool uninstall(std::function<void()> last);

}  // namespace lens::main_thread

namespace lens {

// Result slot shared between the UI thread and the main thread.
template <class T> class Async {
public:
    template <class F> void start(F work) {
        auto slot = std::make_shared<Slot>();
        slot_ = slot;
        main_thread::post([slot, work = std::move(work)] {
            T value = work();
            std::lock_guard lock(slot->mutex);
            slot->value = std::move(value);
            slot->done = true;
        });
    }
    // Moves a finished result into `out` once.
    bool take(T& out) {
        if (!slot_) return false;
        {
            std::lock_guard lock(slot_->mutex);
            if (!slot_->done) return false;
            out = std::move(slot_->value);
        }
        slot_.reset();
        return true;
    }
    bool pending() const { return slot_ != nullptr; }
    void cancel() { slot_.reset(); }

private:
    struct Slot {
        std::mutex mutex;
        bool done = false;
        T value{};
    };
    std::shared_ptr<Slot> slot_;
};

}  // namespace lens
