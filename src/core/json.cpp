#include "engine/json.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <sstream>

// ---------------------------------------------------------------------------
// Dependency-free JSON implementation (RFC 8259).
// ---------------------------------------------------------------------------

namespace engine {
namespace json {

struct Object {
    std::map<std::string, Value> members;
};

struct Array {
    std::vector<Value> items;
};

namespace detail {

Value makeObject(const std::shared_ptr<Object>& object) {
    return Value(object);
}

Value makeArray(const std::shared_ptr<Array>& array) {
    return Value(array);
}

}  // namespace detail

namespace {

void dumpString(const std::string& raw, std::string& out) {
    static const char* hex = "0123456789abcdef";
    out.push_back('"');
    for (size_t i = 0; i < raw.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(raw[i]);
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
                    out += "\\u00";
                    out.push_back(hex[(c >> 4) & 0x0f]);
                    out.push_back(hex[c & 0x0f]);
                } else {
                    out.push_back(static_cast<char>(c));
                }
        }
    }
    out.push_back('"');
}

void appendIndent(std::string& out, int indent, int depth) {
    out.push_back('\n');
    out.append(static_cast<size_t>(indent) * static_cast<size_t>(depth), ' ');
}

class Parser {
public:
    Parser(const std::string& text) : text_(text), pos_(0) {}

    bool parseValue(Value& out, std::string& error) {
        skipWhitespace();
        if (pos_ >= text_.size()) {
            error = "unexpected end of input";
            return false;
        }
        char c = text_[pos_];
        if (c == '{') return parseObject(out, error);
        if (c == '[') return parseArray(out, error);
        if (c == '"') {
            std::string value;
            if (!parseString(value, error)) return false;
            out = Value(value);
            return true;
        }
        if (c == 't' || c == 'f') return parseBoolean(out, error);
        if (c == 'n') return parseNull(out, error);
        return parseNumber(out, error);
    }

    bool atEnd(std::string& error) {
        skipWhitespace();
        if (pos_ != text_.size()) {
            error = "trailing characters after JSON value";
            return false;
        }
        return true;
    }

private:
    void skipWhitespace() {
        while (pos_ < text_.size()) {
            char c = text_[pos_];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                ++pos_;
            } else {
                break;
            }
        }
    }

