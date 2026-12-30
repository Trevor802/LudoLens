#pragma once
#include <string>

namespace lens::script {

// A key, a mouse button or several keys together that a script waits for.
struct Input {
    enum class When { Always, Click, Game };  // at any time, only in click mode, or only during play
    std::string keys;                         // to be shown
    When when = When::Always;
    bool operator==(const Input&) const = default;
};

}  // namespace lens::script
