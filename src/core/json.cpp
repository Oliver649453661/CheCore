#include "core/util.hpp"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace checore {

// ---- Minimal Recursive-Descent JSON Parser & Escaping-Safe Dumper ----

namespace {
struct JsonParser {
    const std::string& s;
    size_t p = 0;

    void SkipWs() {
        while (p < s.size() && (s[p] == ' ' || s[p] == '\t' || s[p] == '\r' || s[p] == '\n')) p++;
    }

    bool ParseValue(JsonValue& out, int depth = 0) {
        if (depth > 32) return false;
        SkipWs();
        if (p >= s.size()) return false;
        char c = s[p];
        if (c == '{') return ParseObject(out, depth + 1);
        if (c == '[') return ParseArray(out, depth + 1);
        if (c == '"') { out = JsonValue::MakeString(""); return ParseString(out.str); }
        if (c == 't') {
            if (s.compare(p, 4, "true") == 0) { p += 4; out = JsonValue::MakeBool(true); return true; }
            return false;
        }
        if (c == 'f') {
            if (s.compare(p, 5, "false") == 0) { p += 5; out = JsonValue::MakeBool(false); return true; }
            return false;
        }
        if (c == 'n') {
            if (s.compare(p, 4, "null") == 0) { p += 4; out = JsonValue::MakeNull(); return true; }
            return false;
        }
        if (c == '-' || (c >= '0' && c <= '9')) return ParseNumber(out);
        return false;
    }

    bool ReadHex4(unsigned& cp) {
        if (p + 4 > s.size()) return false;
        cp = 0;
        for (int i = 0; i < 4; i++) {
            char h = s[p++];
            cp <<= 4;
            if (h >= '0' && h <= '9') cp |= (unsigned)(h - '0');
            else if (h >= 'a' && h <= 'f') cp |= (unsigned)(h - 'a' + 10);
            else if (h >= 'A' && h <= 'F') cp |= (unsigned)(h - 'A' + 10);
            else return false;
        }
        return true;
    }

    bool ParseString(std::string& out) {
        if (p >= s.size() || s[p] != '"') return false;
        p++;
        out.clear();
        while (p < s.size()) {
            char c = s[p++];
            if (c == '"') return true;
            if ((unsigned char)c < 0x20) return false;
            if (c == '\\') {
                if (p >= s.size()) return false;
                char e = s[p++];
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
                        if (!ReadHex4(cp)) return false;
                        if (cp >= 0xD800 && cp <= 0xDBFF) {
                            if (p + 2 > s.size() || s[p] != '\\' || s[p + 1] != 'u') return false;
                            p += 2;
                            unsigned lo = 0;
                            if (!ReadHex4(lo) || lo < 0xDC00 || lo > 0xDFFF) return false;
                            cp = 0x10000u + (((cp - 0xD800u) << 10) | (lo - 0xDC00u));
                        } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                            return false;
                        }
                        if (cp < 0x80) {
                            out.push_back((char)cp);
                        } else if (cp < 0x800) {
                            out.push_back((char)(0xC0 | (cp >> 6)));
                            out.push_back((char)(0x80 | (cp & 0x3F)));
                        } else if (cp < 0x10000) {
                            out.push_back((char)(0xE0 | (cp >> 12)));
                            out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
                            out.push_back((char)(0x80 | (cp & 0x3F)));
                        } else {
                            out.push_back((char)(0xF0 | (cp >> 18)));
                            out.push_back((char)(0x80 | ((cp >> 12) & 0x3F)));
                            out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
                            out.push_back((char)(0x80 | (cp & 0x3F)));
                        }
                        break;
                    }
                    default: return false;
                }
            } else {
                out.push_back(c);
            }
        }
        return false;
    }

    bool ParseNumber(JsonValue& out) {
        size_t start = p;
        if (s[p] == '-') p++;
        if (p >= s.size() || s[p] < '0' || s[p] > '9') return false;
        if (s[p] == '0') {
            p++;
            if (p < s.size() && s[p] >= '0' && s[p] <= '9') return false;
        } else {
            while (p < s.size() && s[p] >= '0' && s[p] <= '9') p++;
        }
        if (p < s.size() && s[p] == '.') {
            p++;
            if (p >= s.size() || s[p] < '0' || s[p] > '9') return false;
            while (p < s.size() && s[p] >= '0' && s[p] <= '9') p++;
        }
        if (p < s.size() && (s[p] == 'e' || s[p] == 'E')) {
            p++;
            if (p < s.size() && (s[p] == '+' || s[p] == '-')) p++;
            if (p >= s.size() || s[p] < '0' || s[p] > '9') return false;
            while (p < s.size() && s[p] >= '0' && s[p] <= '9') p++;
        }
        const size_t len = p - start;
        std::string tmp;
        const char* numStr = nullptr;
        char stackBuf[128];
        if (len < sizeof(stackBuf)) {
            std::memcpy(stackBuf, s.data() + start, len);
            stackBuf[len] = '\0';
            numStr = stackBuf;
        } else {
            tmp.assign(s.data() + start, len);
            numStr = tmp.c_str();
        }
        char* endPtr = nullptr;
        double v = std::strtod(numStr, &endPtr);
        if (endPtr != numStr + len || !std::isfinite(v)) return false;
        out = JsonValue::MakeDouble(v);
        return true;
    }

    bool ParseArray(JsonValue& out, int depth) {
        out = JsonValue::MakeArray();
        p++; // '['
        SkipWs();
        if (p < s.size() && s[p] == ']') { p++; return true; }
        while (p < s.size()) {
            JsonValue elem;
            if (!ParseValue(elem, depth)) return false;
            out.arr.push_back(std::move(elem));
            SkipWs();
            if (p < s.size() && s[p] == ',') { p++; continue; }
            if (p < s.size() && s[p] == ']') { p++; return true; }
            return false;
        }
        return false;
    }

    bool ParseObject(JsonValue& out, int depth) {
        out = JsonValue::MakeObject();
        p++; // '{'
        SkipWs();
        if (p < s.size() && s[p] == '}') { p++; return true; }
        while (p < s.size()) {
            SkipWs();
            std::string key;
            if (!ParseString(key)) return false;
            SkipWs();
            if (p >= s.size() || s[p] != ':') return false;
            p++;
            JsonValue val;
            if (!ParseValue(val, depth)) return false;
            out.Set(key, std::move(val));
            SkipWs();
            if (p < s.size() && s[p] == ',') { p++; continue; }
            if (p < s.size() && s[p] == '}') { p++; return true; }
            return false;
        }
        return false;
    }
};

