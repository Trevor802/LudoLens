#include "agent/code_text.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>

namespace lens::code {
namespace {

constexpr auto npos = std::string_view::npos;
constexpr std::array<std::string_view, 19> kLuaWords{"and", "break", "do", "else", "elseif", "end", "for", "function", "goto", "if",
                                                     "in", "local", "not", "or", "repeat", "return", "then", "until", "while"};
constexpr std::array<std::string_view, 4> kConstants{"true", "false", "nil", "Lens"};

template <class T> bool among(const T& words, std::string_view word) { return std::find(words.begin(), words.end(), word) != words.end(); }
bool letter(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || static_cast<unsigned char>(c) >= 0x80; }
bool digit(char c) { return c >= '0' && c <= '9'; }
bool blank(char c) { return c == ' ' || c == '\t'; }

// If "[[" or "[==[" begins at `at`, returns the end of the long bracket, which may be the end of the text.
std::size_t long_bracket(std::string_view s, std::size_t at) {
    std::size_t i = at + 1;
    while (i < s.size() && s[i] == '=') ++i;
    if (s[at] != '[' || i >= s.size() || s[i] != '[') return npos;
    const std::string closing = "]" + std::string(i - at - 1, '=') + "]";
    const std::size_t end = s.find(closing, i + 1);
    return end == npos ? s.size() : end + closing.size();
}

std::size_t line_begin(std::string_view s, std::size_t at) { return at ? s.rfind('\n', at - 1) + 1 : 0; }  // npos + 1 is 0
std::size_t line_end(std::string_view s, std::size_t at) { return std::min(s.find('\n', at), s.size()); }
std::string_view leading(std::string_view line) { return line.substr(0, std::min(line.find_first_not_of(" \t"), line.size())); }

// Whether the lines after this one belong one level further in.
bool opens(std::string_view line) {
    std::string_view last, last_word;
    int functions = 0, ends = 0;
    std::size_t covered = 0;
    std::vector<Span> spans = highlight(line);
    spans.push_back({line.size(), line.size(), Kind::Comment});
    for (const Span& s : spans) {
        for (std::size_t i = covered; i < s.begin; ++i)
            if (!blank(line[i])) last = line.substr(i, 1), last_word = {};
        covered = s.end;
        if (s.kind == Kind::Comment) continue;
        last = last_word = line.substr(s.begin, s.end - s.begin);
        if (s.kind != Kind::Keyword) last_word = {};
        functions += last_word == "function";
        ends += last_word == "end";
    }
    if (last == "{" || last == "(" || last == "[") return true;
    return last_word == "then" || last_word == "do" || last_word == "else" || last_word == "repeat" || (functions > ends && last == ")");
}

// Begin of the first and end of the last line that the selection touches.
std::pair<std::size_t, std::size_t> selected_lines(const Edit& e) {
    // A selection that ends right at the start of a line does not include that line.
    const std::size_t last = e.end > e.begin && e.text[e.end - 1] == '\n' ? e.end - 1 : e.end;
    return {line_begin(e.text, e.begin), line_end(e.text, last)};
}

// Changes every selected line, and keeps the selection on the same text.
template <class F> Edit change_lines(const Edit& e, F change) {
    const auto [from, to] = selected_lines(e);
    Edit out{e.text.substr(0, from), e.begin, e.end};
    for (std::size_t at = from; at <= to;) {
        const std::size_t end = line_end(e.text, at);
        const std::string_view line = std::string_view(e.text).substr(at, end - at);
        std::size_t column = 0;  // where the line is changed
        const std::string changed = change(line, column);
        const auto grown = static_cast<std::ptrdiff_t>(changed.size()) - static_cast<std::ptrdiff_t>(line.size());
        const auto move = [&](std::size_t original, std::size_t& position) {
            if (original > at + column || (original == at + column && (grown < 0 || e.begin == e.end)))
                position = static_cast<std::size_t>(std::max(static_cast<std::ptrdiff_t>(position) + grown, static_cast<std::ptrdiff_t>(out.text.size() + column)));
        };
        move(e.begin, out.begin);
        move(e.end, out.end);
        out.text += changed;
        if (end < to) out.text += '\n';
        at = end + 1;
    }
    out.text += e.text.substr(to);
    out.begin = std::min(out.begin, out.text.size());
    out.end = std::clamp(out.end, out.begin, out.text.size());
    return out;
}

}  // namespace

std::vector<Span> highlight(std::string_view s) {
    std::vector<Span> out;
    char before = 0;  // the last character that is neither blank nor in a comment
    for (std::size_t i = 0; i < s.size();) {
        const char c = s[i];
        const std::size_t begin = i;
        const auto add = [&](std::size_t end, Kind kind) {
            out.push_back({begin, end, kind});
            i = end;
        };
        const std::string_view two = s.substr(i, 2);
        if (blank(c) || c == '\n' || c == '\r') {
            ++i;
            continue;
        }
        if (two == "--") {
            const std::size_t block = i + 2 < s.size() ? long_bracket(s, i + 2) : npos;
            add(block != npos ? block : line_end(s, i), Kind::Comment);
            continue;
        }
        if (c == '"' || c == '\'') {
            std::size_t end = i + 1;
            while (end < s.size() && s[end] != c && s[end] != '\n') end += s[end] == '\\' && end + 1 < s.size() ? 2 : 1;
            add(end < s.size() && s[end] == c ? end + 1 : std::min(end, s.size()), Kind::Text);
        } else if (const std::size_t closed = c == '[' ? long_bracket(s, i) : npos; closed != npos) {
            add(closed, Kind::Text);
        } else if (digit(c) || (c == '.' && i + 1 < s.size() && digit(s[i + 1]) && before != '.')) {
            std::size_t end = i;
            const bool hex = two == "0x" || two == "0X";
            while (end < s.size() && (letter(s[end]) || (s[end] == '.' && s.substr(end, 2) != "..") ||
                                      ((s[end] == '-' || s[end] == '+') && !hex && (s[end - 1] | 32) == 'e'))) ++end;
            add(end, Kind::Number);
        } else if (letter(c)) {
            std::size_t end = i;
            while (end < s.size() && letter(s[end])) ++end;
            const std::string_view word = s.substr(i, end - i);
            std::size_t next = end;
            while (next < s.size() && blank(s[next])) ++next;
            const bool member = before == '.' || before == ':';
            const bool keyword = !member && among(kLuaWords, word);
            if (keyword) add(end, Kind::Keyword);
            else if (!member && among(kConstants, word)) add(end, Kind::Constant);
            else if (next < s.size() && s[next] == '(') add(end, Kind::Function);
            else i = end;
        } else {
            ++i;
        }
        before = s[i - 1];
    }
    return out;
}

std::string indentation(std::string_view text, std::size_t at) {
    if (!at) return {};
    const std::size_t end = at - 1, begin = line_begin(text, end);
    const std::string_view line = text.substr(begin, end - begin);
    std::string out(leading(line));
    if (opens(line)) out.append(kIndent, ' ');
    return out;
}

Edit close_block(const Edit& e) {
    const std::size_t begin = line_begin(e.text, e.begin);
    const std::string_view line = std::string_view(e.text).substr(begin, line_end(e.text, begin) - begin);
    const std::string_view indent = leading(line), word = line.substr(indent.size());
    static constexpr std::array<std::string_view, 7> kLua{"end", "else", "elseif", "until", "}", ")", "]"};
    if (e.begin != e.end || e.begin != begin + line.size() || indent.size() < kIndent || !among(kLua, word)) return e;
    if (indent != indentation(e.text, begin)) return e;  // the author has placed the line already
    Edit out = e;
    out.text.erase(begin, kIndent);
    out.begin = out.end = e.begin - kIndent;
    return out;
}

Edit indent_lines(const Edit& e) {
    return change_lines(e, [](std::string_view line, std::size_t&) { return line.empty() ? std::string() : std::string(kIndent, ' ') + std::string(line); });
}

Edit outdent_lines(const Edit& e) {
    return change_lines(e, [](std::string_view line, std::size_t&) {
        if (line.starts_with('\t')) return std::string(line.substr(1));
        return std::string(line.substr(std::min(leading(line).size(), kIndent)));
    });
}

Edit toggle_comment(const Edit& e) {
    const std::string mark = "--";
    const auto [from, to] = selected_lines(e);
    bool all = true, any = false;
    std::size_t column = npos;  // the marks go below each other
    for (std::size_t at = from; at <= to; at = line_end(e.text, at) + 1) {
        const std::string_view line = std::string_view(e.text).substr(at, line_end(e.text, at) - at);
        const std::size_t indent = leading(line).size();
        if (indent == line.size()) continue;
        any = true;
        column = std::min(column, indent);
        all &= line.substr(indent).starts_with(mark);
    }
    if (!any) return e;
    return change_lines(e, [&](std::string_view line, std::size_t& at) {
        std::string out(line);
        const std::size_t indent = leading(line).size();
        if (indent == line.size()) return out;
        at = all ? indent : column;
        if (all) out.erase(at, mark.size() + (line.substr(at + mark.size()).starts_with(' ') ? 1 : 0));
        else out.insert(at, mark + " ");
        return out;
    });
}

std::size_t find(std::string_view text, std::string_view what, std::size_t from, bool backwards) {
    if (what.empty() || what.size() > text.size()) return npos;
    const auto matches = [&](std::size_t at) {
        return std::equal(what.begin(), what.end(), text.begin() + static_cast<std::ptrdiff_t>(at),
                          [](unsigned char a, unsigned char b) { return std::tolower(a) == std::tolower(b); });
    };
    const std::size_t count = text.size() - what.size() + 1;
    if (from > count) from = count;
    for (std::size_t i = 0; i < count; ++i) {
        const std::size_t at = backwards ? (from + count - 1 - i) % count : (from + i) % count;
        if (matches(at)) return at;
    }
    return npos;
}

std::size_t word_end(std::string_view text, std::size_t at) {
    while (at < text.size() && letter(text[at])) ++at;
    return at;
}

std::vector<std::size_t> line_starts(std::string_view text) {
    std::vector<std::size_t> out{0};
    for (std::size_t at = text.find('\n'); at != npos; at = text.find('\n', at + 1)) out.push_back(at + 1);
    return out;
}

std::size_t line_at(const std::vector<std::size_t>& starts, std::size_t position) {
    return static_cast<std::size_t>(std::upper_bound(starts.begin(), starts.end(), position) - starts.begin()) - 1;
}

int error_line(const std::string& error, const std::string& file) {
    for (std::size_t at = error.find(file + ":"); at != error.npos; at = error.find(file + ":", at + 1))
        if (const int line = std::atoi(error.c_str() + at + file.size() + 1); line > 0) return line;
    return 0;
}

}  // namespace lens::code
