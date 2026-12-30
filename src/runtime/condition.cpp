#include "runtime/condition.h"

#include <algorithm>
#include <charconv>
#include <string_view>

#include "common/language.h"

namespace lens {
namespace {

int order(double a, double b) { return a < b ? -1 : a > b ? 1 : 0; }

bool contains(const std::string& text, const std::string& part) {
    const auto lower = [](unsigned char c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; };
    return std::search(text.begin(), text.end(), part.begin(), part.end(), [&](char a, char b) { return lower(static_cast<unsigned char>(a)) == lower(static_cast<unsigned char>(b)); }) != text.end();
}

bool is_number(const Scalar& s) { return s.kind == Scalar::Kind::Int || s.kind == Scalar::Kind::Real; }
double number(const Scalar& s) { return s.kind == Scalar::Kind::Int ? static_cast<double>(s.integer) : s.real; }

}  // namespace

struct Condition::Parser {
    Condition& out;
    const Resolve& resolve;
    std::string& error;
    std::string_view text;
    std::size_t at = 0, depth = 0;

    enum What { End, Name, Number, String, Symbol } what = End;
    std::string token;

    bool fail(std::string why) {
        if (error.empty()) error = std::move(why);
        return false;
    }

    // Moves on to the next token.
    bool next() {
        while (at < text.size() && (text[at] == ' ' || text[at] == '\t')) ++at;
        token.clear();
        what = End;
        if (at == text.size()) return true;
        const auto digit = [](char c) { return c >= '0' && c <= '9'; };
        const auto letter = [&](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || static_cast<unsigned char>(c) >= 0x80; };
        const char c = text[at];
        const std::size_t from = at;
        if (letter(c)) {
            while (at < text.size() && (letter(text[at]) || digit(text[at]) || text[at] == '.')) ++at;
            what = Name;
        } else if (digit(c) || (at + 1 < text.size() && ((c == '-' && (digit(text[at + 1]) || text[at + 1] == '.')) || (c == '.' && digit(text[at + 1]))))) {
            ++at;
            while (at < text.size() && (letter(text[at]) || digit(text[at]) || text[at] == '.' || ((text[at] == '-' || text[at] == '+') && (text[at - 1] == 'e' || text[at - 1] == 'E')))) ++at;
            what = Number;
        } else if (c == '"' || c == '\'') {
            what = String;
            for (++at; at < text.size() && text[at] != c; ++at) {
                if (text[at] == '\\' && at + 1 < text.size()) ++at;
                token += text[at];
            }
            if (at == text.size()) return fail(tr("The text has no closing quote", "文字缺少结尾的引号"));
            ++at;
            return true;
        } else {
            what = Symbol;
            for (const std::string_view s : {"&&", "||", "==", "!=", "<=", ">=", "<", ">", "~", "!", "(", ")", "="})
                if (text.substr(at).starts_with(s)) {
                    at += s.size();
                    token = s == "=" ? "==" : s;
                    return true;
                }
            return fail(std::string(tr("Unexpected character: ", "无法识别的字符：")) + c);
        }
        token = text.substr(from, at - from);
        return true;
    }

    bool symbol(const char* s) const { return what == Symbol && token == s; }
    std::size_t add(Node node) {
        out.nodes_.push_back(node);
        return out.nodes_.size() - 1;
    }

    bool any(std::size_t& node) { return chain(node, "||", Node::Or, &Parser::all); }
    bool all(std::size_t& node) { return chain(node, "&&", Node::And, &Parser::one); }
    bool chain(std::size_t& node, const char* sign, Node::Op op, bool (Parser::*part)(std::size_t&)) {
        if (!(this->*part)(node)) return false;
        while (symbol(sign)) {
            std::size_t right = 0;
            if (!next() || !(this->*part)(right)) return false;
            node = add({op, node, right});
        }
        return true;
    }

    bool one(std::size_t& node) {
        if (++depth > 100) return fail(tr("Too deeply nested", "嵌套太深"));
        const bool ok = symbol("!") ? negated(node) : symbol("(") ? grouped(node) : comparison(node);
        --depth;
        return ok;
    }
    bool negated(std::size_t& node) {
        if (!next() || !one(node)) return false;
        node = add({Node::Not, node, 0});
        return true;
    }
    bool grouped(std::size_t& node) {
        if (!next() || !any(node)) return false;
        return symbol(")") ? next() : fail(tr("A closing ) is missing", "缺少右括号 )"));
    }

