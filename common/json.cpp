#include "json.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iomanip>
#include <locale>
#include <sstream>

namespace peeria {
namespace json {

const Value *Value::get(const std::string &key) const
{
    if (type != Type::Object)
        return nullptr;
    auto it = object.find(key);
    return it == object.end() ? nullptr : &it->second;
}

bool Value::has(const std::string &key) const
{
    return get(key) != nullptr;
}

std::string Value::getString(const std::string &key, const std::string &def) const
{
    const Value *v = get(key);
    return (v && v->type == Type::String) ? v->string : def;
}

bool Value::getBool(const std::string &key, bool def) const
{
    const Value *v = get(key);
    if (!v)
        return def;
    if (v->type == Type::Bool)
        return v->boolean;
    if (v->type == Type::Number)
        return v->number != 0;
    if (v->type == Type::String)
        return v->string == "1" || v->string == "true" || v->string == "yes" || v->string == "on";
    return def;
}

long long Value::getInt(const std::string &key, long long def) const
{
    const Value *v = get(key);
    if (!v)
        return def;
    if (v->type == Type::Number)
        return static_cast<long long>(v->number);
    if (v->type == Type::String)
        return std::atoll(v->string.c_str());
    return def;
}

namespace {

struct Parser {
    const std::string &src;
    size_t pos = 0;
    std::string error;

    explicit Parser(const std::string &s) : src(s) {}

    void skipWs()
    {
        while (pos < src.size()) {
            char c = src[pos];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
                ++pos;
            else
                break;
        }
    }

    bool fail(const char *msg)
    {
        if (error.empty()) {
            char buf[160];
            std::snprintf(buf, sizeof(buf), "%s at offset %zu", msg, pos);
            error = buf;
        }
        return false;
    }

    static void appendUtf8(std::string &out, unsigned cp)
    {
        if (cp <= 0x7F) {
            out.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7FF) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp <= 0xFFFF) {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }

    bool parseHex4(unsigned &out)
    {
        if (pos + 4 > src.size())
            return fail("truncated \\u escape");
        out = 0;
        for (int i = 0; i < 4; ++i) {
            char c = src[pos++];
            out <<= 4;
            if (c >= '0' && c <= '9') out |= static_cast<unsigned>(c - '0');
            else if (c >= 'a' && c <= 'f') out |= static_cast<unsigned>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') out |= static_cast<unsigned>(c - 'A' + 10);
            else return fail("invalid \\u escape");
        }
        return true;
    }

    bool parseString(std::string &out)
    {
        if (pos >= src.size() || src[pos] != '"')
            return fail("expected string");
        ++pos;
        out.clear();
        while (pos < src.size()) {
            unsigned char c = static_cast<unsigned char>(src[pos++]);
            if (c == '"')
                return true;
            if (c < 0x20)
                return fail("control character in string");
            if (c != '\\') {
                out.push_back(static_cast<char>(c));
                continue;
            }
            if (pos >= src.size())
                return fail("truncated escape");
            char e = src[pos++];
            switch (e) {
            case '"': out.push_back('"'); break;
            case '\\': out.push_back('\\'); break;
            case '/': out.push_back('/'); break;
            case 'b': out.push_back('\b'); break;
            case 'f': out.push_back('\f'); break;
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            case 'u': {
                unsigned cp = 0;
                if (!parseHex4(cp))
                    return false;
                if (cp >= 0xD800 && cp <= 0xDBFF) {
                    if (pos + 2 <= src.size() && src[pos] == '\\' && src[pos + 1] == 'u') {
                        pos += 2;
                        unsigned low = 0;
                        if (!parseHex4(low))
                            return false;
                        if (low >= 0xDC00 && low <= 0xDFFF)
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                        else
                            return fail("invalid surrogate pair");
                    } else {
                        return fail("unpaired surrogate");
                    }
                }
                appendUtf8(out, cp);
                break;
            }
            default:
                return fail("unknown escape");
            }
        }
        return fail("unterminated string");
    }

    bool parseNumber(Value &v)
    {
        size_t start = pos;
        if (pos < src.size() && src[pos] == '-')
            ++pos;
        if (pos >= src.size() || src[pos] < '0' || src[pos] > '9')
            return fail("invalid number");
        while (pos < src.size() && src[pos] >= '0' && src[pos] <= '9')
            ++pos;
        if (pos < src.size() && src[pos] == '.') {
            ++pos;
            if (pos >= src.size() || src[pos] < '0' || src[pos] > '9')
                return fail("invalid number");
            while (pos < src.size() && src[pos] >= '0' && src[pos] <= '9')
                ++pos;
        }
        if (pos < src.size() && (src[pos] == 'e' || src[pos] == 'E')) {
            ++pos;
            if (pos < src.size() && (src[pos] == '+' || src[pos] == '-'))
                ++pos;
            if (pos >= src.size() || src[pos] < '0' || src[pos] > '9')
                return fail("invalid number");
            while (pos < src.size() && src[pos] >= '0' && src[pos] <= '9')
                ++pos;
        }
        std::string token = src.substr(start, pos - start);
        std::istringstream number_stream(token);
        number_stream.imbue(std::locale::classic());
        double parsed = 0.0;
        number_stream >> parsed;
        if (number_stream.fail() || number_stream.peek() != std::char_traits<char>::eof() ||
            !std::isfinite(parsed))
            return fail("invalid number");
        v.type = Type::Number;
        v.number = parsed;
        return true;
    }

