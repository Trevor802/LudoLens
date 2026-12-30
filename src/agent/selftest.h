#pragma once
#include <cstdio>

#include "agent/scene.h"
#include "runtime/runtime.h"

namespace lens {

// Exercises every runtime feature against the live game without changing its state, except for an empty
// object that is made and removed at once. Values are written back unchanged (one bool is flipped and restored within the same call)
// and only a query method, pure math and two log messages are invoked. Runs on the main thread.
void run_selftest(IRuntime& runtime, Scene& scene, std::FILE* out);

// Some objects to draw a frame around.
std::vector<ObjectPtr> scene_objects(Scene& scene);

// Copies what scripts have logged.
void print_script_log(IRuntime& runtime, std::FILE* out);

// Monitors what the game itself calls every frame. Let the game run for a while between the two.
// For engines whose methods cannot be monitored yet: looks at every object there is, then changes and runs a little.
void run_survey(IRuntime& rt, std::FILE* out);
void survey_actors(Scene& scene, IRuntime& rt, std::FILE* out);  // the hierarchy, compared with what the engine says
void survey_frames(Scene& scene, IRuntime& rt, std::FILE* out);
void survey_assets(IRuntime& rt, std::FILE* out);  // what the page with the assets of the game shows
void begin_call_survey(IRuntime& rt, std::FILE* out);  // let the game run for a while between this
void end_call_survey(IRuntime& rt, std::FILE* out);    // and that
void begin_live_test(IRuntime& runtime, std::FILE* out);
void end_live_test(IRuntime& runtime, std::FILE* out);

}  // namespace lens
