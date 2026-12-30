#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace lens {

class ObjectRef;

// A managed value as scripts see it. Enums are plain integers.
struct Value {
    enum class Kind { Null, Bool, Int, Uint, Real, Text, Object, Struct };
    Kind kind = Kind::Null;
    bool truth{};
    std::int64_t integer{};
    std::uint64_t natural{};
    double real{};
    bool narrow{};     // `real` came from a float
    std::string text;  // UTF-8
    std::shared_ptr<ObjectRef> object;  // keeps the object alive
    void* cls{};                        // of the object
    std::vector<std::pair<std::string, Value>> fields;  // of a struct; names may be empty when passed by position

    // A struct passed by position, or a new array. Both look the same until it is known what is wanted.
    bool is_list() const { return kind == Kind::Struct && (fields.empty() || fields.front().first.empty()); }
    static constexpr std::size_t kLongestList = 1 << 22;
    // A text can also be the bytes of an array of numbers, or of structs of numbers: large ones would take too long and
    // too much memory as lists.
    static constexpr std::size_t kMostBytes = 1 << 28;

    static Value of(bool v) { Value x; x.kind = Kind::Bool; x.truth = v; return x; }
    static Value of(std::int64_t v) { Value x; x.kind = Kind::Int; x.integer = v; return x; }
    static Value of(std::uint64_t v) { Value x; x.kind = Kind::Uint; x.natural = v; return x; }
    static Value of(double v, bool narrow = false) { Value x; x.kind = Kind::Real; x.real = v; x.narrow = narrow; return x; }
    static Value of(std::string v) { Value x; x.kind = Kind::Text; x.text = std::move(v); return x; }
};

struct CallResult {
    std::string error;  // empty on success
    Value value;
    std::vector<Value> outs;  // of a method call: what its ref and out parameters hold afterwards
};

// A hooked call in progress. Only valid during CallObserver's functions.
class Call {
public:
    virtual ~Call() = default;
    virtual const void* id() const = 0;  // unique on this thread while the call runs; deeper calls have lower ids
    virtual bool has_self() const = 0;
    virtual Value self() = 0;
    virtual std::size_t argument_count() const = 0;
    virtual Value argument(std::size_t index) = 0;
    virtual bool returns() const = 0;
    virtual Value result() = 0;  // only in `leave`
    // These return an error, or an empty string. Arguments can be changed in `enter`, the result in `leave`.
    virtual std::string set_self(const Value& value) = 0;  // structs only
    virtual std::string set_argument(std::size_t index, const Value& value) = 0;
    virtual std::string set_result(const Value& value) = 0;
};

// Told about calls on whatever thread makes them. `leave` is not called when the method throws.
class CallObserver {
public:
    virtual ~CallObserver() = default;
    virtual void enter(Call& call) = 0;
    virtual void leave(Call& call) = 0;
    virtual void lost() {}  // the game has unloaded the method: no more calls. On any thread
};

}  // namespace lens
