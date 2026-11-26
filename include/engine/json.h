#pragma once

// Dependency-free JSON reader/writer.
//
// The engine must build and run without any package manager, so the JSON
// support is implemented in-tree. It supports the complete JSON grammar
// (RFC 8259) which is everything the configuration loader, the rule script
// engine and the structured logger need.

#include <cstddef>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace engine {
namespace json {

class Value;

// Defined in json.cpp so Value can hold them without an incomplete-type
// destructor problem.
struct Object;
struct Array;

enum class Type { Null, Boolean, Number, String, Object, Array };

// Internal factories used by the parser (declared here so they can be friended).
namespace detail {
Value makeObject(const std::shared_ptr<Object>& object);
Value makeArray(const std::shared_ptr<Array>& array);
}  // namespace detail

class Value {
public:
    Value();
    Value(bool value);
    Value(double value);
    Value(int value);
    Value(long long value);
    Value(const char* value);
    Value(std::string value);

    ~Value();
    Value(const Value& other);
    Value& operator=(const Value& other);
    Value(Value&& other) noexcept;
    Value& operator=(Value&& other) noexcept;

    Type type() const { return type_; }
    bool isNull() const { return type_ == Type::Null; }
    bool isBoolean() const { return type_ == Type::Boolean; }
    bool isNumber() const { return type_ == Type::Number; }
    bool isString() const { return type_ == Type::String; }
    bool isObject() const { return type_ == Type::Object; }
    bool isArray() const { return type_ == Type::Array; }

    bool asBool(bool fallback = false) const;
    double asNumber(double fallback = 0.0) const;
    long long asInt(long long fallback = 0) const;
    std::string asString(const std::string& fallback = std::string()) const;

    // Object accessors.
    const Value* find(const std::string& key) const;
    Value get(const std::string& key) const;  // returns a Null value when missing
    void set(const std::string& key, const Value& value);
    std::vector<std::string> keys() const;

    // Array accessors.
    void push(const Value& value);
    size_t size() const;

    // Serialisation.
    std::string dump() const;
    std::string dumpPretty(int indent = 2) const;

    // Parsing. Returns false and fills `error` when the text is invalid.
    static bool parse(const std::string& text, Value& out, std::string& error);

private:
    // Internal constructors used by the parser; Object/Array are opaque outside
    // json.cpp so these are not part of the public contract.
    explicit Value(const std::shared_ptr<Object>& object);
    explicit Value(const std::shared_ptr<Array>& array);

    friend Value detail::makeObject(const std::shared_ptr<Object>& object);
    friend Value detail::makeArray(const std::shared_ptr<Array>& array);

    Type type_;
    bool bool_value_;
    double number_value_;
    std::string string_value_;
    std::shared_ptr<Object> object_value_;
    std::shared_ptr<Array> array_value_;

    void dumpInto(std::string& out, int indent, int depth) const;
};

// Escapes a string as a JSON string literal (including the quotes).
std::string escapeString(const std::string& raw);

}  // namespace json
}  // namespace engine
