#pragma once
#include <windows.h>

struct ID3D11Device;

namespace lens {

// In exclusive fullscreen the game's picture goes straight to the screen and no window can be shown above it, and
// the game minimises itself when it loses the keyboard. So the game gets a window that covers the screen instead,
// and is told that it has what it asked for. Works with Direct3D 11 and 12, which share DXGI. Nothing is touched
// before the game is seen in exclusive fullscreen.
class Borderless {
public:
    explicit Borderless(ID3D11Device* device) : device_(device) {}
    ~Borderless();  // gives the game its fullscreen back
    Borderless(const Borderless&) = delete;

    void update();  // call often

    // False if the game may still run our code, so that the DLL must stay loaded.
    static bool removed();

private:
    bool patch();

    ID3D11Device* device_;
    ULONGLONG next_ = 0;
    bool patched_ = false, tried_ = false, in_front_ = false;
};

}  // namespace lens
