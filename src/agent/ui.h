#pragma once
#include <memory>
#include <string>

#include "agent/watch_memory.h"
#include "runtime/runtime.h"
#include "script/host.h"

namespace lens {

// Runs the in-game panel on the calling thread until the user unloads it.
// `option` optionally names a class (full name) to select at startup, or a script, which shows the list of scripts.
bool run_ui(IRuntime& runtime, script::ScriptHost& scripts, std::shared_ptr<WatchMemory> memory, const std::string& option, std::string& error);

}  // namespace lens
