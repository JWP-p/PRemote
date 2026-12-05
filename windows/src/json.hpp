#pragma once

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iomanip>
#include <limits>
#include <map>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace premote {

struct Json {
    using Array = std::vector<Json>;
    using Object = std::map<std::string, Json>;

    enum class Type { Null, Bool, Number, String, Array, Object };

    std::variant<std::nullptr_t, bool, double, std::string, Array, Object> value = nullptr;

    Json() : value(nullptr) {}
    Json(std::nullptr_t) : value(nullptr) {}
    Json(bool b) : value(b) {}
    Json(int i) : value(static_cast<double>(i)) {}
    Json(int64_t i) : value(static_cast<double>(i)) {}
    Json(uint64_t u) : value(static_cast<double>(u)) {}
    Json(double d) : value(d) {}
    Json(const char* s) : value(std::string(s ? s : "")) {}
    Json(std::string s) : value(std::move(s)) {}
    Json(Array a) : value(std::move(a)) {}
    Json(Object o) : value(std::move(o)) {}

    static Json object() { return Json(Object{}); }
    static Json array() { return Json(Array{}); }

    Type type() const {
        return static_cast<Type>(value.index());
    }
    bool is_null() const { return std::holds_alternative<std::nullptr_t>(value); }
    bool is_bool() const { return std::holds_alternative<bool>(value); }
    bool is_number() const { return std::holds_alternative<double>(value); }
    bool is_string() const { return std::holds_alternative<std::string>(value); }
    bool is_array() const { return std::holds_alternative<Array>(value); }
    bool is_object() const { return std::holds_alternative<Object>(value); }

    bool as_bool(bool def = false) const { return is_bool() ? std::get<bool>(value) : def; }
    double as_double(double def = 0.0) const { return is_number() ? std::get<double>(value) : def; }
    int64_t as_int64(int64_t def = 0) const {
        if (!is_number()) return def;
        double d = std::get<double>(value);
        if (!std::isfinite(d)) return def;
        return static_cast<int64_t>(d);
    }
    uint64_t as_uint64(uint64_t def = 0) const {
        if (!is_number()) return def;
        double d = std::get<double>(value);
        if (!std::isfinite(d) || d < 0) return def;
        return static_cast<uint64_t>(d);
    }
    const std::string& as_string() const {
        static const std::string empty;
        return is_string() ? std::get<std::string>(value) : empty;
    }
    const Array& as_array() const {
        static const Array empty;
        return is_array() ? std::get<Array>(value) : empty;
    }
    const Object& as_object() const {
        static const Object empty;
        return is_object() ? std::get<Object>(value) : empty;
    }

    bool contains(const std::string& key) const {
        if (!is_object()) return false;
        const auto& o = std::get<Object>(value);
        return o.find(key) != o.end();
    }

    const Json* get(const std::string& key) const {
        if (!is_object()) return nullptr;
        const auto& o = std::get<Object>(value);
        auto it = o.find(key);
        return it == o.end() ? nullptr : &it->second;
    }

    std::optional<std::string> get_string(const std::string& key) const {
        const Json* p = get(key);
        if (!p || !p->is_string()) return std::nullopt;
        return p->as_string();
    }

    std::optional<bool> get_bool(const std::string& key) const {
        const Json* p = get(key);
        if (!p || !p->is_bool()) return std::nullopt;
        return p->as_bool();
    }

    std::optional<double> get_double(const std::string& key) const {
        const Json* p = get(key);
        if (!p || !p->is_number()) return std::nullopt;
        return p->as_double();
    }

    std::optional<int64_t> get_int64(const std::string& key) const {
        const Json* p = get(key);
        if (!p || !p->is_number()) return std::nullopt;
        double d = p->as_double();
        if (!std::isfinite(d)) return std::nullopt;
        return static_cast<int64_t>(d);
    }

    std::optional<uint64_t> get_uint64(const std::string& key) const {
        const Json* p = get(key);
        if (!p || !p->is_number()) return std::nullopt;
        double d = p->as_double();
        if (!std::isfinite(d) || d < 0) return std::nullopt;
        return static_cast<uint64_t>(d);
    }

    Json& operator[](const std::string& key) {
        if (!is_object()) value = Object{};
        return std::get<Object>(value)[key];
    }

    void push_back(Json item) {
        if (!is_array()) value = Array{};
        std::get<Array>(value).push_back(std::move(item));
    }

