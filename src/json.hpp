// Minimal JSON value, parser and writer. The writer reproduces Python's json.dumps(indent=N) layout.
#pragma once
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace ig {
namespace json {

class Value {
  public:
    enum Type { Null, Bool, Int, Double, String, Array, Object };
    using Members = std::vector<std::pair<std::string, Value>>;

    Value() = default;
    Value(std::nullptr_t) {}
    Value(bool b) : t_(Bool), b_(b) {}
    Value(int i) : t_(Int), i_(i) {}
    Value(long i) : t_(Int), i_(i) {}
    Value(long long i) : t_(Int), i_(i) {}
    Value(unsigned i) : t_(Int), i_(i) {}
    Value(unsigned long i) : t_(Int), i_((long long)i) {}
    Value(unsigned long long i) : t_(Int), i_((long long)i) {}
    Value(double d) : t_(Double), d_(d) {}
    Value(const char* s) : t_(String), s_(s) {}
    Value(std::string s) : t_(String), s_(std::move(s)) {}
    static Value array() { Value v; v.t_ = Array; return v; }
    static Value object() { Value v; v.t_ = Object; return v; }
    static Value str_or_null(const std::string& s, bool null) { return null ? Value() : Value(s); }

    Type type() const { return t_; }
    bool is_null() const { return t_ == Null; }
    bool is_object() const { return t_ == Object; }
    bool is_array() const { return t_ == Array; }
    bool is_string() const { return t_ == String; }
    bool is_int() const { return t_ == Int; }

    // lenient accessors
    const std::string& str() const;              // "" unless a string
    std::string as_string() const;               // strings as-is, numbers/bools converted, null -> ""
    long long num(long long dflt = 0) const;
    bool boolean(bool dflt = false) const;
    const std::vector<Value>& arr() const;       // empty unless an array
    const Members& members() const;              // empty unless an object
    const Value* get(const std::string& k) const;   // nullptr if absent / not an object
    const Value& operator[](const std::string& k) const;   // null if absent
    const Value& operator[](size_t i) const;
    size_t size() const;
    bool has(const std::string& k) const { return get(k) != nullptr; }

    // building
    Value& push(Value v);                        // arrays
    Value& set(const std::string& k, Value v);   // objects (replaces or appends)

  private:
    Type t_ = Null;
    bool b_ = false;
    long long i_ = 0;
    double d_ = 0;
    std::string s_;
    std::vector<Value> a_;
    Members o_;
};

Value parse(const std::string& text, std::string* err = nullptr);
bool load(const std::string& path, Value& out, std::string* err = nullptr);
// indent < 0: compact with Python's default ", " / ": " separators
std::string dump(const Value& v, int indent = 2);

}  // namespace json
}  // namespace ig
