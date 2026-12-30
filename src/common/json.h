#pragma once
#include <charconv>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lens {

// A small reader and writer for settings files in JSON. Comments and commas at the end of a list are allowed, as people write these files.
struct Json {
    enum class Kind { Null, Bool, Number, Text, List, Table } kind = Kind::Null;
    bool truth = false;
    double number = 0;
    std::string text;
    std::vector<Json> items;
    std::vector<std::pair<std::string, Json>> fields;

    const Json* find(std::string_view name) const {
        for (const auto& [n, value] : fields)
            if (n == name) return &value;
        return nullptr;
    }

    Json* find(std::string_view name) { return const_cast<Json*>(std::as_const(*this).find(name)); }
    // Of a field that may be missing, or of another kind.
    std::string text_of(std::string_view name) const {
        const Json* field = find(name);
        return field && field->kind == Kind::Text ? field->text : "";
    }
    std::vector<std::string> texts_of(std::string_view name) const {
        std::vector<std::string> out;
        if (const Json* field = find(name))
            for (const Json& item : field->items)
                if (item.kind == Kind::Text) out.push_back(item.text);
        return out;
    }

    static Json of(bool truth) {
        Json out;
        out.kind = Kind::Bool;
        out.truth = truth;
        return out;
    }
    static Json of(std::string text) {
        Json out;
        out.kind = Kind::Text;
        out.text = std::move(text);
        return out;
    }
    static Json of(const char* text) { return of(std::string(text)); }
    static Json of(const std::vector<std::string>& texts) {
        Json out;
        out.kind = Kind::List;
        for (const auto& t : texts) out.items.push_back(of(t));
        return out;
    }
    // The field of that name, which is made if need be. This becomes a table.
    Json& at(std::string_view name) {
        if (kind != Kind::Table) *this = {}, kind = Kind::Table;
        if (Json* field = find(name)) return *field;
        return fields.emplace_back(std::string(name), Json{}).second;
    }
    void erase(std::string_view name) {
        std::erase_if(fields, [&](const auto& f) { return f.first == name; });
    }
    // Sets a field, or removes it if there is nothing in it.
    void put(std::string_view name, Json value) {
        if (value.text.empty() && value.items.empty() && value.fields.empty() && value.kind != Kind::Bool && value.kind != Kind::Number) erase(name);
        else at(name) = std::move(value);
    }

    std::string write(int depth = 0) const {
        const std::string inner(static_cast<std::size_t>(depth + 1) * 2, ' '), outer(static_cast<std::size_t>(depth) * 2, ' ');
        switch (kind) {
            case Kind::Null: return "null";
            case Kind::Bool: return truth ? "true" : "false";
            case Kind::Text: return quote(text);
            case Kind::Number: {
                char digits[32];
                return {digits, std::to_chars(digits, digits + sizeof(digits), number).ptr};
            }
            case Kind::List: case Kind::Table: break;
        }
        const bool list = kind == Kind::List;
        std::string out;
        for (const Json& item : items) out += (out.empty() ? "\n" : ",\n") + inner + item.write(depth + 1);
        for (const auto& [name, value] : fields) out += (out.empty() ? "\n" : ",\n") + inner + quote(name) + ": " + value.write(depth + 1);
        return (list ? "[" : "{") + (out.empty() ? out : out + "\n" + outer) + (list ? "]" : "}");
    }

    // Returns the line of the first mistake, or 0.
    static int parse(std::string_view source, Json& out) {
        Reader r{source};
        if (r.value(out, 0) && (r.skip(), r.at == source.size())) return 0;
        int line = 1;
        for (const char c : source.substr(0, r.at)) line += c == '\n';
        return line;
    }

    static std::string quote(std::string_view text) {
        std::string out = "\"";
        for (const char c : text) {
            if (c == '"' || c == '\\') (out += '\\') += c;
            else if (c == '\n') out += "\\n";
            else if (c == '\t') out += "\\t";
            else if (c == '\r') out += "\\r";
            else if (static_cast<unsigned char>(c) < 0x20) out += ' ';
            else out += c;
        }
        return out + '"';
    }

private:
    struct Reader {
        std::string_view s;
        std::size_t at = 0;

