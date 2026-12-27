#include "core/json.hpp"

#include <cctype>
#include <cmath>
#include <cstdlib>
#include <iomanip>
#include <sstream>

namespace nshb::core {

namespace {

void append_escaped_string(std::string& out, const std::string& s) {
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20U) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(c));
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    out.push_back('"');
}

void append_utf8(std::string& out, uint32_t cp) {
    if (cp <= 0x7FU) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFU) {
        out.push_back(static_cast<char>(0xC0U | ((cp >> 6) & 0x1FU)));
        out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
    } else if (cp <= 0xFFFFU) {
        out.push_back(static_cast<char>(0xE0U | ((cp >> 12) & 0x0FU)));
        out.push_back(static_cast<char>(0x80U | ((cp >> 6) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
    } else if (cp <= 0x10FFFFU) {
        out.push_back(static_cast<char>(0xF0U | ((cp >> 18) & 0x07U)));
        out.push_back(static_cast<char>(0x80U | ((cp >> 12) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | ((cp >> 6) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
    }
}

class Parser {
public:
    Parser(const std::string& input, int max_depth) : s_(input), max_depth_(max_depth) {}

    JsonParseResult parse() {
        skip_ws();
        JsonValue val;
        if (!parse_value(val, 0)) {
            return {false, {}, error_};
        }
        skip_ws();
        if (pos_ != s_.size()) {
            return {false, {}, "Trailing characters after JSON document"};
        }
        return {true, std::move(val), ""};
    }

private:
    void skip_ws() {
        while (pos_ < s_.size() &&
               (s_[pos_] == ' ' || s_[pos_] == '\t' || s_[pos_] == '\r' || s_[pos_] == '\n')) {
            ++pos_;
        }
    }

    bool parse_value(JsonValue& out, int depth) {
        if (depth > max_depth_) {
            error_ = "Maximum JSON nesting depth exceeded";
            return false;
        }
        skip_ws();
        if (pos_ >= s_.size()) {
            error_ = "Unexpected end of JSON input";
            return false;
        }
        char c = s_[pos_];
        if (c == 'n') return parse_literal("null", JsonValue(nullptr), out);
        if (c == 't') return parse_literal("true", JsonValue(true), out);
        if (c == 'f') return parse_literal("false", JsonValue(false), out);
        if (c == '"') {
            std::string str;
            if (!parse_string(str)) return false;
            out = JsonValue(std::move(str));
            return true;
        }
        if (c == '[') return parse_array(out, depth + 1);
        if (c == '{') return parse_object(out, depth + 1);
        if (c == '-' || std::isdigit(static_cast<unsigned char>(c))) return parse_number(out);

        error_ = "Unexpected character in JSON";
        return false;
    }

    bool parse_literal(const char* lit, JsonValue val, JsonValue& out) {
        size_t i = 0;
        while (lit[i] != '\0') {
            if (pos_ >= s_.size() || s_[pos_] != lit[i]) {
                error_ = std::string("Invalid JSON literal, expected ") + lit;
                return false;
            }
            ++pos_;
            ++i;
        }
        out = std::move(val);
        return true;
    }

    bool parse_hex4(uint32_t& code) {
        if (pos_ + 4 > s_.size()) {
            error_ = "Truncated \\u escape in JSON string";
            return false;
        }
        code = 0;
        for (int i = 0; i < 4; ++i) {
            char c = s_[pos_++];
            code <<= 4;
            if (c >= '0' && c <= '9') code |= static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') code |= static_cast<uint32_t>(10 + c - 'a');
            else if (c >= 'A' && c <= 'F') code |= static_cast<uint32_t>(10 + c - 'A');
            else {
                error_ = "Invalid hex digit in \\u escape";
                return false;
            }
        }
        return true;
    }

    bool parse_string(std::string& out) {
        if (pos_ >= s_.size() || s_[pos_] != '"') {
            error_ = "Expected '\"'";
            return false;
        }
        ++pos_;
        out.clear();
        while (pos_ < s_.size()) {
            unsigned char c = static_cast<unsigned char>(s_[pos_++]);
            if (c == '"') {
                return true;
            }
            if (c < 0x20U) {
                error_ = "Unescaped control character in JSON string";
                return false;
            }
            if (c != '\\') {
                out.push_back(static_cast<char>(c));
                continue;
            }
            if (pos_ >= s_.size()) {
                error_ = "Unterminated escape sequence in JSON string";
                return false;
            }
            char esc = s_[pos_++];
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
                    uint32_t cp = 0;
                    if (!parse_hex4(cp)) return false;
                    if (cp >= 0xD800U && cp <= 0xDBFFU) {
                        if (pos_ + 2 <= s_.size() && s_[pos_] == '\\' && s_[pos_ + 1] == 'u') {
                            pos_ += 2;
                            uint32_t low = 0;
                            if (!parse_hex4(low)) return false;
                            if (low >= 0xDC00U && low <= 0xDFFFU) {
                                cp = 0x10000U + (((cp - 0xD800U) << 10) | (low - 0xDC00U));
                            }
                        }
                    }
                    append_utf8(out, cp);
                    break;
                }
                default:
                    error_ = "Invalid escape sequence in JSON string";
                    return false;
            }
        }
        error_ = "Unterminated JSON string";
        return false;
    }

    bool parse_number(JsonValue& out) {
        size_t start = pos_;
        bool is_float = false;
        if (s_[pos_] == '-') ++pos_;
        if (pos_ >= s_.size()) {
            error_ = "Invalid JSON number";
            return false;
        }
        if (s_[pos_] == '0') {
            ++pos_;
        } else if (std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
            while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
        } else {
            error_ = "Invalid JSON number";
            return false;
        }
        if (pos_ < s_.size() && s_[pos_] == '.') {
            is_float = true;
            ++pos_;
            if (pos_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
                error_ = "Invalid fraction in JSON number";
                return false;
            }
            while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
        }
        if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
            is_float = true;
            ++pos_;
            if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
            if (pos_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
                error_ = "Invalid exponent in JSON number";
                return false;
            }
            while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
        }

        std::string num_str = s_.substr(start, pos_ - start);
        if (!is_float) {
            char* endp = nullptr;
            errno = 0;
            long long v = std::strtoll(num_str.c_str(), &endp, 10);
            if (errno == 0 && endp && *endp == '\0') {
                out = JsonValue(static_cast<int64_t>(v));
                return true;
            }
        }
        char* endp = nullptr;
        errno = 0;
        double d = std::strtod(num_str.c_str(), &endp);
        if (errno != 0 || !endp || *endp != '\0' || !std::isfinite(d)) {
            error_ = "Numeric overflow in JSON";
            return false;
        }
        out = JsonValue(d);
        return true;
    }

    bool parse_array(JsonValue& out, int depth) {
        ++pos_; // skip '['
        JsonValue::Array arr;
        skip_ws();
        if (pos_ < s_.size() && s_[pos_] == ']') {
            ++pos_;
            out = JsonValue(std::move(arr));
            return true;
        }
        while (pos_ < s_.size()) {
            JsonValue elem;
            if (!parse_value(elem, depth)) return false;
            arr.push_back(std::move(elem));
            skip_ws();
            if (pos_ >= s_.size()) break;
            if (s_[pos_] == ']') {
                ++pos_;
                out = JsonValue(std::move(arr));
                return true;
            }
            if (s_[pos_] != ',') {
                error_ = "Expected ',' or ']' in JSON array";
                return false;
            }
            ++pos_;
        }
        error_ = "Unterminated JSON array";
        return false;
    }

    bool parse_object(JsonValue& out, int depth) {
        ++pos_; // skip '{'
        JsonValue::Object obj;
        skip_ws();
        if (pos_ < s_.size() && s_[pos_] == '}') {
            ++pos_;
            out = JsonValue(std::move(obj));
            return true;
        }
        while (pos_ < s_.size()) {
            skip_ws();
            std::string key;
            if (!parse_string(key)) return false;
            skip_ws();
            if (pos_ >= s_.size() || s_[pos_] != ':') {
                error_ = "Expected ':' after JSON object key";
                return false;
            }
            ++pos_;
            JsonValue val;
            if (!parse_value(val, depth)) return false;
            obj[std::move(key)] = std::move(val);
            skip_ws();
            if (pos_ >= s_.size()) break;
            if (s_[pos_] == '}') {
                ++pos_;
                out = JsonValue(std::move(obj));
                return true;
            }
            if (s_[pos_] != ',') {
                error_ = "Expected ',' or '}' in JSON object";
                return false;
            }
            ++pos_;
        }
        error_ = "Unterminated JSON object";
        return false;
    }

    const std::string& s_;
    size_t pos_ = 0;
    int max_depth_ = 64;
    std::string error_;
};

} // namespace

std::string JsonValue::dump(int indent) const {
    std::string out;
    dump_impl(out, indent, 0);
    return out;
}

void JsonValue::dump_impl(std::string& out, int indent, int depth) const {
    auto pad = [&](int d) {
        if (indent > 0) {
            out.append(static_cast<size_t>(d * indent), ' ');
        }
    };

    switch (type_) {
        case Type::Null:
            out += "null";
            break;
        case Type::Bool:
            out += (bool_val_ ? "true" : "false");
            break;
        case Type::Int:
            out += std::to_string(int_val_);
            break;
        case Type::Double: {
            std::ostringstream oss;
            oss << std::setprecision(15) << double_val_;
            out += oss.str();
            break;
        }
        case Type::String:
            append_escaped_string(out, str_val_);
            break;
        case Type::Array: {
            if (arr_val_.empty()) {
                out += "[]";
                break;
            }
            out.push_back('[');
            if (indent > 0) out.push_back('\n');
            for (size_t i = 0; i < arr_val_.size(); ++i) {
                pad(depth + 1);
                arr_val_[i].dump_impl(out, indent, depth + 1);
                if (i + 1 < arr_val_.size()) out.push_back(',');
                if (indent > 0) out.push_back('\n');
            }
            pad(depth);
            out.push_back(']');
            break;
        }
        case Type::Object: {
            if (obj_val_.empty()) {
                out += "{}";
                break;
            }
            out.push_back('{');
            if (indent > 0) out.push_back('\n');
            size_t idx = 0;
            for (const auto& kv : obj_val_) {
                pad(depth + 1);
                append_escaped_string(out, kv.first);
                out += (indent > 0 ? ": " : ":");
                kv.second.dump_impl(out, indent, depth + 1);
                if (++idx < obj_val_.size()) out.push_back(',');
                if (indent > 0) out.push_back('\n');
            }
            pad(depth);
            out.push_back('}');
            break;
        }
    }
}

JsonParseResult parse_json(const std::string& input, int max_depth) {
    Parser parser(input, max_depth);
    return parser.parse();
}

} // namespace nshb::core
