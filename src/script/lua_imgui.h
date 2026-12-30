#pragma once
#include <string>

struct lua_State;

// Dear ImGui for the onDraw() of scripts. It runs on the thread of the panel, beside the game, inside a window that the
// panel has begun.
namespace lens::script {

// While one exists, the calling thread is in the onDraw() of a script.
class Drawing {
public:
    explicit Drawing(double seconds);  // it may take that long
    ~Drawing();                        // ends what the script has left open
    Drawing(const Drawing&) = delete;
    static bool active();
    static bool late();
    // What the script has left open, such as "BeginTable", or an empty string.
    static std::string left_open();
};

inline short (*g_key_state)(int key) = nullptr;  // for KeyButton, instead of the keyboard; for tests

void add_imgui(lua_State* L);  // the global table ImGui

}  // namespace lens::script