    std::string dump() const {
        std::string out;
        dump_into(out);
        return out;
    }

    static std::optional<Json> parse(std::string_view input) {
        Parser p{input, 0, 0};
        p.skip_ws();
        auto val = p.parse_value();
        if (!val) return std::nullopt;
        p.skip_ws();
        if (p.pos != p.src.size()) return std::nullopt;
        return val;
    }

private:
    static void append_escaped(std::string& out, const std::string& s) {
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
                    if (c < 0x20) {
                        char buf[8];
                        std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                        out += buf;
                    } else {
                        out.push_back(static_cast<char>(c));
                    }
                    break;
            }
        }
        out.push_back('"');
    }

    void dump_into(std::string& out) const {
        switch (type()) {
            case Type::Null:
                out += "null";
                break;
            case Type::Bool:
                out += std::get<bool>(value) ? "true" : "false";
                break;
            case Type::Number: {
                double d = std::get<double>(value);
                if (!std::isfinite(d)) {
                    out += "null";
                } else {
                    double integral = 0.0;
                    if (std::modf(d, &integral) == 0.0 && d >= -9007199254740991.0 && d <= 9007199254740991.0) {
                        char buf[64];
                        std::snprintf(buf, sizeof(buf), "%.0f", d);
                        if (std::string_view(buf) == "-0") out += "0";
                        else out += buf;
                    } else {
                        char buf[64];
                        std::snprintf(buf, sizeof(buf), "%.15g", d);
                        out += buf;
                    }
                }
                break;
            }
            case Type::String:
                append_escaped(out, std::get<std::string>(value));
                break;
            case Type::Array: {
                out.push_back('[');
                const auto& arr = std::get<Array>(value);
                for (size_t i = 0; i < arr.size(); ++i) {
                    if (i > 0) out.push_back(',');
                    arr[i].dump_into(out);
                }
                out.push_back(']');
                break;
            }
            case Type::Object: {
                out.push_back('{');
                const auto& obj = std::get<Object>(value);
                bool first = true;
                for (const auto& [k, v] : obj) {
                    if (!first) out.push_back(',');
                    first = false;
                    append_escaped(out, k);
                    out.push_back(':');
                    v.dump_into(out);
                }
                out.push_back('}');
                break;
            }
        }
    }

    struct Parser {
        std::string_view src;
        size_t pos;
        int depth;

        void skip_ws() {
            while (pos < src.size()) {
                char c = src[pos];
                if (c == ' ' || c == '\t' || c == '\r' || c == '\n') ++pos;
                else break;
            }
        }

        static void append_utf8(std::string& out, uint32_t cp) {
            if (cp <= 0x7F) {
                out.push_back(static_cast<char>(cp));
            } else if (cp <= 0x7FF) {
                out.push_back(static_cast<char>(0xC0 | ((cp >> 6) & 0x1F)));
                out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            } else if (cp <= 0xFFFF) {
                out.push_back(static_cast<char>(0xE0 | ((cp >> 12) & 0x0F)));
                out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            } else if (cp <= 0x10FFFF) {
                out.push_back(static_cast<char>(0xF0 | ((cp >> 18) & 0x07)));
                out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
                out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            }
        }

        std::optional<uint16_t> parse_hex4() {
            if (pos + 4 > src.size()) return std::nullopt;
            uint16_t val = 0;
            for (int i = 0; i < 4; ++i) {
                char c = src[pos++];
                val <<= 4;
                if (c >= '0' && c <= '9') val |= (c - '0');
                else if (c >= 'a' && c <= 'f') val |= (c - 'a' + 10);
                else if (c >= 'A' && c <= 'F') val |= (c - 'A' + 10);
                else return std::nullopt;
            }
            return val;
        }

        std::optional<std::string> parse_string() {
            if (pos >= src.size() || src[pos] != '"') return std::nullopt;
            ++pos;
            std::string out;
            while (pos < src.size()) {
                unsigned char c = static_cast<unsigned char>(src[pos++]);
                if (c == '"') return out;
                if (c < 0x20) return std::nullopt;
                if (c == '\\') {
                    if (pos >= src.size()) return std::nullopt;
                    char esc = src[pos++];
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
                            auto hi = parse_hex4();
                            if (!hi) return std::nullopt;
                            uint32_t cp = *hi;
                            if (cp >= 0xD800 && cp <= 0xDBFF) {
                                if (pos + 2 > src.size() || src[pos] != '\\' || src[pos + 1] != 'u') return std::nullopt;
                                pos += 2;
                                auto lo = parse_hex4();
                                if (!lo || *lo < 0xDC00 || *lo > 0xDFFF) return std::nullopt;
                                cp = 0x10000 + (((cp - 0xD800) << 10) | (*lo - 0xDC00));
                            } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                                return std::nullopt;
                            }
                            append_utf8(out, cp);
                            break;
                        }
                        default: return std::nullopt;
                    }
                } else {
                    out.push_back(static_cast<char>(c));
                }
            }
            return std::nullopt;
        }

        std::optional<Json> parse_number() {
            size_t start = pos;
            if (pos < src.size() && src[pos] == '-') ++pos;
            if (pos >= src.size()) return std::nullopt;
            if (src[pos] == '0') {
                ++pos;
            } else if (src[pos] >= '1' && src[pos] <= '9') {
                while (pos < src.size() && src[pos] >= '0' && src[pos] <= '9') ++pos;
            } else {
                return std::nullopt;
            }
            if (pos < src.size() && src[pos] == '.') {
                ++pos;
                if (pos >= src.size() || src[pos] < '0' || src[pos] > '9') return std::nullopt;
                while (pos < src.size() && src[pos] >= '0' && src[pos] <= '9') ++pos;
            }
            if (pos < src.size() && (src[pos] == 'e' || src[pos] == 'E')) {
                ++pos;
                if (pos < src.size() && (src[pos] == '+' || src[pos] == '-')) ++pos;
                if (pos >= src.size() || src[pos] < '0' || src[pos] > '9') return std::nullopt;
                while (pos < src.size() && src[pos] >= '0' && src[pos] <= '9') ++pos;
            }
            std::string num_str(src.substr(start, pos - start));
            char* endptr = nullptr;
            double d = std::strtod(num_str.c_str(), &endptr);
            if (!endptr || static_cast<size_t>(endptr - num_str.c_str()) != num_str.size() || !std::isfinite(d)) {
                return std::nullopt;
            }
            return Json(d);
        }

        std::optional<Json> parse_value() {
            if (depth > 64) return std::nullopt;
            skip_ws();
            if (pos >= src.size()) return std::nullopt;
            char c = src[pos];
            if (c == 'n') {
                if (src.substr(pos, 4) == "null") { pos += 4; return Json(nullptr); }
                return std::nullopt;
            }
            if (c == 't') {
                if (src.substr(pos, 4) == "true") { pos += 4; return Json(true); }
                return std::nullopt;
            }
            if (c == 'f') {
                if (src.substr(pos, 5) == "false") { pos += 5; return Json(false); }
                return std::nullopt;
            }
            if (c == '"') {
                auto s = parse_string();
                if (!s) return std::nullopt;
                return Json(std::move(*s));
            }
            if (c == '[') {
                ++pos;
                ++depth;
                Array arr;
                skip_ws();
                if (pos < src.size() && src[pos] == ']') {
                    ++pos;
                    --depth;
                    return Json(std::move(arr));
                }
                while (true) {
                    auto item = parse_value();
                    if (!item) return std::nullopt;
                    arr.push_back(std::move(*item));
                    skip_ws();
                    if (pos >= src.size()) return std::nullopt;
                    if (src[pos] == ']') { ++pos; --depth; return Json(std::move(arr)); }
                    if (src[pos] != ',') return std::nullopt;
                    ++pos;
                }
            }
            if (c == '{') {
                ++pos;
                ++depth;
                Object obj;
                skip_ws();
                if (pos < src.size() && src[pos] == '}') {
                    ++pos;
                    --depth;
                    return Json(std::move(obj));
                }
                while (true) {
                    skip_ws();
                    auto k = parse_string();
                    if (!k) return std::nullopt;
                    skip_ws();
                    if (pos >= src.size() || src[pos] != ':') return std::nullopt;
                    ++pos;
                    auto v = parse_value();
                    if (!v) return std::nullopt;
                    obj[std::move(*k)] = std::move(*v);
                    skip_ws();
                    if (pos >= src.size()) return std::nullopt;
                    if (src[pos] == '}') { ++pos; --depth; return Json(std::move(obj)); }
                    if (src[pos] != ',') return std::nullopt;
                    ++pos;
                }
            }
            if (c == '-' || (c >= '0' && c <= '9')) {
                return parse_number();
            }
            return std::nullopt;
        }
    };
};

} // namespace premote
