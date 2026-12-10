#pragma once

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

namespace mini_json {

struct Value {
    enum class Type { Null, Bool, Number, String, Array, Object };

    Type type = Type::Null;
    bool boolVal = false;
    double numVal = 0.0;
    std::string strVal;
    std::vector<Value> arrVal;
    std::map<std::string, Value> objVal;

    static Value makeNull() { return Value{}; }
    static Value makeBool(bool b) { Value v; v.type = Type::Bool; v.boolVal = b; return v; }
    static Value makeNumber(double n) { Value v; v.type = Type::Number; v.numVal = n; return v; }
    static Value makeString(std::string s) { Value v; v.type = Type::String; v.strVal = std::move(s); return v; }
    static Value makeArray() { Value v; v.type = Type::Array; return v; }
    static Value makeObject() { Value v; v.type = Type::Object; return v; }

    bool isNull() const { return type == Type::Null; }
    bool isBool() const { return type == Type::Bool; }
    bool isNumber() const { return type == Type::Number; }
    bool isString() const { return type == Type::String; }
    bool isArray() const { return type == Type::Array; }
    bool isObject() const { return type == Type::Object; }

    bool has(const std::string& key) const {
        return type == Type::Object && objVal.find(key) != objVal.end();
    }

    const Value* get(const std::string& key) const {
        if (type != Type::Object) return nullptr;
        auto it = objVal.find(key);
        return (it != objVal.end()) ? &it->second : nullptr;
    }

    std::string getString(const std::string& key, const std::string& def = "") const {
        const Value* v = get(key);
        if (!v) return def;
        if (v->isString()) return v->strVal;
        if (v->isNumber()) return numberToString(v->numVal);
        if (v->isBool()) return v->boolVal ? "true" : "false";
        return def;
    }

    double getNumber(const std::string& key, double def = 0.0) const {
        const Value* v = get(key);
        if (!v) return def;
        if (v->isNumber()) return v->numVal;
        if (v->isBool()) return v->boolVal ? 1.0 : 0.0;
        if (v->isString()) {
            char* end = nullptr;
            double d = std::strtod(v->strVal.c_str(), &end);
            if (end && end != v->strVal.c_str()) return d;
        }
        return def;
    }

    bool getBool(const std::string& key, bool def = false) const {
        const Value* v = get(key);
        if (!v) return def;
        if (v->isBool()) return v->boolVal;
        if (v->isNumber()) return v->numVal != 0.0;
        if (v->isString()) return !v->strVal.empty() && v->strVal != "false" && v->strVal != "0";
        return def;
    }

    std::string asString() const {
        if (type == Type::String) return strVal;
        if (type == Type::Number) return numberToString(numVal);
        if (type == Type::Bool) return boolVal ? "true" : "false";
        return "";
    }

    double asNumber(double def = 0.0) const {
        if (type == Type::Number) return numVal;
        if (type == Type::Bool) return boolVal ? 1.0 : 0.0;
        if (type == Type::String) {
            char* end = nullptr;
            double d = std::strtod(strVal.c_str(), &end);
            if (end && end != strVal.c_str()) return d;
        }
        return def;
    }

    bool asBool() const {
        if (type == Type::Bool) return boolVal;
        if (type == Type::Number) return numVal != 0.0;
        if (type == Type::String) return !strVal.empty() && strVal != "false" && strVal != "0";
        return false;
    }

    static std::string numberToString(double n) {
        if (!std::isfinite(n)) return "0";
        double r = std::round(n);
        if (std::fabs(n - r) < 1e-9 && std::fabs(n) < 1e15) {
            char buf[64];
            std::snprintf(buf, sizeof(buf), "%.0f", r);
            return buf;
        }
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%.6g", n);
        return buf;
    }

    static std::string escapeString(const std::string& s) {
        std::string out;
        out.reserve(s.size() + 8);
        for (unsigned char c : s) {
            switch (c) {
                case '"':  out += "\\\""; break;
                case '\\': out += "\\\\"; break;
                case '\b': out += "\\b"; break;
                case '\f': out += "\\f"; break;
                case '\n': out += "\\n"; break;
                case '\r': out += "\\r"; break;
                case '\t': out += "\\t"; break;
                default:
                    if (c < 0x20) {
                        char buf[8];
                        std::snprintf(buf, sizeof(buf), "\\u%04x", (unsigned)c);
                        out += buf;
                    } else {
                        out.push_back((char)c);
                    }
                    break;
            }
        }
        return out;
    }

    std::string dump() const {
        switch (type) {
            case Type::Null: return "null";
            case Type::Bool: return boolVal ? "true" : "false";
            case Type::Number: return numberToString(numVal);
            case Type::String: return "\"" + escapeString(strVal) + "\"";
            case Type::Array: {
                std::string out = "[";
                for (size_t i = 0; i < arrVal.size(); ++i) {
                    if (i > 0) out.push_back(',');
                    out += arrVal[i].dump();
                }
                out.push_back(']');
                return out;
            }
            case Type::Object: {
                std::string out = "{";
                bool first = true;
                for (const auto& kv : objVal) {
                    if (!first) out.push_back(',');
                    first = false;
                    out += "\"" + escapeString(kv.first) + "\":" + kv.second.dump();
                }
                out.push_back('}');
                return out;
            }
        }
        return "null";
    }
};

class Parser {
public:
    explicit Parser(const std::string& src) : m_s(src), m_pos(0) {}

    bool parse(Value& out) {
        skipWs();
        if (!parseValue(out, 0)) return false;
        return true;
    }

private:
    static constexpr int kMaxDepth = 32;