    bool comparison(std::size_t& node) {
        std::size_t left = 0, right = 0;
        if (!operand(left)) return false;
        static constexpr std::pair<const char*, Node::Op> kSigns[] = {{"==", Node::Equal}, {"!=", Node::Unequal}, {"<=", Node::LessEqual}, {">=", Node::GreaterEqual},
                                                                      {"<", Node::Less}, {">", Node::Greater}, {"~", Node::Contains}};
        for (const auto& [sign, op] : kSigns)
            if (symbol(sign)) {
                if (!next() || !operand(right) || !suits(op, left, right)) return false;
                node = add({op, left, right});
                return true;
            }
        if (out.operands_[left].variable.type != Type::Bool || is_null(left))
            return fail(tr("A comparison is missing, for example > 10", "缺少比较，例如 > 10"));
        node = add({Node::Is, left, 0});
        return true;
    }

    bool is_null(std::size_t i) const { return !out.operands_[i].variable.read && out.operands_[i].constant.kind == Scalar::Kind::Null; }

    // Finds mistakes now, instead of a condition that is never met.
    bool suits(Node::Op op, std::size_t a, std::size_t b) {
        Operand &x = out.operands_[a], &y = out.operands_[b];
        const bool equality = op == Node::Equal || op == Node::Unequal;
        for (auto [e, name] : {std::pair{&x, &y}, std::pair{&y, &x}})  // the name of an enum's member
            if (equality && e->variable.type == Type::Enum && !name->variable.read && name->variable.type == Type::Text) {
                const auto value = e->variable.member ? e->variable.member(name->constant.text) : std::nullopt;
                if (!value) return fail("\"" + name->constant.text + "\"" + tr(" is not a member of this enum", " 不是这个枚举的成员"));
                name->constant = Scalar::of(*value);
                name->variable.type = Type::Number;
            }
        const auto plain = [](const Operand& o) { return o.variable.type == Type::Enum ? Type::Number : o.variable.type; };
        if (is_null(a) || is_null(b)) {
            const Operand& other = is_null(a) ? y : x;
            const bool nullable = is_null(a) && is_null(b) ? false : other.variable.type == Type::Object || other.variable.type == Type::Text;
            return equality && nullable ? true : fail(tr("Only objects and texts can be compared with null, using == or !=", "只有对象和文字能与 null 比较，用 == 或 !="));
        }
        if (plain(x) != plain(y)) return fail(tr("The two sides are of different kinds", "两边的类型不同，无法比较"));
        if (op == Node::Contains && x.variable.type != Type::Text) return fail(tr("~ only works on texts", "~ 只能用于文字"));
        if (!equality && op != Node::Contains && plain(x) != Type::Number) return fail(tr("Only numbers can be larger or smaller", "只有数字能比较大小"));
        return true;
    }

    bool operand(std::size_t& index) {
        Operand o;
        if (what == String) {
            o.variable.type = Type::Text;
            o.constant = Scalar::of(token);
        } else if (what == Number) {
            if (!constant(o.constant)) return fail(tr("Not a number: ", "不是数字：") + token);
        } else if (what == Name && (token == "true" || token == "false")) {
            o.variable.type = Type::Bool;
            o.constant = Scalar::of(token == "true");
        } else if (what == Name && token == "null") {
            o.variable.type = Type::Object;
        } else if (what == Name) {
            std::string why;
            if (!resolve(token, o.variable, why)) return fail(std::move(why));
        } else {
            return fail(what == End ? tr("The condition is incomplete", "条件不完整") : std::string(tr("A name or value is expected before ", "这里应该是名称或值：")) + token);
        }
        out.operands_.push_back(std::move(o));
        index = out.operands_.size() - 1;
        return next();
    }

