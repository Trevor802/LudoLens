#include "agent/code_complete.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <set>

#include "agent/code_text.h"
#include "agent/lua_docs.h"
#include "common/language.h"
#include "script/files.h"

namespace lens::code {
namespace {

using EK = Expr::Kind;
constexpr std::size_t kLongest = 400000;  // of the text before the cursor, what is read

struct Token {
    enum class Type { Word, Keyword, Text, Number, Sign } type;
    std::size_t begin, end;
    std::string_view text;
    bool is(std::string_view s) const { return text == s && type != Type::Text; }
};
using T = Token::Type;

bool letter(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || static_cast<unsigned char>(c) >= 0x80; }
bool digit(char c) { return c >= '0' && c <= '9'; }

std::vector<Token> tokens_of(std::string_view s, const std::vector<Span>& spans) {
    std::vector<Token> out;
    const auto add = [&](T type, std::size_t a, std::size_t b) { out.push_back({type, a, b, s.substr(a, b - a)}); };
    const auto plain = [&](std::size_t a, std::size_t b) {
        while (a < b) {
            if (std::isspace(static_cast<unsigned char>(s[a]))) {
                ++a;
                continue;
            }
            std::size_t e = a + 1;
            if (letter(s[a])) while (e < b && letter(s[e])) ++e;
            else if (const auto two = s.substr(a, std::min<std::size_t>(2, b - a)); two == ".." || two == "==" || two == "~=" || two == "<=" || two == ">=" || two == "::") ++e;
            add(letter(s[a]) ? T::Word : T::Sign, a, e);
            a = e;
        }
    };
    std::size_t at = 0;
    for (const Span& span : spans) {
        plain(at, span.begin);
        at = span.end;
        if (span.kind == Kind::Comment) continue;
        add(span.kind == Kind::Keyword ? T::Keyword : span.kind == Kind::Text ? T::Text : span.kind == Kind::Number ? T::Number : T::Word, span.begin, span.end);
    }
    plain(at, s.size());
    return out;
}

std::string unquoted(std::string_view s) {
    if (s.size() >= 2 && (s[0] == '"' || s[0] == '\'')) return std::string(s.substr(1, s.size() - 2));
    const std::size_t open = s.find('[', 1);
    return open == s.npos || s.size() < 2 * (open + 1) ? std::string() : std::string(s.substr(open + 1, s.size() - 2 * (open + 1)));
}

bool opens(const Token& t) { return t.is("(") || t.is("[") || t.is("{"); }
bool closes(const Token& t) { return t.is(")") || t.is("]") || t.is("}"); }

// Follows variables through the text. Guesses from what is written, so it is content with the most likely answer.
class Reader {
public:
    explicit Reader(std::vector<Token> tokens) : t_(std::move(tokens)) {}
    const std::vector<Token>& tokens() const { return t_; }

    // The value that ends right before token `end`, such as `a.b(c)[1]`.
    Expr before(std::size_t end) {
        std::size_t next = 0;
        const std::size_t begin = begin_of(end);
        return begin == end ? Expr{} : read(begin, end, next, 0);
    }

    // The call around token `end`, if there is one: the index of its parenthesis, or npos.
    std::size_t call_around(std::size_t end, int& argument) const {
        argument = 0;
        int depth = 0, blocks = 0;
        for (std::size_t i = end; i-- > 0;) {
            const Token& t = t_[i];
            if (closes(t)) ++depth;
            else if (depth) depth -= opens(t);
            else if (t.is("end") || t.is("until")) ++blocks;
            else if (t.is("function") || t.is("if") || t.is("do") || t.is("repeat")) {
                if (!blocks) return std::string::npos;
                --blocks;
            } else if (blocks) continue;
            else if (t.is("(")) return begin_of(i) != i ? i : std::string::npos;
            else if (t.is("{") || t.is("[")) argument = 0;
            else if (t.is(",")) ++argument;
            else if (t.type == T::Keyword && !t.is("and") && !t.is("or") && !t.is("not")) return std::string::npos;
        }
        return std::string::npos;
    }

private:
    std::size_t opening(std::size_t close) const {
        int depth = 0;
        for (std::size_t i = close + 1; i-- > 0;) {
            if (closes(t_[i])) ++depth;
            else if (opens(t_[i]) && !--depth) return i;
        }
        return std::string::npos;
    }
    std::size_t closing(std::size_t open, std::size_t limit) const {
        int depth = 0;
        for (std::size_t i = open; i < limit; ++i) {
            if (opens(t_[i])) ++depth;
            else if (closes(t_[i]) && !--depth) return i;
        }
        return limit;
    }
    std::size_t begin_of(std::size_t end) const {
        std::size_t at = end;
        while (at > 0) {
            const Token& last = t_[at - 1];
            if (last.is(")") || last.is("]")) {
                const std::size_t open = opening(at - 1);
                if (open == std::string::npos) return end;
                const bool more = open > 0 && (t_[open - 1].type == T::Word || t_[open - 1].is(")") || t_[open - 1].is("]"));
                at = open;
                if (!more) return last.is(")") ? at : end;
            } else if (last.type == T::Word) {
                --at;
                if (!at || !(t_[at - 1].is(".") || t_[at - 1].is(":"))) return at;
                if (--at == 0) return end;
                if (!(t_[at - 1].type == T::Word || t_[at - 1].is(")") || t_[at - 1].is("]"))) return end;
            } else return end;
        }
        return at;
    }