    void skipWs() {
        while (m_pos < m_s.size()) {
            char c = m_s[m_pos];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') ++m_pos;
            else break;
        }
    }

    static void appendUtf8(std::string& out, uint32_t cp) {
        if (cp <= 0x7F) {
            out.push_back((char)cp);
        } else if (cp <= 0x7FF) {
            out.push_back((char)(0xC0 | (cp >> 6)));
            out.push_back((char)(0x80 | (cp & 0x3F)));
        } else if (cp <= 0xFFFF) {
            out.push_back((char)(0xE0 | (cp >> 12)));
            out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back((char)(0x80 | (cp & 0x3F)));
        } else {
            out.push_back((char)(0xF0 | (cp >> 18)));
            out.push_back((char)(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back((char)(0x80 | (cp & 0x3F)));
        }
    }

    bool parseHex4(uint32_t& out) {
        if (m_pos + 4 > m_s.size()) return false;
        out = 0;
        for (int i = 0; i < 4; ++i) {
            char c = m_s[m_pos++];
            out <<= 4;
            if (c >= '0' && c <= '9') out |= (uint32_t)(c - '0');
            else if (c >= 'a' && c <= 'f') out |= (uint32_t)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') out |= (uint32_t)(c - 'A' + 10);
            else return false;
        }
        return true;
    }

    bool parseString(std::string& out) {
        if (m_pos >= m_s.size() || m_s[m_pos] != '"') return false;
        ++m_pos;
        out.clear();
        while (m_pos < m_s.size()) {
            char c = m_s[m_pos++];
            if (c == '"') return true;
            if (c == '\\') {
                if (m_pos >= m_s.size()) return false;
                char esc = m_s[m_pos++];
                switch (esc) {
                    case '"':  out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/':  out.push_back('/'); break;
                    case 'b':  out.push_back('\b'); break;
                    case 'f':  out.push_back('\f'); break;
                    case 'n':  out.push_back('\n'); break;
                    case 'r':  out.push_back('\r'); break;
                    case 't':  out.push_back('\t'); break;
                    case 'u': {
                        uint32_t cp = 0;
                        if (!parseHex4(cp)) return false;
                        if (cp >= 0xD800 && cp <= 0xDBFF && m_pos + 6 <= m_s.size() &&
                            m_s[m_pos] == '\\' && m_s[m_pos + 1] == 'u') {
                            m_pos += 2;
                            uint32_t low = 0;
                            if (parseHex4(low) && low >= 0xDC00 && low <= 0xDFFF) {
                                cp = 0x10000 + (((cp - 0xD800) << 10) | (low - 0xDC00));
                            }
                        }
                        appendUtf8(out, cp);
                        break;
                    }
                    default: out.push_back(esc); break;
                }
            } else {
                out.push_back(c);
            }
        }
        return false;
    }

    bool parseValue(Value& out, int depth) {
        if (depth > kMaxDepth) return false;
        skipWs();
        if (m_pos >= m_s.size()) return false;
        char c = m_s[m_pos];

        if (c == '"') {
            out.type = Value::Type::String;
            return parseString(out.strVal);
        }
        if (c == '{') {
            ++m_pos;
            out = Value::makeObject();
            skipWs();
            if (m_pos < m_s.size() && m_s[m_pos] == '}') { ++m_pos; return true; }
            while (m_pos < m_s.size()) {
                skipWs();
                std::string key;
                if (!parseString(key)) return false;
                skipWs();
                if (m_pos >= m_s.size() || m_s[m_pos] != ':') return false;
                ++m_pos;
                Value val;
                if (!parseValue(val, depth + 1)) return false;
                out.objVal[std::move(key)] = std::move(val);
                skipWs();
                if (m_pos < m_s.size() && m_s[m_pos] == ',') { ++m_pos; continue; }
                if (m_pos < m_s.size() && m_s[m_pos] == '}') { ++m_pos; return true; }
                return false;
            }
            return false;
        }
        if (c == '[') {
            ++m_pos;
            out = Value::makeArray();
            skipWs();
            if (m_pos < m_s.size() && m_s[m_pos] == ']') { ++m_pos; return true; }
            while (m_pos < m_s.size()) {
                Value item;
                if (!parseValue(item, depth + 1)) return false;
                out.arrVal.push_back(std::move(item));
                skipWs();
                if (m_pos < m_s.size() && m_s[m_pos] == ',') { ++m_pos; continue; }
                if (m_pos < m_s.size() && m_s[m_pos] == ']') { ++m_pos; return true; }
                return false;
            }
            return false;
        }
        if (c == 't' && m_s.compare(m_pos, 4, "true") == 0) {
            m_pos += 4;
            out = Value::makeBool(true);
            return true;
        }
        if (c == 'f' && m_s.compare(m_pos, 5, "false") == 0) {
            m_pos += 5;
            out = Value::makeBool(false);
            return true;
        }
        if (c == 'n' && m_s.compare(m_pos, 4, "null") == 0) {
            m_pos += 4;
            out = Value::makeNull();
            return true;
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            const char* start = m_s.c_str() + m_pos;
            char* end = nullptr;
            double d = std::strtod(start, &end);
            if (!end || end == start) return false;
            m_pos = (size_t)(end - m_s.c_str());
            out = Value::makeNumber(d);
            return true;
        }
        return false;
    }

    const std::string& m_s;
    size_t m_pos;
};

inline bool parse(const std::string& src, Value& out) {
    Parser p(src);
    return p.parse(out);
}

} // namespace mini_json
