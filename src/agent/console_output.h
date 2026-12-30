#pragma once
#include <cstdint>
#include <deque>
#include <string>

#include "agent/log_tap.h"

namespace lens {

// What was typed into the console and what came of it, shown right above the place to type. The log has it all as well.
class ConsoleOutput {
public:
    struct Line {
        LogKind kind{};
        bool typed = false;  // the code, not its result
        std::string text;
    };
    // Tells whether something is a whole piece of Lua. Without it nothing is kept for code().
    using Parses = bool (*)(const std::string&);
    explicit ConsoleOutput(Parses parses = nullptr) : parses_(parses) {}
    // Takes over what is new. Leaves the lines for the log, even while that is paused.
    void read(LogTap& tap);
    bool empty() const { return lines_.empty(); }
    const std::deque<Line>& lines() const { return lines_; }
    void clear() { lines_.clear(); }
    // What ran so far and may have set variables, for the suggestions, until forget().
    const std::string& code() const { return code_; }
    void forget() { ran_.clear(), code_.clear(); }
    // How much room it wants, no more than `most`.
    float height(float width, float most) const;
    void draw(float height);

private:
    void keep(const std::string& code);

    const Parses parses_;
    std::deque<std::string> ran_;
    std::string code_;
    std::deque<Line> lines_;
    std::uint64_t seen_ = 0;
    bool to_end_ = false;
    std::string menu_;  // the line that the menu is about
};

}  // namespace lens