    Expr read(std::size_t at, std::size_t limit, std::size_t& next, int depth) {
        Expr e;
        next = at;
        if (at >= limit || depth > 12 || ++steps_ > 3000) return e;
        const Token& first = t_[at];
        if (first.is("(")) {
            const std::size_t close = closing(at, limit);
            std::size_t inner = 0;
            e = read(at + 1, close, inner, depth + 1);
            next = close + 1;
        } else if (first.is("{")) {
            next = closing(at, limit) + 1;
            return e;
        } else if (first.is("function") && at + 1 < limit && t_[at + 1].is("(")) {
            e.kind = EK::Function;
            e.text = params_at(at + 1);
            next = end_of_function(at, limit);
            return e;
        } else if (first.type == T::Text) {
            e.kind = EK::Text;
            e.text = unquoted(first.text);
            next = at + 1;
            return e;
        } else if (first.type == T::Word) {
            e = resolve(first.text, at, depth + 1);
            next = at + 1;
        } else return e;
        while (next < limit) {
            const Token& t = t_[next];
            Expr more;
            if ((t.is(".") || t.is(":")) && next + 1 < limit && t_[next + 1].type == T::Word) {
                more.kind = EK::Member;
                more.text = t_[next + 1].text;
                more.parts.push_back(std::move(e));
                next += 2;
            } else if (t.is("(") || t.type == T::Text) {
                more.kind = EK::Call;
                more.parts.push_back(std::move(e));
                const std::size_t close = t.is("(") ? closing(next, limit) : next + 1;
                for (std::size_t i = t.is("(") ? next + 1 : next, n = 0; i < close && n < 3; ++n) {
                    std::size_t after = i;
                    more.parts.push_back(read(i, close, after, depth + 1));
                    i = comma(std::max(after, i), close);
                }
                next = t.is("(") ? close + 1 : close;
            } else if (t.is("[")) {
                more.kind = EK::Index;
                if (next + 2 < limit && t_[next + 1].type == T::Text && t_[next + 2].is("]")) {  // a['b'] is a.b
                    more.kind = EK::Member;
                    more.text = unquoted(t_[next + 1].text);
                } else if (next + 1 < limit && t_[next + 1].type == T::Number) more.number = std::atoi(std::string(t_[next + 1].text).c_str());
                more.parts.push_back(std::move(e));
                next = closing(next, limit) + 1;
            } else break;
            e = std::move(more);
        }
        next = std::min(next, limit);
        // The result of `a + b` is no object. `a or b` is mostly the same kind of thing as `a`.
        if (next < limit) {
            const Token& t = t_[next];
            if (t.is("or") && e.kind == EK::Unknown) return read(next + 1, limit, next, depth + 1);
            if (t.is("and")) return read(next + 1, limit, next, depth + 1);
            if (t.type == T::Sign && !t.is(",") && !t.is(";") && !t.is("=") && !closes(t) && !opens(t) && !t.is("::")) return {};
        }
        return e;
    }

    std::size_t comma(std::size_t at, std::size_t limit) const {
        for (; at < limit; ++at) {
            if (opens(t_[at])) at = closing(at, limit);
            else if (t_[at].is("function")) at = end_of_function(at, limit) - 1;
            else if (t_[at].is(",")) return at + 1;
        }
        return limit;
    }
    std::size_t end_of_function(std::size_t at, std::size_t limit) const {
        int blocks = 0;
        for (; at < limit; ++at) {
            const Token& t = t_[at];
            if (t.is("function") || t.is("if") || t.is("do") || t.is("repeat")) ++blocks;
            else if ((t.is("end") || t.is("until")) && !--blocks) return at + 1;
        }
        return limit;
    }
    std::string params_at(std::size_t open) const {
        std::string out;
        for (std::size_t i = open + 1; i < t_.size() && !t_[i].is(")"); ++i) out += t_[i].is(",") ? ", " : std::string(t_[i].text);
        return out;
    }
    // Where `name` is among the names from `at` on, or -1. `after` is behind the last one.
    int position(std::string_view name, std::size_t at, std::size_t& after) const {
        int found = -1;
        for (int n = 0; at < t_.size() && (t_[at].type == T::Word || t_[at].is("...")); ++n) {
            if (found < 0 && t_[at].text == name) found = n;
            ++at;
            if (at >= t_.size() || !t_[at].is(",")) break;
            ++at;
        }
        after = at;
        return found;
    }

    Expr plain(std::string_view name) const {
        Expr e;
        e.kind = EK::Name;
        e.text = name;
        return e;
    }

