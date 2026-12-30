#pragma once
#include <atomic>

struct lua_State;

namespace lens::script {

// Adds Cheat Engine's functions for raw memory, modules and keys to the table on top of the stack.
// `stop` ends a long scan. The game's memory is this process's own.
void add_memory_functions(lua_State* L, const std::atomic<bool>* stop);

}  // namespace lens::script