void EscapeJsonString(const std::string& s, std::string& out) {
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
                    out.push_back((char)c);
                }
                break;
        }
    }
    out.push_back('"');
}

void DumpJsonRec(const JsonValue& v, bool pretty, int indent, std::string& out) {
    auto nl = [&]() {
        if (!pretty) return;
        out += "\r\n";
        out.append((size_t)indent, ' ');
    };
    switch (v.type) {
        case JsonValue::Type::Null: out += "null"; break;
        case JsonValue::Type::Bool: out += (v.b ? "true" : "false"); break;
        case JsonValue::Type::Number: {
            if (!std::isfinite(v.num)) {
                out += "null";
                break;
            }
            char buf[64];
            if (std::fabs(v.num - std::round(v.num)) < 1e-9 && std::fabs(v.num) < 1e15)
                std::snprintf(buf, sizeof(buf), "%lld", (long long)std::llround(v.num));
            else
                std::snprintf(buf, sizeof(buf), "%.15g", v.num);
            out += buf;
            break;
        }
        case JsonValue::Type::String: EscapeJsonString(v.str, out); break;
        case JsonValue::Type::Array: {
            if (v.arr.empty()) { out += "[]"; break; }
            bool simple = true;
            for (const auto& e : v.arr) {
                if (e.type == JsonValue::Type::Object || e.type == JsonValue::Type::Array) { simple = false; break; }
            }
            out.push_back('[');
            if (!simple) indent += 2;
            for (size_t i = 0; i < v.arr.size(); i++) {
                if (i > 0) out += (simple && pretty) ? ", " : ",";
                if (!simple) nl();
                DumpJsonRec(v.arr[i], pretty, indent, out);
            }
            if (!simple) { indent -= 2; nl(); }
            out.push_back(']');
            break;
        }
        case JsonValue::Type::Object: {
            if (v.obj.empty()) { out += "{}"; break; }
            out.push_back('{');
            indent += 2;
            for (size_t i = 0; i < v.obj.size(); i++) {
                if (i > 0) out.push_back(',');
                nl();
                EscapeJsonString(v.obj[i].first, out);
                out += pretty ? ": " : ":";
                DumpJsonRec(v.obj[i].second, pretty, indent, out);
            }
            indent -= 2;
            nl();
            out.push_back('}');
            break;
        }
    }
}
} // namespace

bool ParseJson(const std::string& input, JsonValue& out) {
    JsonParser parser{ input, 0 };
    if (!parser.ParseValue(out)) return false;
    parser.SkipWs();
    return parser.p == input.size();
}

std::string DumpJson(const JsonValue& val, bool pretty) {
    std::string out;
    out.reserve(pretty ? 2048 : 512);
    DumpJsonRec(val, pretty, 0, out);
    return out;
}

} // namespace checore