    // What was put into the variable `name` before token `at`. Later assignments count more than the declaration.
    Expr resolve(std::string_view name, std::size_t at, int depth) {
        Expr assigned;
        if (depth > 10) return assigned;
        const auto value = [&](std::size_t from, int which) {
            for (int n = 0; from < at; ++n) {
                std::size_t next = from;
                Expr e = read(from, at, next, depth + 1);
                if (n == which) return e;
                if (next >= at || !t_[next].is(",")) break;
                from = next + 1;
            }
            return Expr{};
        };
        int blocks = 0;
        bool closed_loop = false;
        for (std::size_t i = at; i-- > 0;) {
            if (++steps_ > 200000) return {};
            const Token& t = t_[i];
            std::size_t after = 0;
            if (t.is("end") || t.is("until")) ++blocks;
            else if (t.is("do") || t.is("repeat") || t.is("if")) {
                if (t.is("do")) closed_loop = blocks > 0;
                if (blocks) --blocks;
            } else if (t.is("for")) {
                const int which = position(name, i + 1, after);
                if (which < 0 || closed_loop || after >= t_.size() || !t_[after].is("in")) continue;
                if (which == 0) return {};
                // for i, x in pairs(list)
                std::size_t next = 0;
                const Expr list = read(after + 1, at, next, depth + 1);
                if (which == 1 && list.kind == EK::Call && list.parts.size() > 1 && list.parts[0].kind == EK::Name && (list.parts[0].text == "pairs" || list.parts[0].text == "ipairs")) {
                    Expr e;
                    e.kind = EK::Each;
                    e.parts.push_back(list.parts[1]);
                    return e;
                }
                return {};
            } else if (t.is("function")) {
                const bool closed = blocks > 0;
                if (blocks) --blocks;
                std::size_t open = i + 1;
                while (open < at && !t_[open].is("(")) ++open;
                if (open == i + 2 && t_[i + 1].text == name && !(closed && i && t_[i - 1].is("local") && blocks)) {  // function name(...)
                    Expr e;
                    e.kind = EK::Function;
                    e.text = params_at(open);
                    return assigned.kind != EK::Unknown ? assigned : e;
                }
                if (closed || open >= at) continue;
                if (const int which = position(name, open + 1, after); which >= 0) {
                    int argument = 0;
                    const std::size_t call = call_around(i, argument);
                    if (open != i + 1 || call == std::string::npos) return {};
                    Expr e;
                    e.kind = EK::Argument;
                    e.number = which;
                    Expr outer;
                    outer.kind = EK::Call;
                    std::size_t next = 0;
                    outer.parts.push_back(read(begin_of(call), call, next, depth + 1));
                    for (std::size_t a = call + 1; a < i && outer.parts.size() < 4;) {
                        outer.parts.push_back(read(a, i, next, depth + 1));
                        a = comma(std::max(next, a), i);
                    }
                    e.parts.push_back(std::move(outer));
                    return e;
                }
            } else if (t.is("local") && !blocks) {
                const int which = position(name, i + 1, after);
                if (which < 0 || after > at) continue;
                if (assigned.kind != EK::Unknown) return assigned;
                return after < at && t_[after].is("=") ? value(after + 1, which) : Expr{};
            } else if (t.type == T::Word && t.text == name && i + 1 < at && t_[i + 1].is("=") && assigned.kind == EK::Unknown) {
                const bool alone = i == 0 || !(t_[i - 1].is(".") || t_[i - 1].is(":") || t_[i - 1].is(",") || t_[i - 1].is("{") || t_[i - 1].is("local"));
                if (alone) assigned = value(i + 2, 0);
            }
        }
        return assigned.kind != EK::Unknown ? assigned : plain(name);
    }

