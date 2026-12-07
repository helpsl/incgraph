#include "json.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "util.hpp"

namespace ig {
namespace json {

static const Value NULL_VALUE;
static const std::string EMPTY;
static const std::vector<Value> EMPTY_ARR;
static const Value::Members EMPTY_OBJ;

const std::string& Value::str() const { return t_ == String ? s_ : EMPTY; }

std::string Value::as_string() const {
    switch (t_) {
        case String: return s_;
        case Int: return std::to_string(i_);
        case Double: return std::to_string(d_);
        case Bool: return b_ ? "True" : "False";
        default: return "";
    }
}

long long Value::num(long long dflt) const {
    if (t_ == Int) return i_;
    if (t_ == Double) return (long long)d_;
    return dflt;
}

bool Value::boolean(bool dflt) const {
    if (t_ == Bool) return b_;
    if (t_ == Int) return i_ != 0;
    return dflt;
}

const std::vector<Value>& Value::arr() const { return t_ == Array ? a_ : EMPTY_ARR; }
const Value::Members& Value::members() const { return t_ == Object ? o_ : EMPTY_OBJ; }

const Value* Value::get(const std::string& k) const {
    if (t_ != Object) return nullptr;
    for (auto& m : o_)
        if (m.first == k) return &m.second;
    return nullptr;
}

const Value& Value::operator[](const std::string& k) const {
    const Value* v = get(k);
    return v ? *v : NULL_VALUE;
}

const Value& Value::operator[](size_t i) const { return t_ == Array && i < a_.size() ? a_[i] : NULL_VALUE; }

size_t Value::size() const { return t_ == Array ? a_.size() : t_ == Object ? o_.size() : 0; }

Value& Value::push(Value v) {
    if (t_ != Array) { *this = array(); }
    a_.push_back(std::move(v));
    return a_.back();
}

Value& Value::set(const std::string& k, Value v) {
    if (t_ != Object) { *this = object(); }
    for (auto& m : o_)
        if (m.first == k) { m.second = std::move(v); return m.second; }
    o_.emplace_back(k, std::move(v));
    return o_.back().second;
}

// ---------------------------------------------------------------------------------------
// parser
// ---------------------------------------------------------------------------------------

namespace {
struct Parser {
    const std::string& s;
    size_t i = 0;
    std::string err;

    void ws() { while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) ++i; }
    bool fail(const char* m) { if (err.empty()) err = std::string(m) + " at offset " + std::to_string(i); return false; }

    static void put_utf8(std::string& out, unsigned cp) {
        if (cp < 0x80) out += (char)cp;
        else if (cp < 0x800) { out += (char)(0xC0 | (cp >> 6)); out += (char)(0x80 | (cp & 0x3F)); }
        else if (cp < 0x10000) {
            out += (char)(0xE0 | (cp >> 12)); out += (char)(0x80 | ((cp >> 6) & 0x3F)); out += (char)(0x80 | (cp & 0x3F));
        } else {
            out += (char)(0xF0 | (cp >> 18)); out += (char)(0x80 | ((cp >> 12) & 0x3F));
            out += (char)(0x80 | ((cp >> 6) & 0x3F)); out += (char)(0x80 | (cp & 0x3F));
        }
    }

    bool hex4(unsigned& v) {
        if (i + 4 > s.size()) return fail("bad \\u escape");
        v = 0;
        for (int k = 0; k < 4; ++k) {
            char c = s[i++];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= c - '0';
            else if (c >= 'a' && c <= 'f') v |= c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') v |= c - 'A' + 10;
            else return fail("bad \\u escape");
        }
        return true;
    }

    bool string(std::string& out) {
        ++i;  // opening quote
        while (i < s.size()) {
            char c = s[i++];
            if (c == '"') return true;
            if (c != '\\') { out += c; continue; }
            if (i >= s.size()) break;
            char e = s[i++];
            switch (e) {
                case '"': out += '"'; break;
                case '\\': out += '\\'; break;
                case '/': out += '/'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'n': out += '\n'; break;
                case 'r': out += '\r'; break;
                case 't': out += '\t'; break;
                case 'u': {
                    unsigned cp = 0;
                    if (!hex4(cp)) return false;
                    if (cp >= 0xD800 && cp < 0xDC00 && i + 1 < s.size() && s[i] == '\\' && s[i + 1] == 'u') {
                        size_t save = i;
                        i += 2;
                        unsigned lo = 0;
                        if (hex4(lo) && lo >= 0xDC00 && lo < 0xE000) cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                        else i = save;
                    }
                    put_utf8(out, cp);
                    break;
                }
                default: return fail("bad escape");
            }
        }
        return fail("unterminated string");
    }

