#pragma once
#include <string_view>
#include <vector>

// What scripts can use besides the game's own classes, for the hints in the editor. docs/scripting.md says more.
namespace lens::code {

enum class Engine { Any, Unity, Unreal };

struct Doc {
    const char* owner;    // "" for globals; "Lens", "string"; or what a function gives back, such as "hit"
    const char* name;
    const char* params;   // without the parentheses; null: not a function
    const char* gives;    // the owner whose members the result or the value has; "" if none
    const char* english;
    const char* chinese;
    Engine engine = Engine::Any;  // where this holds; what differs has an entry for each
};
const std::vector<Doc>& docs();
inline bool fits(const Doc& d, Engine e) { return d.engine == Engine::Any || e == Engine::Any || d.engine == e; }
const Doc* doc(std::string_view owner, std::string_view name, Engine engine);

}  // namespace lens::code