    std::vector<Token> t_;
    int steps_ = 0;
};

// The names that the script itself gives to things.
std::vector<std::string> own_names(const std::vector<Token>& t) {
    std::set<std::string> out;
    for (std::size_t i = 0; i < t.size(); ++i) {
        const bool list = t[i].is("local") || t[i].is("for");
        std::size_t at = i + 1;
        if (t[i].is("function")) {
            if (at + 1 < t.size() && t[at].type == T::Word && t[at + 1].is("(")) out.emplace(t[at].text);
            while (at < t.size() && !t[at].is("(")) ++at;
            ++at;
        } else if (!list) {
            if (t[i].type == T::Word && at < t.size() && t[at].is("=") && (i == 0 || !(t[i - 1].is(".") || t[i - 1].is("{") || t[i - 1].is(",") || t[i - 1].is(":")))) out.emplace(t[i].text);
            continue;
        }
        for (; at < t.size() && t[at].type == T::Word; at += 2) {
            out.emplace(t[at].text);
            if (at + 1 >= t.size() || !t[at + 1].is(",")) break;
        }
    }
    return {out.begin(), out.end()};
}

}  // namespace

std::string Expr::key() const {
    std::string out = std::to_string(static_cast<int>(kind)) + ":" + text + "#" + std::to_string(number) + "(";
    for (const auto& p : parts) out += p.key() + ",";
    return out + ")";
}
std::string Query::key() const { return std::to_string(static_cast<int>(what)) + dot + of.key(); }
std::string Query::call_key() const { return called ? callee.key() : std::string(); }

Query look(std::string_view text, std::size_t cursor) {
    Query q;
    cursor = std::min(cursor, text.size());
    std::size_t from = 0;
    if (cursor > kLongest) from = std::min(text.find('\n', cursor - kLongest), cursor);
    const std::string_view s = text.substr(from, cursor - from);
    std::vector<Span> spans = highlight(s);
    q.begin = cursor;

    // Within a comment there is nothing to say. An open text ends at the cursor.
    bool in_text = false;
    std::size_t text_begin = 0;
    if (!spans.empty() && spans.back().end == s.size()) {
        const Span last = spans.back();
        const std::string_view body = s.substr(last.begin);
        if (last.kind == Kind::Comment) return q;
        if (last.kind == Kind::Text) {
            if (body[0] == '[') return q;
            std::size_t i = 1;
            while (i < body.size() && body[i] != body[0]) i += body[i] == '\\' ? 2 : 1;
            in_text = i >= body.size();
            if (!in_text) return q;
            text_begin = last.begin + 1;
            q.quote = body[0];
            spans.pop_back();
        }
    }
    const std::string_view code = in_text ? s.substr(0, text_begin - 1) : s;
    Reader reader(tokens_of(code, spans));
    const auto& t = reader.tokens();
    std::size_t end = t.size();
    const bool word = !in_text && end && (t[end - 1].type == T::Word || t[end - 1].type == T::Keyword) && t[end - 1].end == s.size();
    if (!in_text && end && t[end - 1].type == T::Number && t[end - 1].end == s.size()) return q;
    if (word) --end;

    int argument = 0;
    if (const std::size_t open = reader.call_around(end, argument); open != std::string::npos) {
        q.called = true;
        q.argument = argument;
        q.callee = reader.before(open);
    }
    if (in_text) {
        q.begin = from + text_begin;
        q.typed = s.substr(text_begin);
        const bool lens = q.called && q.callee.kind == EK::Member && q.callee.parts[0].kind == EK::Name && q.callee.parts[0].text == "Lens";
        // The text itself has to be the argument, not a part of it.
        const bool whole = !t.empty() && (t.back().is("(") || t.back().is(","));
        if (!whole) return q;
        if (lens && q.callee.text == "class" && argument == 0) q.what = Query::What::Class;
        else if (lens && q.callee.text == "hook" && argument == 1) {
            q.what = Query::What::Hook;
            q.of = reader.before(end - 1);
        } else if (q.called && q.callee.kind == EK::Name && q.callee.text == "require") q.what = Query::What::Module;
        return q;
    }
    if (word) {
        q.begin = from + t[end].begin;
        q.typed = t[end].text;
    }
    if (end && (t[end - 1].is(".") || t[end - 1].is(":"))) {
        q.what = Query::What::Member;
        q.dot = t[end - 1].text[0];
        q.of = reader.before(end - 1);
        // For tables of the script: what it uses elsewhere behind the same name.
        if (end >= 2 && t[end - 2].type == T::Word) {
            std::set<std::string> used;
            for (std::size_t i = 0; i + 2 < end - 1; ++i)
                if (t[i].text == t[end - 2].text && t[i].type == T::Word && t[i + 1].is(".") && t[i + 2].type == T::Word) used.emplace(t[i + 2].text);
            q.names = {used.begin(), used.end()};
        }
        return q;
    }
    // A new name is being made up here.
    if (end && (t[end - 1].is("local") || t[end - 1].is("function") || t[end - 1].is("for") || t[end - 1].is("goto") || t[end - 1].is("::"))) {
        if (!t[end - 1].is("function") && !(t[end - 1].is("local") && q.typed.starts_with("fu"))) return q;
    }
    if (!word) return q;
    q.what = Query::What::Word;
    std::vector<Token> others(t.begin(), t.end() - 1);
    q.names = own_names(others);
    // Functions further down can be used as well.
    if (cursor < text.size() && text.size() - cursor < kLongest) {
        const std::string_view rest = text.substr(cursor);
        const auto below = own_names(tokens_of(rest, highlight(rest)));
        for (const auto& n : below)
            if (std::find(q.names.begin(), q.names.end(), n) == q.names.end()) q.names.push_back(n);
    }
    return q;
}

// ---- choosing ----

std::vector<int> choose(const std::vector<Item>& items, const std::string& typed, std::size_t limit) {
    std::vector<std::pair<int, int>> found;
    for (int i = 0; i < static_cast<int>(items.size()); ++i) {
        const std::string& label = items[static_cast<std::size_t>(i)].label;
        int rank = typed.empty() ? 0 : match_rank(label, typed);
        if (items[static_cast<std::size_t>(i)].kind == Item::Kind::Class && !typed.empty()) {
            const std::size_t dot = label.rfind('.');
            if (dot != label.npos && typed.find('.') == typed.npos) {
                const int name = match_rank(std::string_view(label).substr(dot + 1), typed);
                rank = name >= 0 ? name : rank >= 0 ? 4 : -1;
            }
        }
        if (rank < 0) continue;
        if (rank < 3 && !typed.empty() && label.find(typed) == label.npos) rank = rank * 2 + 1;  // the same case comes first
        else rank *= 2;
        found.emplace_back(rank, i);
    }
    const auto less = [&](const auto& a, const auto& b) {
        if (a.first != b.first) return a.first < b.first;
        const Item &x = items[static_cast<std::size_t>(a.second)], &y = items[static_cast<std::size_t>(b.second)];
        if (x.kind == Item::Kind::Class && !typed.empty() && x.label.size() != y.label.size()) return x.label.size() < y.label.size();
        return a.second < b.second;
    };
    const std::size_t keep = std::min(limit, found.size());
    std::partial_sort(found.begin(), found.begin() + static_cast<std::ptrdiff_t>(keep), found.end(), less);
    std::vector<int> out;
    for (std::size_t i = 0; i < keep; ++i) out.push_back(found[i].second);
    return out;
}

std::pair<std::string, std::size_t> insertion(const Item& item, const Query& q, char next) {
    std::string out = item.insert.empty() ? item.label : item.insert;
    if (q.quote) {
        if (next != q.quote) out += q.quote;
        return {out, 0};
    }
    if (!item.call || next == '(') return {out, 0};
    return {out + "()", item.arguments ? 1 : 0};
}

std::string short_type(std::string_view type) {
    std::string out;
    std::size_t word = 0;
    for (const char c : type) {
        if (c == '.' || c == '+' || c == '/') out.resize(word);
        else {
            out += c;
            if (!letter(c) && c != '`') word = out.size();
        }
    }
    return out;
}

// ---- asking the game ----

namespace {

bool is_nothing(const std::string& type) { return type.empty() || type == "System.Void" || type == "void"; }

std::string list_of(const MethodInfo& m, bool names) {
    std::string out;
    for (const auto& p : m.params) {
        if (p.pass == ParamInfo::Out) continue;
        out += (out.empty() ? "" : ", ") + short_type(p.type) + (names && !p.name.empty() ? " " + p.name : "");
    }
    return out;
}
std::string given_back(const MethodInfo& m) {
    std::string out = is_nothing(m.return_type) ? "" : short_type(m.return_type);
    for (const auto& p : m.params)
        if (p.pass == ParamInfo::Out || p.pass == ParamInfo::Ref) out += (out.empty() ? "" : ", ") + short_type(p.type.ends_with("&") ? p.type.substr(0, p.type.size() - 1) : p.type) + (p.name.empty() ? "" : " " + p.name);
    return out;
}
bool accessor(const MethodInfo& m, const char* prefix, std::size_t params) { return m.name.starts_with(prefix) && m.params.size() == params; }

Item from(const Doc& d) {
    Item i;
    i.kind = d.params ? Item::Kind::Function : Item::Kind::Field;
    i.label = d.name;
    i.detail = d.params ? "(" + std::string(d.params) + ")" : "";
    i.doc = tr(d.english, d.chinese);
    // onEnable and onDisable are written, not called.
    i.call = d.params && !std::string_view(d.name).starts_with("onEn") && !std::string_view(d.name).starts_with("onDis");
    i.arguments = d.params && *d.params;
    return i;
}

std::vector<std::string> split(const std::string& list) {
    std::vector<std::string> out;
    for (std::size_t at = 0; at < list.size();) {
        const std::size_t end = std::min(list.find(", ", at), list.size());
        out.push_back(list.substr(at, end - at));
        at = end + 2;
    }
    return out;
}

}  // namespace

std::vector<Item> words(const Query& q) {
    std::vector<Item> out;
    const auto add = [&](Item::Kind kind, const std::string& label) { out.emplace_back().kind = kind, out.back().label = label; };
    for (const auto& name : q.names) add(Item::Kind::Name, name);
    for (const Doc& d : docs())
        if (!*d.owner && std::find(q.names.begin(), q.names.end(), d.name) == q.names.end()) out.push_back(from(d));
    for (const char* word : {"and", "break", "do", "else", "elseif", "end", "false", "for", "function", "goto", "if", "in", "local", "nil", "not", "or", "repeat", "return", "then", "true", "until", "while"})
        add(Item::Kind::Keyword, word);
    return out;
}

Completer::Type Completer::from_name(const std::string& type) {
    std::string name = type;
    while (!name.empty() && (name.back() == '&' || name.back() == '*' || name.back() == ' ')) name.pop_back();
    static const std::set<std::string, std::less<>> plain{"System.Void", "System.Boolean", "System.Char", "System.SByte", "System.Byte", "System.Int16", "System.UInt16", "System.Int32", "System.UInt32",
                                                          "System.Int64", "System.UInt64", "System.Single", "System.Double", "System.IntPtr", "System.UIntPtr", "void", "bool", "int8", "int16", "int32",
                                                          "int64", "uint8", "uint16", "uint32", "uint64", "float", "double"};
    if (name.empty() || plain.contains(name)) return {};
    if (name == "System.String" || name == "String" || name == "Name" || name == "Text") return {Type::Kind::Table, "string", ""};
    return {Type::Kind::Object, name, ""};
}

// Of an array or list, by the name of its type.
Completer::Type Completer::element(const std::string& type) {
    if (type.ends_with("[]")) return from_name(type.substr(0, type.size() - 2));
    const std::size_t open = type.find('<');
    if (open == type.npos || !type.ends_with(">")) return {};
    const std::string outer = short_type(type.substr(0, open)), inner = type.substr(open + 1, type.size() - open - 2);
    if (inner.find(',') != inner.npos && outer != "Array") return {};
    return from_name(inner);
}

std::shared_ptr<const Completer::Members> Completer::members(const std::string& name) {
    if (const auto it = known_.find(name); it != known_.end()) return it->second;
    auto all = std::make_shared<Members>();
    known_[name] = all;
    std::string wanted = name;
    if (const std::size_t open = name.find('<'); open != name.npos && !name.ends_with("[]")) {  // List<Int32> is found as List`1
        const std::string inner = name.substr(open);
        int depth = 0, count = 1;
        for (const char c : inner) depth += c == '<' ? 1 : c == '>' ? -1 : 0, count += c == ',' && depth == 1;
        wanted = name.substr(0, open);
        if (wanted.find('`') == wanted.npos) wanted += "`" + std::to_string(count);
    }
    const ClassInfo cls = rt_.find_class(wanted);
    if (!cls.handle) return all;
    const auto parent = rt_.parent_of();
    std::set<std::string> seen;
    int levels = 0;
    for (Handle c = cls.handle; c && levels < 50; ++levels, c = rt_.left_out(c) ? nullptr : parent(c)) {
        const ClassInfo info = rt_.class_info(c);
        const std::string full = info.full_name();
        if (full == "System.ValueType" || full == "System.Enum") {
            all->value = true;
            break;
        }
        for (auto& f : rt_.fields(info))
            if (seen.insert(f.name).second) all->fields.push_back(std::move(f));
        auto methods = rt_.methods(info);
        for (auto& m : rt_.left_out_methods(info)) methods.push_back(std::move(m));
        for (auto& m : methods) {
            if (levels && (m.name == ".ctor" || m.name == ".cctor")) continue;
            auto& list = all->methods[m.name];
            // An override hides the method it replaces.
            const auto same = [&](const MethodInfo& x) {
                return std::equal(x.params.begin(), x.params.end(), m.params.begin(), m.params.end(), [](const ParamInfo& a, const ParamInfo& b) { return a.type == b.type; });
            };
            if (std::none_of(list.begin(), list.end(), same)) list.push_back(std::move(m));
        }
    }
    return all;
}

const MethodInfo* Completer::method(const std::string& cls, const std::string& name) {
    const std::size_t open = name.find('(');
    const auto all = members(cls);  // stays in known_
    const auto it = all->methods.find(name.substr(0, open));
    if (it == all->methods.end() || it->second.empty()) return nullptr;
    if (open != name.npos)
        for (const auto& m : it->second) {
            std::string types;
            for (const auto& p : m.params) types += (types.empty() ? "" : ",") + short_type(p.type);
            std::string given = short_type(name.substr(open + 1, name.size() - open - 2));
            std::erase(given, ' ');
            if (types == given) return &m;
        }
    return &it->second.front();
}

Completer::Type Completer::member(const Type& of, const std::string& name, const Expr* call, int depth) {
    if (of.kind == Type::Kind::Table) {
        const Doc* d = doc(of.name, name, engine());
        return d && *d->gives ? Type{Type::Kind::Table, d->gives, ""} : Type{};
    }
    if (of.kind != Type::Kind::Class && of.kind != Type::Kind::Object) return {};
    const auto all = members(of.name);
    if (call) {
        const MethodInfo* m = method(of.name, name);
        if (!m) return {};
        // GetComponent(Lens.typeof(X)) gives an X.
        const std::string gives = short_type(m->return_type);
        if (call->parts.size() > 1 && (gives == "Component" || gives == "Object" || gives == "ActorComponent" || gives == "Actor")) {
            const Expr& a = call->parts[1];
            if (a.kind == EK::Call && a.parts.size() > 1 && a.parts[0].kind == EK::Member && a.parts[0].text == "typeof")
                if (const Type t = type_of(a.parts[1], depth + 1); t.kind == Type::Kind::Class) return {Type::Kind::Object, t.name, ""};
        }
        return is_nothing(m->return_type) ? Type{} : from_name(m->return_type);
    }
    for (const auto& f : all->fields)
        if (f.name == name) return from_name(f.type);
    const auto it = all->methods.find("get_" + name);
    return it == all->methods.end() || it->second.empty() ? Type{} : from_name(it->second.front().return_type);
}

Completer::Type Completer::type_of(const Expr& e, int depth) {
    using K = Type::Kind;
    if (depth > 20) return {};
    switch (e.kind) {
        case EK::Name: {
            const Doc* d = doc("", e.text, engine());
            return d && !d->params && *d->gives ? Type{K::Table, d->gives, ""} : Type{};
        }
        case EK::Text: return {K::Table, "string", ""};
        case EK::Member: {
            const Expr& of = e.parts[0];
            // What a handler of Lens.hook gets.
            if (of.kind == EK::Argument && of.number == 0 && type_of(of, depth + 1).name == "call") {
                const Expr& hook = of.parts[0];
                const Type cls = hook.parts.size() > 1 ? type_of(hook.parts[1], depth + 1) : Type{};
                if (cls.kind != K::Class) return {};
                const std::string name = hook.parts.size() > 2 && hook.parts[2].kind == EK::Text ? hook.parts[2].text : "";
                if (e.text == "self") return {K::Object, cls.name, ""};
                if (e.text == "args") return {K::Arguments, cls.name, name};
                const MethodInfo* m = e.text == "result" ? method(cls.name, name) : nullptr;
                return m ? from_name(m->return_type) : Type{};
            }
            const Type t = type_of(of, depth + 1);
            if (t.kind == K::Table && t.name == "hit" && e.text == "object") return {K::Object, rt_.features().actors ? "Engine.Actor" : "UnityEngine.GameObject", ""};
            if (t.kind == K::Table && t.name == "hit" && e.text == "component") return {K::Object, rt_.features().actors ? "Engine.PrimitiveComponent" : "UnityEngine.Component", ""};
            return member(t, e.text, nullptr, depth);
        }
        case EK::Index:
        case EK::Each: {
            const Type t = type_of(e.parts[0], depth + 1);
            if (t.kind == K::List) return {K::Object, t.name, ""};
            if (t.kind == K::Object) return element(t.name);
            if (t.kind == K::Arguments && e.kind == EK::Index)
                if (const MethodInfo* m = method(t.name, t.method); m && e.number > 0 && e.number <= static_cast<int>(m->params.size()))
                    return from_name(m->params[static_cast<std::size_t>(e.number) - 1].type);
            return {};
        }
        case EK::Call: {
            const Expr& f = e.parts[0];
            const Expr* first = e.parts.size() > 1 ? &e.parts[1] : nullptr;
            if (f.kind == EK::Name) {
                if (f.text == "require" && first && first->kind == EK::Text) return {K::Module, first->text, ""};
                const Doc* d = doc("", f.text, engine());
                return d && *d->gives ? Type{K::Table, d->gives, ""} : Type{};
            }
            if (f.kind == EK::Member && f.parts[0].kind == EK::Name && f.parts[0].text == "Lens") {
                if (f.text == "class") return first && first->kind == EK::Text ? Type{K::Class, first->text, ""} : Type{};
                if (!first && f.text != "pick") return {};
                if (f.text == "instances" || f.text == "classof") {
                    const Type t = type_of(*first, depth + 1);
                    if (f.text == "instances") return t.kind == K::Class ? Type{K::List, t.name, ""} : Type{};
                    return t.kind == K::Object ? Type{K::Class, t.name, ""} : Type{};
                }
                if (f.text == "typeof") return {K::Object, rt_.features().actors ? "CoreUObject.Class" : "System.Type", ""};
            }
            if (f.kind == EK::Member) return member(type_of(f.parts[0], depth + 1), f.text, &e, depth);
            const Type t = type_of(f, depth + 1);  // Class(...) makes an object
            return t.kind == K::Class ? Type{K::Object, t.name, ""} : Type{};
        }
        case EK::Argument: {
            const Expr& f = e.parts[0].parts[0];
            if (e.number || f.kind != EK::Member || f.parts[0].kind != EK::Name || f.parts[0].text != "Lens") return {};
            if (f.text == "hook") return {K::Table, "call", ""};
            if (f.text == "onKey" || f.text == "onClick") return {K::Table, "hit", ""};
            return {};
        }
        default: return {};
    }
}

// What a module of scripts\lib or of a mod offers, from its text: the functions of the table that it returns at the end.
std::vector<Completer::Export> Completer::exports(const std::string& module) const {
    std::string source;
    std::string path = module;
    std::replace(path.begin(), path.end(), '.', '/');
    for (const auto& folder : folders_)
        if (script::read_file(folder / script::from_utf8(path + ".lua"), source)) break;
    std::vector<Export> out;
    const std::size_t last = source.rfind("\nreturn ");
    if (last == source.npos) return out;
    std::size_t end = last + 8;
    while (end < source.size() && letter(source[end])) ++end;
    const std::string table = source.substr(last + 8, end - last - 8);
    if (table.empty()) return out;
    std::string comment;
    for (std::size_t at = 0; at < source.size();) {
        const std::size_t stop = std::min(source.find('\n', at), source.size());
        std::string line = source.substr(at, stop - at);
        at = stop + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.starts_with("--")) {
            const std::string more = line.substr(std::min(line.find_first_not_of("- "), line.size()));
            comment += (comment.empty() || more.empty() ? "" : " ") + more;
            continue;
        }
        std::string rest;
        Export e;
        if (line.starts_with("function " + table + ".") || line.starts_with("function " + table + ":")) rest = line.substr(10 + table.size()), e.function = true;
        else if (line.starts_with(table + ".")) rest = line.substr(table.size() + 1);
        std::size_t name = 0;
        while (name < rest.size() && letter(rest[name])) ++name;
        const std::size_t assigned = rest.find("= function(");
        if (!e.function && assigned != rest.npos) e.function = true;
        if (name && (e.function || rest.find_first_not_of(" ", name) == rest.find('='))) {
            e.name = rest.substr(0, name);
            if (e.function) {
                const std::size_t open = rest.find('('), close = rest.find(')', open);
                if (close != rest.npos) e.params = rest.substr(open + 1, close - open - 1);
            }
            e.doc = comment.size() > 300 ? "" : comment;  // a long one is about the whole file
            if (std::none_of(out.begin(), out.end(), [&](const Export& x) { return x.name == e.name; })) out.push_back(std::move(e));
        }
        comment.clear();
    }
    return out;
}

