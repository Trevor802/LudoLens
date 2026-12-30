#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "hook/hook.h"

namespace lens {

// What a condition compares. Null also stands for a field that cannot be reached because an object on the way is null.
struct Scalar {
    enum class Kind { Null, Bool, Int, Real, Text, Object };
    Kind kind = Kind::Null;
    std::int64_t integer{};  // also of a bool
    double real{};
    std::string text;
    const void* object{};

    static Scalar of(bool v) { Scalar s; s.kind = Kind::Bool; s.integer = v; return s; }
    static Scalar of(std::int64_t v) { Scalar s; s.kind = Kind::Int; s.integer = v; return s; }
    static Scalar of(double v) { Scalar s; s.kind = Kind::Real; s.real = v; return s; }
    static Scalar of(std::string v) { Scalar s; s.kind = Kind::Text; s.text = std::move(v); return s; }
    static Scalar of(const void* v) { Scalar s; if (v) s.kind = Kind::Object, s.object = v; return s; }
};

// Decides which calls of a monitored method are logged, for example: damage > 10 && this.name != "Boss"
//   operands    parameters, `this`, `return`, their fields (this.stats.hp), numbers, "text", true, false, null
//   operators   == != < <= > >=, ~ (text contains, any case), ! && || ( )
// Knows nothing about the engine: the runtime says what a name stands for. Safe to use on any thread.
class Condition {
public:
    enum class Type { Bool, Number, Enum, Text, Object };
    struct Variable {
        Type type = Type::Number;
        bool late = false;  // known only once the call has returned
        std::function<Scalar(const hook::Frame&)> read;
        std::function<std::optional<std::int64_t>(const std::string&)> member;  // of an Enum
    };
    using Resolve = std::function<bool(const std::string& path, Variable& out, std::string& error)>;
    // The values at the start of the call; those that are known later are filled in by leave().
    using Values = std::vector<Scalar>;

    // Null, and an error, if the text makes no sense.
    static std::shared_ptr<const Condition> parse(const std::string& text, const Resolve& resolve, std::string& error);

    const std::string& text() const { return text_; }
    // Nothing: it depends on what the call returns.
    std::optional<bool> enter(const hook::Frame& frame, Values& values) const;
    bool leave(const hook::Frame& frame, Values& values) const;

private:
    struct Node {
        enum Op { Or, And, Not, Is, Equal, Unequal, Less, LessEqual, Greater, GreaterEqual, Contains } op;
        std::size_t left{}, right{};  // nodes, or values for Is and the comparisons
    };
    struct Operand {
        Variable variable;  // read is empty for a constant
        Scalar constant;
    };
    struct Parser;

    std::optional<bool> test(std::size_t node, const Values& values, bool returned) const;

    std::string text_;
    std::vector<Operand> operands_;
    std::vector<Node> nodes_;  // the last one is the root
};

}  // namespace lens
