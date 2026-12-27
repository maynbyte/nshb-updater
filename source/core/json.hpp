#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace nshb::core {

class JsonValue {
public:
    enum class Type {
        Null,
        Bool,
        Int,
        Double,
        String,
        Array,
        Object,
    };

    using Array = std::vector<JsonValue>;
    using Object = std::map<std::string, JsonValue>;

    JsonValue() : type_(Type::Null) {}
    JsonValue(std::nullptr_t) : type_(Type::Null) {}
    JsonValue(bool b) : type_(Type::Bool), bool_val_(b) {}
    JsonValue(int v) : type_(Type::Int), int_val_(v) {}
    JsonValue(int64_t v) : type_(Type::Int), int_val_(v) {}
    JsonValue(uint64_t v) : type_(Type::Int), int_val_(static_cast<int64_t>(v)) {}
    JsonValue(double d) : type_(Type::Double), double_val_(d) {}
    JsonValue(const char* s) : type_(Type::String), str_val_(s ? s : "") {}
    JsonValue(std::string s) : type_(Type::String), str_val_(std::move(s)) {}
    JsonValue(Array a) : type_(Type::Array), arr_val_(std::move(a)) {}
    JsonValue(Object o) : type_(Type::Object), obj_val_(std::move(o)) {}

    static JsonValue make_object() { return JsonValue(Object{}); }
    static JsonValue make_array() { return JsonValue(Array{}); }

    Type type() const { return type_; }
    bool is_null() const { return type_ == Type::Null; }
    bool is_bool() const { return type_ == Type::Bool; }
    bool is_int() const { return type_ == Type::Int; }
    bool is_number() const { return type_ == Type::Int || type_ == Type::Double; }
    bool is_string() const { return type_ == Type::String; }
    bool is_array() const { return type_ == Type::Array; }
    bool is_object() const { return type_ == Type::Object; }

    bool as_bool(bool def = false) const { return is_bool() ? bool_val_ : def; }
    int64_t as_int(int64_t def = 0) const {
        if (is_int()) return int_val_;
        if (type_ == Type::Double) return static_cast<int64_t>(double_val_);
        return def;
    }
    uint64_t as_uint(uint64_t def = 0) const {
        if (is_int() && int_val_ >= 0) return static_cast<uint64_t>(int_val_);
        return def;
    }
    double as_double(double def = 0.0) const {
        if (type_ == Type::Double) return double_val_;
        if (is_int()) return static_cast<double>(int_val_);
        return def;
    }
    const std::string& as_string() const { return str_val_; }
    std::string as_string_or(const std::string& def) const { return is_string() ? str_val_ : def; }
    const Array& as_array() const { return arr_val_; }
    Array& as_array() { return arr_val_; }
    const Object& as_object() const { return obj_val_; }
    Object& as_object() { return obj_val_; }

    bool has(const std::string& key) const {
        return is_object() && obj_val_.find(key) != obj_val_.end();
    }

    const JsonValue* get(const std::string& key) const {
        if (!is_object()) return nullptr;
        auto it = obj_val_.find(key);
        return it == obj_val_.end() ? nullptr : &it->second;
    }

    void set(const std::string& key, JsonValue val) {
        if (type_ != Type::Object) {
            type_ = Type::Object;
            obj_val_.clear();
        }
        obj_val_[key] = std::move(val);
    }

    void push_back(JsonValue val) {
        if (type_ != Type::Array) {
            type_ = Type::Array;
            arr_val_.clear();
        }
        arr_val_.push_back(std::move(val));
    }

    std::string dump(int indent = 2) const;

private:
    void dump_impl(std::string& out, int indent, int depth) const;

    Type type_ = Type::Null;
    bool bool_val_ = false;
    int64_t int_val_ = 0;
    double double_val_ = 0.0;
    std::string str_val_;
    Array arr_val_;
    Object obj_val_;
};

struct JsonParseResult {
    bool ok = false;
    JsonValue value;
    std::string error;
};

JsonParseResult parse_json(const std::string& input, int max_depth = 64);

} // namespace nshb::core