std::vector<Item> Completer::items(const Query& q, const std::vector<std::filesystem::path>& folders) {
    using W = Query::What;
    folders_ = folders;
    known_.clear();
    std::vector<Item> out;
    const auto add = [&](Item::Kind kind, std::string label, std::string detail = {}) -> Item& {
        Item i;
        i.kind = kind;
        i.label = std::move(label);
        i.detail = std::move(detail);
        out.push_back(std::move(i));
        return out.back();
    };
    const auto sort = [&] {
        std::sort(out.begin(), out.end(), [](const Item& a, const Item& b) { return _stricmp(a.label.c_str(), b.label.c_str()) < 0; });
    };
    if (q.what == W::Class) {
        const auto classes = rt_.classes();
        out.reserve(classes.size());
        for (const auto& c : classes)
            if (!c.name.starts_with('<') && c.handle) add(Item::Kind::Class, c.full_name(), c.image);
        sort();
        out.erase(std::unique(out.begin(), out.end(), [](const Item& a, const Item& b) { return a.label == b.label; }), out.end());
    } else if (q.what == W::Module) {
        std::set<std::string> seen;
        for (const auto& folder : folders) {
            std::error_code error;
            for (const auto& entry : std::filesystem::directory_iterator(folder, error)) {
                if (entry.path().extension() != ".lua" || entry.path().filename() == "main.lua") continue;
                const std::string name = script::utf8(entry.path().stem());
                // The modules in the shared folder say in their names if they are for one engine. What a mod brings along is its own business.
                const bool shared = &folder == &folders.back(), unity = name.starts_with("unity-") || name == "fmod-sounds", unreal = name.starts_with("unreal-");
                if (shared && (engine() == Engine::Unreal ? unity : unreal)) continue;
                if (seen.insert(name).second) add(Item::Kind::Module, name);
            }
        }
        sort();
    } else if (q.what == W::Hook) {
        const Type t = type_of(q.of);
        if (t.kind != Type::Kind::Class) return out;
        const auto all = members(t.name);
        for (const auto& [name, list] : all->methods)
            for (const auto& m : list) {
                if (!m.has_code) continue;
                std::string types;
                for (const auto& p : m.params) types += (types.empty() ? "" : ",") + short_type(p.type);
                Item& i = add(Item::Kind::Method, list.size() > 1 ? name + "(" + types + ")" : name, "(" + list_of(m, true) + ")");
                if (!is_nothing(m.return_type)) i.detail += " : " + short_type(m.return_type);
            }
        sort();
    } else if (q.what == W::Word) {
        return words(q);
    } else if (q.what == W::Member) {
        const Type t = type_of(q.of);
        if (t.kind == Type::Kind::Table) {
            const bool colon = t.name == "string" || t.name == "file";  // s:upper(), but string.upper(s)
            for (const Doc& d : docs()) {
                if (t.name != d.owner || !fits(d, engine()) || (q.dot == ':' && !(colon && d.params))) continue;
                Item i = from(d);
                if (t.name == "file" && q.dot == '.') i.method = true;
                out.push_back(std::move(i));
            }
            if (t.name == "point")
                for (const char* n : {"x", "y", "z"}) add(Item::Kind::Field, rt_.features().actors ? std::string(1, static_cast<char>(*n - 32)) : n);
        } else if (t.kind == Type::Kind::Module) {
            for (const auto& e : exports(t.name)) {
                Item& i = add(e.function ? Item::Kind::Function : Item::Kind::Field, e.name, e.function ? "(" + e.params + ")" : "");
                i.doc = e.doc;
                i.call = e.function;
                i.arguments = !e.params.empty();
            }
        } else if (t.kind == Type::Kind::Class || t.kind == Type::Kind::Object) {
            const bool statics = t.kind == Type::Kind::Class;
            const auto all = members(t.name);
            if (q.dot == '.') {
                for (const auto& f : all->fields)
                    if (f.is_static == statics && !f.name.starts_with('<')) add(Item::Kind::Field, f.name, short_type(f.type));
                for (const auto& [name, list] : all->methods)
                    for (const auto& m : list)
                        if (accessor(m, "get_", 0) && m.is_static == statics && !all->value) {
                            add(Item::Kind::Field, name.substr(4), short_type(m.return_type));
                            break;
                        }
                if (!statics && all->fields.empty() && all->methods.empty()) {  // Unreal's structs are no classes
                    const std::string name = short_type(t.name);
                    if (name == "Vector") for (const char* n : {"X", "Y", "Z"}) add(Item::Kind::Field, n, "float");
                    if (name == "Rotator") for (const char* n : {"Pitch", "Yaw", "Roll"}) add(Item::Kind::Field, n, "float");
                    if (name == "Transform") for (const char* n : {"Rotation", "Translation", "Scale3D"}) add(Item::Kind::Field, n);
                }
            }
            if (statics ? q.dot == '.' : !all->value)
                for (const auto& [name, list] : all->methods) {
                    std::vector<const MethodInfo*> fit;
                    for (const auto& m : list)
                        if (m.is_static == statics && m.has_code && !accessor(m, "get_", 0) && !accessor(m, "set_", 1)) fit.push_back(&m);
                    if (fit.empty() || name.starts_with('.') || name.starts_with('<') || name.starts_with("op_")) continue;
                    Item& i = add(Item::Kind::Method, name, "(" + list_of(*fit.front(), true) + ")");
                    if (const std::string back = given_back(*fit.front()); !back.empty()) i.detail += " : " + back;
                    if (fit.size() > 1) i.detail += "  +" + std::to_string(fit.size() - 1);
                    i.method = !statics;
                    i.call = true;
                    i.arguments = std::any_of(fit.begin(), fit.end(), [](const MethodInfo* m) { return m->given() > 0; });
                }
            sort();
        }
        if (out.empty())
            for (const auto& name : q.names) add(Item::Kind::Name, name);
    }
    return out;
}