    bool parseObject(Value& out, std::string& error) {
        ++pos_;  // consume '{'
        std::shared_ptr<Object> object = std::make_shared<Object>();
        skipWhitespace();
        if (pos_ < text_.size() && text_[pos_] == '}') {
            ++pos_;
            out = detail::makeObject(object);
            return true;
        }
        while (true) {
            skipWhitespace();
            if (pos_ >= text_.size() || text_[pos_] != '"') {
                error = "expected object key string";
                return false;
            }
            std::string key;
            if (!parseString(key, error)) return false;

            skipWhitespace();
            if (pos_ >= text_.size() || text_[pos_] != ':') {
                error = "expected ':' after object key";
                return false;
            }
            ++pos_;

            Value value;
            if (!parseValue(value, error)) return false;
            object->members[key] = value;

            skipWhitespace();
            if (pos_ >= text_.size()) {
                error = "unterminated object";
                return false;
            }
            if (text_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (text_[pos_] == '}') {
                ++pos_;
                out = detail::makeObject(object);
                return true;
            }
            error = "expected ',' or '}' in object";
            return false;
        }
    }

    bool parseArray(Value& out, std::string& error) {
        ++pos_;  // consume '['
        std::shared_ptr<Array> array = std::make_shared<Array>();
        skipWhitespace();
        if (pos_ < text_.size() && text_[pos_] == ']') {
            ++pos_;
            out = detail::makeArray(array);
            return true;
        }
        while (true) {
            Value value;
            if (!parseValue(value, error)) return false;
            array->items.push_back(value);

            skipWhitespace();
            if (pos_ >= text_.size()) {
                error = "unterminated array";
                return false;
            }
            if (text_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (text_[pos_] == ']') {
                ++pos_;
                out = detail::makeArray(array);
                return true;
            }
            error = "expected ',' or ']' in array";
            return false;
        }
    }

    bool parseString(std::string& out, std::string& error) {
        ++pos_;  // consume opening quote
        out.clear();
        while (pos_ < text_.size()) {
            char c = text_[pos_++];
            if (c == '"') {
                return true;
            }
            if (c == '\\') {
                if (pos_ >= text_.size()) {
                    error = "unterminated escape sequence";
                    return false;
                }
                char esc = text_[pos_++];
                switch (esc) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u': {
                        if (pos_ + 4 > text_.size()) {
                            error = "truncated \\u escape";
                            return false;
                        }
                        unsigned int code = 0;
                        for (int i = 0; i < 4; ++i) {
                            char h = text_[pos_ + i];
                            code <<= 4;
                            if (h >= '0' && h <= '9') code |= static_cast<unsigned int>(h - '0');
                            else if (h >= 'a' && h <= 'f') code |= static_cast<unsigned int>(h - 'a' + 10);
                            else if (h >= 'A' && h <= 'F') code |= static_cast<unsigned int>(h - 'A' + 10);
                            else {
                                error = "invalid hex digit in \\u escape";
                                return false;
                            }
                        }
                        pos_ += 4;
                        // Encode as UTF-8 (surrogate pairs handled minimally).
                        if (code < 0x80) {
                            out.push_back(static_cast<char>(code));
                        } else if (code < 0x800) {
                            out.push_back(static_cast<char>(0xc0 | (code >> 6)));
                            out.push_back(static_cast<char>(0x80 | (code & 0x3f)));
                        } else {
                            out.push_back(static_cast<char>(0xe0 | (code >> 12)));
                            out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3f)));
                            out.push_back(static_cast<char>(0x80 | (code & 0x3f)));
                        }
                        break;
                    }
                    default:
                        error = "invalid escape character";
                        return false;
                }
                continue;
            }
            if (static_cast<unsigned char>(c) < 0x20) {
                error = "unescaped control character in string";
                return false;
            }
            out.push_back(c);
        }
        error = "unterminated string";
        return false;
    }

    bool parseBoolean(Value& out, std::string& error) {
        if (text_.compare(pos_, 4, "true") == 0) {
            pos_ += 4;
            out = Value(true);
            return true;
        }
        if (text_.compare(pos_, 5, "false") == 0) {
            pos_ += 5;
            out = Value(false);
            return true;
        }
        error = "invalid literal";
        return false;
    }

    bool parseNull(Value& out, std::string& error) {
        if (text_.compare(pos_, 4, "null") == 0) {
            pos_ += 4;
            out = Value();
            return true;
        }
        error = "invalid literal";
        return false;
    }

    bool parseNumber(Value& out, std::string& error) {
        size_t start = pos_;
        if (pos_ < text_.size() && (text_[pos_] == '-' || text_[pos_] == '+')) {
            ++pos_;
        }
        bool saw_digit = false;
        while (pos_ < text_.size()) {
            char c = text_[pos_];
            if ((c >= '0' && c <= '9') || c == '.' || c == 'e' || c == 'E' ||
                c == '-' || c == '+') {
                if (c >= '0' && c <= '9') saw_digit = true;
                ++pos_;
            } else {
                break;
            }
        }
        if (!saw_digit) {
            error = "invalid number";
            return false;
        }
        std::string token = text_.substr(start, pos_ - start);
        char* end = nullptr;
        double value = std::strtod(token.c_str(), &end);
        if (end == nullptr || *end != '\0') {
            error = "invalid number";
            return false;
        }
        out = Value(value);
        return true;
    }

    const std::string& text_;
    size_t pos_;
};

}  // namespace

Value::Value()
    : type_(Type::Null), bool_value_(false), number_value_(0.0), object_value_(), array_value_() {}

