#pragma once
#include <windows.h>

// Games that are played by looking around keep the cursor: they hide it, put it back to one place whenever it moves,
// and turn the camera by how far the mouse went. While the panel is unfolded they must not, or it could not be used.
// So the functions of Windows that they do this with are replaced, and what they ask for is carried out later.
// Until then the game hears nothing of mouse and keyboard: main_thread keeps the messages from it, and the functions that
// tell the state of keys, the place of the cursor and raw input say that nothing happens.
namespace lens::mouse {

void install();    // by the overlay's thread, to which the functions keep doing what they always did
void uninstall();

// Takes mouse and keyboard from the game, or gives them back. `restore`: the game is in front, so it may have the cursor again at once.
void set_free(bool free, bool restore);
// What the engine says about whether the game keeps the cursor to itself.
void tell_locked(bool locked);
// Whether the cursor is free although the game wants to hold it.
bool is_withheld();
bool is_hidden();  // whether there is no cursor to see

// What the game is not told.
void position(POINT& at);
short key_state(int key);  // like GetAsyncKeyState: negative while it is down, odd if it was pressed since the last look
bool is_down(int key);  // a virtual-key code; mouse buttons and those of a gamepad are among them
bool raw_input(HRAWINPUT input, RAWINPUT& out);

// The game may still read this one, but finds nothing in it. Until the next call; null for none.
void hide_input(HRAWINPUT input);

}  // namespace lens::mouse
