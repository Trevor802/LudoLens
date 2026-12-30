#pragma once
#include <cstddef>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "agent/lua_docs.h"
#include "runtime/runtime.h"

// What the code editor suggests. First look() reads the text around the cursor, without the game. Then Completer asks
// the game what is there; that has to happen on its main thread.
namespace lens::code {

// Where a value comes from, as far as the text tells. Variables are already replaced by what was put into them.
struct Expr {
    enum class Kind { Unknown, Name, Text, Member, Call, Index, Each, Argument, Function };
    Kind kind = Kind::Unknown;
    std::string text;         // the name, the text, or the parameters of a function
    std::vector<Expr> parts;  // Member, Index, Each: of what. Call: what is called, then the arguments. Argument: the call it is passed by
    int number = 0;           // Argument: which one of the handler's
    std::string key() const;
};

struct Query {
    enum class What { Nothing, Word, Member, Class, Hook, Module };
    What what = What::Nothing;
    std::size_t begin = 0;  // of what has been typed so far, which ends at the cursor
    std::string typed;
    char dot = '.';         // for members, or ':'
    char quote = 0;         // within a text
    Expr of;                // for members and methods
    std::vector<std::string> names;  // for words: the script's own. For members: what the script uses of the same name

    bool called = false;    // the cursor is between the parentheses of a call
    Expr callee;
    int argument = 0;       // from 0
    std::string key() const;       // changes when the suggestions do, apart from what is typed
    std::string call_key() const;
};
Query look(std::string_view text, std::size_t cursor);

struct Item {
    enum class Kind { Class, Method, Field, Function, Name, Keyword, Module };
    Kind kind = Kind::Name;
    std::string label;
    std::string detail;  // the type, or the parameters
    std::string doc;
    std::string insert;  // empty: the label
    bool method = false;  // needs a colon in place of a dot
    bool call = false, arguments = false;  // parentheses go behind it, with something in them
};
struct Signature {
    std::string before;               // up to the parenthesis
    std::vector<std::string> params;
    std::string after, doc;
};

std::vector<Item> words(const Query& q);  // for Query::What::Word: names, functions and keywords, without the game

// The items that suit what is typed, best first, as indices.
std::vector<int> choose(const std::vector<Item>& items, const std::string& typed, std::size_t limit = 200);
// The text to put in place of what is typed, and how many bytes from its end the cursor goes. `next` is the character behind.
std::pair<std::string, std::size_t> insertion(const Item& item, const Query& q, char next);
std::string short_type(std::string_view type);  // without namespaces

class Completer {
public:
    // Modules are looked for in `folders`, the first ones first.
    Completer(IRuntime& rt) : rt_(rt) {}
    std::vector<Item> items(const Query& q, const std::vector<std::filesystem::path>& folders);
    std::vector<Signature> signatures(const Query& q, const std::vector<std::filesystem::path>& folders);

private:
    struct Type {
        enum class Kind { None, Table, Class, Object, List, Arguments, Module, Value };
        Kind kind = Kind::None;
        std::string name;    // of the class, the owner in docs(), or the module
        std::string method;  // for the arguments of a hooked call
    };
    struct Members {
        bool value = false;  // a struct, which scripts get as a table
        std::vector<FieldInfo> fields;
        std::map<std::string, std::vector<MethodInfo>> methods;
    };
    struct Export {
        std::string name, params, doc;
        bool function = false;
    };
    Type type_of(const Expr& e, int depth = 0);
    static Type from_name(const std::string& type);
    static Type element(const std::string& type);
    Type member(const Type& of, const std::string& name, const Expr* call, int depth);
    std::shared_ptr<const Members> members(const std::string& cls);
    const MethodInfo* method(const std::string& cls, const std::string& name);
    std::vector<Export> exports(const std::string& module) const;

    Engine engine() const { return rt_.features().actors ? Engine::Unreal : Engine::Unity; }

    IRuntime& rt_;
    std::map<std::string, std::shared_ptr<const Members>> known_;  // for one question; classes can go away between two
    std::vector<std::filesystem::path> folders_;
};

}  // namespace lens::code