Value::Value(bool value)
    : type_(Type::Boolean), bool_value_(value), number_value_(0.0), object_value_(), array_value_() {}

Value::Value(double value)
    : type_(Type::Number), bool_value_(false), number_value_(value), object_value_(), array_value_() {}

Value::Value(int value)
    : type_(Type::Number), bool_value_(false),
      number_value_(static_cast<double>(value)), object_value_(), array_value_() {}

Value::Value(long long value)
    : type_(Type::Number), bool_value_(false),
      number_value_(static_cast<double>(value)), object_value_(), array_value_() {}

Value::Value(const char* value)
    : type_(value ? Type::String : Type::Null), bool_value_(false), number_value_(0.0),
      string_value_(value ? value : ""), object_value_(), array_value_() {}

Value::Value(std::string value)
    : type_(Type::String), bool_value_(false), number_value_(0.0),
      string_value_(value), object_value_(), array_value_() {}

Value::Value(const std::shared_ptr<Object>& object)
    : type_(Type::Object), bool_value_(false), number_value_(0.0),
      object_value_(object), array_value_() {}

Value::Value(const std::shared_ptr<Array>& array)
    : type_(Type::Array), bool_value_(false), number_value_(0.0),
      object_value_(), array_value_(array) {}

Value::~Value() {}

Value::Value(const Value& other)
    : type_(other.type_), bool_value_(other.bool_value_), number_value_(other.number_value_),
      string_value_(other.string_value_), object_value_(other.object_value_),
      array_value_(other.array_value_) {}

Value& Value::operator=(const Value& other) {
    if (this != &other) {
        type_ = other.type_;
        bool_value_ = other.bool_value_;
        number_value_ = other.number_value_;
        string_value_ = other.string_value_;
        object_value_ = other.object_value_;
        array_value_ = other.array_value_;
    }
    return *this;
}

Value::Value(Value&& other) noexcept
    : type_(other.type_), bool_value_(other.bool_value_), number_value_(other.number_value_),
      string_value_(std::move(other.string_value_)), object_value_(std::move(other.object_value_)),
      array_value_(std::move(other.array_value_)) {
    other.type_ = Type::Null;
}

Value& Value::operator=(Value&& other) noexcept {
    if (this != &other) {
        type_ = other.type_;
        bool_value_ = other.bool_value_;
        number_value_ = other.number_value_;
        string_value_ = std::move(other.string_value_);
        object_value_ = std::move(other.object_value_);
        array_value_ = std::move(other.array_value_);
        other.type_ = Type::Null;
    }
    return *this;
}

bool Value::asBool(bool fallback) const {
    if (type_ == Type::Boolean) return bool_value_;
    if (type_ == Type::Number) return number_value_ != 0.0;
    if (type_ == Type::String) {
        if (string_value_ == "true" || string_value_ == "1") return true;
        if (string_value_ == "false" || string_value_ == "0" || string_value_.empty()) return false;
    }
    return fallback;
}

double Value::asNumber(double fallback) const {
    if (type_ == Type::Number) return number_value_;
    if (type_ == Type::Boolean) return bool_value_ ? 1.0 : 0.0;
    if (type_ == Type::String) {
        char* end = nullptr;
        double parsed = std::strtod(string_value_.c_str(), &end);
        if (end != nullptr && *end == '\0' && end != string_value_.c_str()) {
            return parsed;
        }
    }
    return fallback;
}

long long Value::asInt(long long fallback) const {
    return static_cast<long long>(asNumber(static_cast<double>(fallback)));
}

std::string Value::asString(const std::string& fallback) const {
    if (type_ == Type::String) return string_value_;
    if (type_ == Type::Number) {
        std::ostringstream ss;
        ss << number_value_;
        return ss.str();
    }
    if (type_ == Type::Boolean) return bool_value_ ? "true" : "false";
    return fallback;
}