    bool constant(Scalar& value) const {
        std::string_view s = token;
        const bool minus = s.starts_with('-');
        if (s.substr(minus).starts_with("0x") || s.substr(minus).starts_with("0X")) {
            std::int64_t n = 0;
            const auto r = std::from_chars(s.data() + minus + 2, s.data() + s.size(), n, 16);
            value = Scalar::of(minus ? -n : n);
            return r.ec == std::errc{} && r.ptr == s.data() + s.size();
        }
        if (s.back() == 'f' || s.back() == 'F') s.remove_suffix(1);  // as in C#
        std::int64_t n = 0;
        if (const auto r = std::from_chars(s.data(), s.data() + s.size(), n); r.ec == std::errc{} && r.ptr == s.data() + s.size()) {
            value = Scalar::of(n);
            return true;
        }
        double d = 0;
        const auto r = std::from_chars(s.data(), s.data() + s.size(), d);
        value = Scalar::of(d);
        return r.ec == std::errc{} && r.ptr == s.data() + s.size();
    }
};

std::shared_ptr<const Condition> Condition::parse(const std::string& text, const Resolve& resolve, std::string& error) {
    auto condition = std::make_shared<Condition>();
    condition->text_ = text;
    error.clear();
    Parser p{*condition, resolve, error, condition->text_};
    std::size_t root = 0;
    if (p.next() && p.any(root) && p.what != Parser::End) p.fail(tr("Unexpected: ", "多余的内容：") + p.token);
    if (!error.empty()) return nullptr;
    return condition;  // the root was added last
}

std::optional<bool> Condition::enter(const hook::Frame& frame, Values& values) const {
    values.resize(operands_.size());
    for (std::size_t i = 0; i < operands_.size(); ++i) {
        const Operand& o = operands_[i];
        if (!o.variable.read) values[i] = o.constant;
        else if (!o.variable.late) values[i] = o.variable.read(frame);
    }
    return test(nodes_.size() - 1, values, false);
}

bool Condition::leave(const hook::Frame& frame, Values& values) const {
    for (std::size_t i = 0; i < operands_.size(); ++i)
        if (operands_[i].variable.late) values[i] = operands_[i].variable.read(frame);
    return test(nodes_.size() - 1, values, true).value_or(false);
}

std::optional<bool> Condition::test(std::size_t at, const Values& values, bool returned) const {
    const Node& n = nodes_[at];
    if (n.op == Node::Or || n.op == Node::And) {
        const bool decides = n.op == Node::Or;  // one side with this value settles it
        const auto a = test(n.left, values, returned);
        if (a == decides) return decides;
        const auto b = test(n.right, values, returned);
        if (b == decides) return decides;
        return a && b ? std::optional(!decides) : std::nullopt;
    }
    if (n.op == Node::Not) {
        const auto a = test(n.left, values, returned);
        return a ? std::optional(!*a) : std::nullopt;
    }
    const auto unknown = [&](std::size_t i) { return !returned && operands_[i].variable.late; };
    if (unknown(n.left) || (n.op != Node::Is && unknown(n.right))) return std::nullopt;
    const Scalar& a = values[n.left];
    if (n.op == Node::Is) return a.kind == Scalar::Kind::Bool && a.integer;
    const Scalar& b = values[n.right];
    if (is_number(a) && is_number(b)) {
        const bool exact = a.kind == Scalar::Kind::Int && b.kind == Scalar::Kind::Int;
        if (!exact && (number(a) != number(a) || number(b) != number(b))) return n.op == Node::Unequal;  // not a number
        const int o = exact ? (a.integer < b.integer ? -1 : a.integer > b.integer) : order(number(a), number(b));
        switch (n.op) {
            case Node::Equal: return o == 0;
            case Node::Unequal: return o != 0;
            case Node::Less: return o < 0;
            case Node::LessEqual: return o <= 0;
            case Node::Greater: return o > 0;
            default: return o >= 0;
        }
    }
    if (n.op == Node::Contains) return a.kind == Scalar::Kind::Text && b.kind == Scalar::Kind::Text && contains(a.text, b.text);
    if (n.op != Node::Equal && n.op != Node::Unequal) return false;  // a number that could not be read
    bool same = a.kind == b.kind;
    if (same && a.kind == Scalar::Kind::Text) same = a.text == b.text;
    else if (same && a.kind == Scalar::Kind::Object) same = a.object == b.object;
    else if (same && a.kind == Scalar::Kind::Bool) same = a.integer == b.integer;
    return same == (n.op == Node::Equal);
}

}  // namespace lens
