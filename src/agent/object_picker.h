#pragma once
#include <deque>
#include <string>
#include <vector>

#include "agent/main_thread.h"
#include "runtime/runtime.h"

namespace lens {

// Lets the user choose an object of some class: one seen in the panel lately, or any that is in the scene.
class ObjectPicker {
public:
    struct Choice {
        ObjectPtr object;  // may be null
        std::string label = "null";
    };

    explicit ObjectPicker(IRuntime& rt) : rt_(rt) {}
    void remember(const ObjectPtr& object);
    // The contents of a popup. True once the user has chosen.
    bool draw(Handle cls, Choice& out);

private:
    struct Found {
        std::vector<Choice> recent, live;
        std::string error;
    };
    IRuntime& rt_;
    std::deque<ObjectPtr> recent_;  // newest first
    Found found_;
    Async<Found> job_;
    std::string search_;
};

}  // namespace lens