const Value* Value::find(const std::string& key) const {
    if (type_ != Type::Object || !object_value_) return nullptr;
    std::map<std::string, Value>::const_iterator it = object_value_->members.find(key);
    if (it == object_value_->members.end()) return nullptr;
    return &it->second;
}

Value Value::get(const std::string& key) const {
    const Value* found = find(key);
    return found ? *found : Value();
}

void Value::set(const std::string& key, const Value& value) {
    if (!object_value_) {
        object_value_ = std::make_shared<Object>();
        type_ = Type::Object;
    }
    object_value_->members[key] = value;
}

std::vector<std::string> Value::keys() const {
    std::vector<std::string> out;
    if (type_ == Type::Object && object_value_) {
        out.reserve(object_value_->members.size());
        for (std::map<std::string, Value>::const_iterator it = object_value_->members.begin();
             it != object_value_->members.end(); ++it) {
            out.push_back(it->first);
        }
    }
    return out;
}

void Value::push(const Value& value) {
    if (!array_value_) {
        array_value_ = std::make_shared<Array>();
        type_ = Type::Array;
    }
    array_value_->items.push_back(value);
}

size_t Value::size() const {
    if (type_ == Type::Array && array_value_) return array_value_->items.size();
    if (type_ == Type::Object && object_value_) return object_value_->members.size();
    if (type_ == Type::String) return string_value_.size();
    return 0;
}

void Value::dumpInto(std::string& out, int indent, int depth) const {
    switch (type_) {
        case Type::Null:
            out += "null";
            break;
        case Type::Boolean:
            out += bool_value_ ? "true" : "false";
            break;
        case Type::Number: {
            if (number_value_ == static_cast<double>(static_cast<long long>(number_value_))) {
                std::ostringstream ss;
                ss << static_cast<long long>(number_value_);
                out += ss.str();
            } else {
                std::ostringstream ss;
                ss.precision(17);
                ss << number_value_;
                out += ss.str();
            }
            break;
        }
        case Type::String:
            dumpString(string_value_, out);
            break;
        case Type::Object: {
            if (!object_value_ || object_value_->members.empty()) {
                out += "{}";
                break;
            }
            out.push_back('{');
            bool first = true;
            for (std::map<std::string, Value>::const_iterator it = object_value_->members.begin();
                 it != object_value_->members.end(); ++it) {
                if (!first) out.push_back(',');
                first = false;
                if (indent > 0) appendIndent(out, indent, depth + 1);
                dumpString(it->first, out);
                out.push_back(':');
                if (indent > 0) out.push_back(' ');
                it->second.dumpInto(out, indent, depth + 1);
            }
            if (indent > 0) appendIndent(out, indent, depth);
            out.push_back('}');
            break;
        }
        case Type::Array: {
            if (!array_value_ || array_value_->items.empty()) {
                out += "[]";
                break;
            }
            out.push_back('[');
            bool first = true;
            for (size_t i = 0; i < array_value_->items.size(); ++i) {
                if (!first) out.push_back(',');
                first = false;
                if (indent > 0) appendIndent(out, indent, depth + 1);
                array_value_->items[i].dumpInto(out, indent, depth + 1);
            }
            if (indent > 0) appendIndent(out, indent, depth);
            out.push_back(']');
            break;
        }
    }
}

std::string Value::dump() const {
    std::string out;
    dumpInto(out, 0, 0);
    return out;
}

std::string Value::dumpPretty(int indent) const {
    std::string out;
    dumpInto(out, indent > 0 ? indent : 2, 0);
    return out;
}

bool Value::parse(const std::string& text, Value& out, std::string& error) {
    Parser parser(text);
    Value parsed;
    if (!parser.parseValue(parsed, error)) {
        return false;
    }
    if (!parser.atEnd(error)) {
        return false;
    }
    out = parsed;
    return true;
}

std::string escapeString(const std::string& raw) {
    std::string out;
    dumpString(raw, out);
    return out;
}

}  // namespace json
}  // namespace engine

