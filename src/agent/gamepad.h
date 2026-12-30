#pragma once
#include <windows.h>

// Gamepads that speak XInput: those for the Xbox, and others through Steam. Their buttons are the virtual-key codes that
// Windows has for them, VK_GAMEPAD_A and so on; the triggers and the directions of the sticks are among them.
namespace lens::gamepad {

constexpr bool is_key(int key) { return key >= VK_GAMEPAD_A && key <= VK_GAMEPAD_RIGHT_THUMBSTICK_LEFT; }
bool is_down(int key);  // on any of them, whichever window is in front

struct Sticks {
    float left_x{}, left_y{}, right_x{}, right_y{};  // -1 to 1, right and up; 0 while they are let go of
    float left_trigger{}, right_trigger{};           // 0 to 1
};
bool sticks(Sticks& out);  // of the first one; false if there is none

// Keeps a button from the game, which goes on believing that it is up. Not from games that ask in another way than XInput.
void hide(int key, bool on);
void uninstall();  // gives the game everything back

}  // namespace lens::gamepad