    bool parseValue(Value &v, int depth)
    {
        if (depth > 64)
            return fail("nesting too deep");
        skipWs();
        if (pos >= src.size())
            return fail("unexpected end of input");
        char c = src[pos];
        if (c == '{') {
            ++pos;
            v.type = Type::Object;
            v.object.clear();
            skipWs();
            if (pos < src.size() && src[pos] == '}') {
                ++pos;
                return true;
            }
            while (true) {
                skipWs();
                std::string key;
                if (!parseString(key))
                    return false;
                skipWs();
                if (pos >= src.size() || src[pos] != ':')
                    return fail("expected ':'");
                ++pos;
                Value child;
                if (!parseValue(child, depth + 1))
                    return false;
                v.object[key] = std::move(child);
                skipWs();
                if (pos < src.size() && src[pos] == ',') {
                    ++pos;
                    continue;
                }
                if (pos < src.size() && src[pos] == '}') {
                    ++pos;
                    return true;
                }
                return fail("expected ',' or '}'");
            }
        }
        if (c == '[') {
            ++pos;
            v.type = Type::Array;
            v.array.clear();
            skipWs();
            if (pos < src.size() && src[pos] == ']') {
                ++pos;
                return true;
            }
            while (true) {
                Value child;
                if (!parseValue(child, depth + 1))
                    return false;
                v.array.push_back(std::move(child));
                skipWs();
                if (pos < src.size() && src[pos] == ',') {
                    ++pos;
                    continue;
                }
                if (pos < src.size() && src[pos] == ']') {
                    ++pos;
                    return true;
                }
                return fail("expected ',' or ']'");
            }
        }
        if (c == '"') {
            v.type = Type::String;
            return parseString(v.string);
        }
        if (c == '-' || (c >= '0' && c <= '9'))
            return parseNumber(v);
        if (src.compare(pos, 4, "true") == 0) {
            pos += 4;
            v.type = Type::Bool;
            v.boolean = true;
            return true;
        }
        if (src.compare(pos, 5, "false") == 0) {
            pos += 5;
            v.type = Type::Bool;
            v.boolean = false;
            return true;
        }
        if (src.compare(pos, 4, "null") == 0) {
            pos += 4;
            v.type = Type::Null;
            return true;
        }
        return fail("unexpected character");
    }

    bool run(Value &out)
    {
        if (!parseValue(out, 0))
            return false;
        skipWs();
        if (pos != src.size()) {
            error = "trailing characters after JSON value";
            return false;
        }
        return true;
    }
};

} // namespace

bool parse(const std::string &text, Value &out, std::string *error)
{
    Parser p(text);
    out = Value();
    bool ok = p.run(out);
    if (!ok && error)
        *error = p.error;
    return ok;
}

std::string quote(const std::string &text)
{
    std::string out;
    out.reserve(text.size() + 2);
    out.push_back('"');
    for (unsigned char c : text) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                out += buf;
            } else {
                out.push_back(static_cast<char>(c));
            }
        }
    }
    out.push_back('"');
    return out;
}

std::string serialize(const Value &value)
{
    switch (value.type) {
    case Type::Null: return "null";
    case Type::Bool: return value.boolean ? "true" : "false";
    case Type::Number: {
        std::ostringstream out;
        out.imbue(std::locale::classic());
        if (std::floor(value.number) == value.number &&
            value.number >= -9007199254740992.0 &&
            value.number <= 9007199254740992.0)
            out << static_cast<long long>(value.number);
        else
            out << std::setprecision(17) << value.number;
        return out.str();
    }
    case Type::String: return quote(value.string);
    case Type::Array: {
        std::string out = "[";
        for (size_t i = 0; i < value.array.size(); ++i) {
            if (i) out += ",";
            out += serialize(value.array[i]);
        }
        out += "]";
        return out;
    }
    case Type::Object: {
        std::string out = "{";
        bool first = true;
        for (const auto &kv : value.object) {
            if (!first) out += ",";
            first = false;
            out += quote(kv.first) + ":" + serialize(kv.second);
        }
        out += "}";
        return out;
    }
    }
    return "null";
}

} // namespace json
} // namespace peeria