        void skip() {
            for (; at < s.size(); ++at) {
                if (s.substr(at, 2) == "//") {
                    while (at < s.size() && s[at] != '\n') ++at;
                    if (at == s.size()) return;
                } else if (s[at] != ' ' && s[at] != '\t' && s[at] != '\r' && s[at] != '\n') return;
            }
        }
        bool take(char c) {
            skip();
            if (at >= s.size() || s[at] != c) return false;
            ++at;
            return true;
        }
        bool word(std::string_view w) {
            if (s.substr(at, w.size()) != w) return false;
            at += w.size();
            return true;
        }
        bool value(Json& out, int depth) {
            skip();
            if (at >= s.size() || depth > 50) return false;
            const char c = s[at];
            if (c == '"') return out.kind = Kind::Text, string(out.text);
            if (c == '[') {
                ++at;
                out.kind = Kind::List;
                while (!take(']')) {
                    if (!value(out.items.emplace_back(), depth + 1)) return false;
                    if (!take(',')) return take(']');
                }
                return true;
            }
            if (c == '{') {
                ++at;
                out.kind = Kind::Table;
                while (!take('}')) {
                    auto& [name, field] = out.fields.emplace_back();
                    if (at >= s.size() || s[at] != '"' || !string(name) || !take(':') || !value(field, depth + 1)) return false;
                    if (!take(',')) return take('}');
                }
                return true;
            }
            if (word("true")) return out.kind = Kind::Bool, out.truth = true;
            if (word("false")) return out.kind = Kind::Bool, true;
            if (word("null")) return true;
            out.kind = Kind::Number;
            const auto [end, error] = std::from_chars(s.data() + at, s.data() + s.size(), out.number);
            if (error != std::errc{}) return false;
            at = static_cast<std::size_t>(end - s.data());
            return true;
        }
        bool hex(std::uint32_t& out) {
            if (at + 4 > s.size()) return false;
            const auto [end, error] = std::from_chars(s.data() + at, s.data() + at + 4, out, 16);
            if (error != std::errc{} || end != s.data() + at + 4) return false;
            at += 4;
            return true;
        }
        bool string(std::string& out) {
            for (++at; at < s.size(); ++at) {
                if (s[at] == '"') return ++at, true;
                if (s[at] == '\n') return false;
                if (s[at] != '\\') {
                    out += s[at];
                    continue;
                }
                if (++at >= s.size()) return false;
                switch (s[at]) {
                    case 'n': out += '\n'; break;
                    case 't': out += '\t'; break;
                    case 'r': out += '\r'; break;
                    case 'b': case 'f': break;
                    case '"': case '\\': case '/': out += s[at]; break;
                    case 'u': {
                        ++at;
                        std::uint32_t c = 0, low = 0;
                        if (!hex(c)) return false;
                        if (c >= 0xD800 && c < 0xDC00 && word("\\u")) {
                            if (!hex(low) || low < 0xDC00 || low > 0xDFFF) return false;
                            c = 0x10000 + ((c - 0xD800) << 10) + (low - 0xDC00);
                        }
                        if (c >= 0xD800 && c < 0xE000) c = 0xFFFD;
                        if (c < 0x80) out += static_cast<char>(c);
                        else {
                            if (c < 0x800) out += static_cast<char>(0xC0 | c >> 6);
                            else {
                                if (c < 0x10000) out += static_cast<char>(0xE0 | c >> 12);
                                else {
                                    out += static_cast<char>(0xF0 | c >> 18);
                                    out += static_cast<char>(0x80 | (c >> 12 & 0x3F));
                                }
                                out += static_cast<char>(0x80 | (c >> 6 & 0x3F));
                            }
                            out += static_cast<char>(0x80 | (c & 0x3F));
                        }
                        --at;
                        break;
                    }
                    default: return false;
                }
            }
            return false;
        }
    };
};

}  // namespace lens
