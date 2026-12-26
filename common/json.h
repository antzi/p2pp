#ifndef PEERIA_JSON_H
#define PEERIA_JSON_H

#include <map>
#include <string>
#include <vector>

namespace peeria {
namespace json {

enum class Type { Null, Bool, Number, String, Array, Object };

struct Value {
    Type type = Type::Null;
    bool boolean = false;
    double number = 0;
    std::string string;
    std::vector<Value> array;
    std::map<std::string, Value> object;

    bool isObject() const { return type == Type::Object; }
    bool isArray() const { return type == Type::Array; }
    bool isString() const { return type == Type::String; }
    bool isBool() const { return type == Type::Bool; }
    bool isNumber() const { return type == Type::Number; }

    const Value *get(const std::string &key) const;
    bool has(const std::string &key) const;
    std::string getString(const std::string &key, const std::string &def = "") const;
    bool getBool(const std::string &key, bool def = false) const;
    long long getInt(const std::string &key, long long def = 0) const;
};

bool parse(const std::string &text, Value &out, std::string *error = nullptr);
std::string quote(const std::string &text);
std::string serialize(const Value &value);

} // namespace json
} // namespace peeria

#endif