    bool value(Value& v, int depth) {
        if (depth > 512) return fail("nesting too deep");
        ws();
        if (i >= s.size()) return fail("unexpected end");
        char c = s[i];
        if (c == '{') {
            v = Value::object();
            ++i;
            ws();
            if (i < s.size() && s[i] == '}') { ++i; return true; }
            while (true) {
                ws();
                if (i >= s.size() || s[i] != '"') return fail("expected key");
                std::string k;
                if (!string(k)) return false;
                ws();
                if (i >= s.size() || s[i] != ':') return fail("expected ':'");
                ++i;
                Value child;
                if (!value(child, depth + 1)) return false;
                v.set(k, std::move(child));
                ws();
                if (i < s.size() && s[i] == ',') { ++i; continue; }
                if (i < s.size() && s[i] == '}') { ++i; return true; }
                return fail("expected ',' or '}'");
            }
        }
        if (c == '[') {
            v = Value::array();
            ++i;
            ws();
            if (i < s.size() && s[i] == ']') { ++i; return true; }
            while (true) {
                Value child;
                if (!value(child, depth + 1)) return false;
                v.push(std::move(child));
                ws();
                if (i < s.size() && s[i] == ',') { ++i; continue; }
                if (i < s.size() && s[i] == ']') { ++i; return true; }
                return fail("expected ',' or ']'");
            }
        }
        if (c == '"') {
            std::string str;
            if (!string(str)) return false;
            v = Value(std::move(str));
            return true;
        }
        if (s.compare(i, 4, "true") == 0) { i += 4; v = Value(true); return true; }
        if (s.compare(i, 5, "false") == 0) { i += 5; v = Value(false); return true; }
        if (s.compare(i, 4, "null") == 0) { i += 4; v = Value(); return true; }
        size_t start = i;
        bool is_float = false;
        if (s[i] == '-') ++i;
        while (i < s.size() && ((s[i] >= '0' && s[i] <= '9') || s[i] == '.' || s[i] == 'e' || s[i] == 'E' ||
                                s[i] == '+' || s[i] == '-')) {
            if (s[i] == '.' || s[i] == 'e' || s[i] == 'E') is_float = true;
            ++i;
        }
        if (i == start) return fail("unexpected character");
        std::string num = s.substr(start, i - start);
        if (is_float) v = Value(std::strtod(num.c_str(), nullptr));
        else v = Value((long long)std::strtoll(num.c_str(), nullptr, 10));
        return true;
    }
};
}  // namespace

Value parse(const std::string& text, std::string* err) {
    Parser p{text, 0, {}};
    Value v;
    if (!p.value(v, 0)) {
        if (err) *err = p.err;
        return Value();
    }
    if (err) err->clear();
    return v;
}

bool load(const std::string& path, Value& out, std::string* err) {
    std::string text;
    if (!read_file(path, text)) {
        if (err) *err = "cannot read " + path;
        return false;
    }
    std::string e;
    out = parse(text, &e);
    if (!e.empty()) {
        if (err) *err = path + ": " + e;
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------------------
// writer (Python json.dumps compatible, ensure_ascii=True)
// ---------------------------------------------------------------------------------------

static void put_escaped(std::string& out, const std::string& s) {
    out += '"';
    size_t i = 0, n = s.size();
    char buf[16];
    while (i < n) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x80) {
            switch (c) {
                case '"': out += "\\\""; break;
                case '\\': out += "\\\\"; break;
                case '\n': out += "\\n"; break;
                case '\r': out += "\\r"; break;
                case '\t': out += "\\t"; break;
                case '\b': out += "\\b"; break;
                case '\f': out += "\\f"; break;
                default:
                    if (c < 0x20) { std::snprintf(buf, sizeof buf, "\\u%04x", c); out += buf; }
                    else out += (char)c;
            }
            ++i;
            continue;
        }
        // decode UTF-8 (invalid bytes -> U+FFFD, as Python's errors="replace" would have produced)
        unsigned cp = 0xFFFD;
        int len = 1;
        if ((c & 0xE0) == 0xC0 && i + 1 < n) { cp = ((c & 0x1F) << 6) | (s[i + 1] & 0x3F); len = 2; }
        else if ((c & 0xF0) == 0xE0 && i + 2 < n) {
            cp = ((c & 0x0F) << 12) | ((s[i + 1] & 0x3F) << 6) | (s[i + 2] & 0x3F); len = 3;
        } else if ((c & 0xF8) == 0xF0 && i + 3 < n) {
            cp = ((c & 0x07) << 18) | ((s[i + 1] & 0x3F) << 12) | ((s[i + 2] & 0x3F) << 6) | (s[i + 3] & 0x3F);
            len = 4;
        }
        i += len;
        if (cp >= 0x10000) {
            cp -= 0x10000;
            std::snprintf(buf, sizeof buf, "\\u%04x\\u%04x", 0xD800 + (cp >> 10), 0xDC00 + (cp & 0x3FF));
        } else {
            std::snprintf(buf, sizeof buf, "\\u%04x", cp);
        }
        out += buf;
    }
    out += '"';
}

static void dump_rec(std::string& out, const Value& v, int indent, int level) {
    auto nl = [&](int lvl) {
        if (indent >= 0) { out += '\n'; out.append((size_t)(indent * lvl), ' '); }
    };
    switch (v.type()) {
        case Value::Null: out += "null"; break;
        case Value::Bool: out += v.boolean() ? "true" : "false"; break;
        case Value::Int: out += std::to_string(v.num()); break;
        case Value::Double: out += std::to_string(v.num()); break;   // never produced by incgraph
        case Value::String: put_escaped(out, v.str()); break;
        case Value::Array: {
            if (v.arr().empty()) { out += "[]"; break; }
            out += '[';
            bool first = true;
            for (auto& x : v.arr()) {
                if (!first) out += indent >= 0 ? "," : ", ";
                first = false;
                nl(level + 1);
                dump_rec(out, x, indent, level + 1);
            }
            nl(level);
            out += ']';
            break;
        }
        case Value::Object: {
            if (v.members().empty()) { out += "{}"; break; }
            out += '{';
            bool first = true;
            for (auto& m : v.members()) {
                if (!first) out += indent >= 0 ? "," : ", ";
                first = false;
                nl(level + 1);
                put_escaped(out, m.first);
                out += ": ";
                dump_rec(out, m.second, indent, level + 1);
            }
            nl(level);
            out += '}';
            break;
        }
    }
}

std::string dump(const Value& v, int indent) {
    std::string out;
    dump_rec(out, v, indent, 0);
    return out;
}

}  // namespace json
}  // namespace ig