std::vector<Signature> Completer::signatures(const Query& q, const std::vector<std::filesystem::path>& folders) {
    folders_ = folders;
    known_.clear();
    std::vector<Signature> out;
    if (!q.called) return out;
    const Expr& f = q.callee;
    const auto from_doc = [&](const Doc* d, const std::string& prefix, bool skip) {
        if (!d || !d->params) return;
        Signature s;
        s.before = prefix + d->name;
        s.params = split(d->params);
        if (skip && !s.params.empty()) s.params.erase(s.params.begin());
        s.doc = tr(d->english, d->chinese);
        out.push_back(std::move(s));
    };
    const auto overloads = [&](const std::string& cls, const std::string& name, const std::string& shown, bool making) {
        const auto all = members(cls);
        const auto it = all->methods.find(name.substr(0, name.find('(')));
        if (it == all->methods.end()) return;
        for (const auto& m : it->second) {
            Signature s;
            s.before = shown;
            for (const auto& p : m.params)
                if (p.pass != ParamInfo::Out) s.params.push_back(short_type(p.type) + (p.name.empty() ? "" : " " + p.name));
            if (const std::string back = making ? "" : given_back(m); !back.empty()) s.after = " : " + back;
            out.push_back(std::move(s));
        }
        // Those that can still take the argument come first.
        std::stable_partition(out.begin(), out.end(), [&](const Signature& s) { return static_cast<int>(s.params.size()) > q.argument; });
    };
    if (f.kind == EK::Function) {
        Signature s;
        s.params = split(f.text);
        out.push_back(std::move(s));
    } else if (f.kind == EK::Name) from_doc(doc("", f.text, engine()), "", false);
    else if (f.kind == EK::Member) {
        const Type t = type_of(f.parts[0]);
        if (t.kind == Type::Kind::Table) {
            const bool text = t.name == "string" && f.parts[0].kind != EK::Name;  // s:sub(1) is not given s
            from_doc(doc(t.name, f.text, engine()), f.parts[0].kind == EK::Name ? t.name + "." : "", text);
        } else if (t.kind == Type::Kind::Module) {
            for (const auto& e : exports(t.name))
                if (e.name == f.text && e.function) out.push_back({e.name, split(e.params), "", e.doc});
        } else if (t.kind == Type::Kind::Class || t.kind == Type::Kind::Object) overloads(t.name, f.text, f.text, false);
    } else if (const Type t = type_of(f); t.kind == Type::Kind::Class) overloads(t.name, ".ctor", short_type(t.name), true);
    return out;
}

}  // namespace lens::code
