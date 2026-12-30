#pragma once
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

// What the code editor does to text in Lua, without any user interface. Positions are byte offsets.
namespace lens::code {

enum class Kind { Keyword, Constant, Function, Number, Text, Comment };
struct Span {
    std::size_t begin, end;
    Kind kind;
};
// In order and without overlaps. What is not covered is plain.
std::vector<Span> highlight(std::string_view text);

struct Edit {
    std::string text;
    std::size_t begin, end;  // the selection afterwards; equal for a mere cursor
    bool operator==(const Edit&) const = default;
};
inline constexpr std::size_t kIndent = 2;

// Spaces for a line that was just begun at `at`, behind the line break.
std::string indentation(std::string_view text, std::size_t at);
// Moves a line that so far only consists of `end`, `}` and the like one level out. Unchanged if it does not apply.
Edit close_block(const Edit& e);
Edit indent_lines(const Edit& e);
Edit outdent_lines(const Edit& e);
Edit toggle_comment(const Edit& e);

// The next match that begins at or after `from`, or before it when `backwards`; goes round at the ends.
// Ignores the case of ASCII letters. npos if there is none.
std::size_t find(std::string_view text, std::string_view what, std::size_t from, bool backwards);

std::size_t word_end(std::string_view text, std::size_t at);
std::vector<std::size_t> line_starts(std::string_view text);
std::size_t line_at(const std::vector<std::size_t>& starts, std::size_t position);  // from 0
// The line of `file` an error message is about, from 1, or 0 if it names none.
int error_line(const std::string& error, const std::string& file);

}  // namespace lens::code
