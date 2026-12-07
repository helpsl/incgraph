#include "genex.hpp"

#include "util.hpp"

namespace ig {

static long find_genex_end(const std::string& s, size_t start) {
    int depth = 0;
    size_t i = start;
    while (i < s.size()) {
        if (s.compare(i, 2, "$<") == 0) { ++depth; i += 2; continue; }
        if (s[i] == '>') {
            --depth;
            if (depth == 0) return (long)i;
        }
        ++i;
    }
    return -1;
}

static std::vector<std::string> split_top(const std::string& s, char sep) {
    std::vector<std::string> parts;
    std::string cur;
    int depth = 0;
    size_t i = 0;
    while (i < s.size()) {
        if (s.compare(i, 2, "$<") == 0) { ++depth; cur += "$<"; i += 2; continue; }
        char c = s[i];
        if (c == '>' && depth) --depth;
        if (c == sep && depth == 0) { parts.push_back(cur); cur.clear(); }
        else cur += c;
        ++i;
    }
    parts.push_back(cur);
    return parts;
}

static bool truthy(const std::string& v0) {
    std::string v = upper(strip(v0));
    return !(v.empty() || v == "0" || v == "OFF" || v == "NO" || v == "FALSE" || v == "N" || v == "IGNORE" ||
             v == "NOTFOUND" || ends_with(v, "-NOTFOUND"));
}

static std::string eval_one(const std::string& body, GenexContext& ctx);

std::string eval_genex(const std::string& s, GenexContext& ctx) {
    std::string out;
    size_t i = 0;
    while (i < s.size()) {
        if (s.compare(i, 2, "$<") == 0) {
            long end = find_genex_end(s, i);
            if (end < 0) {
                ctx.unresolved.push_back(s);
                return out;
            }
            out += eval_one(s.substr(i + 2, (size_t)end - i - 2), ctx);
            i = (size_t)end + 1;
        } else {
            out += s[i++];
        }
    }
    return out;
}

static const char* const LANG_IDS[] = {"C", "CXX", "CUDA", "OBJC", "OBJCXX", "Fortran", "HIP"};

static std::string eval_one(const std::string& body, GenexContext& ctx) {
    auto parts = split_top(body, ':');
    std::string name = strip(eval_genex(parts[0], ctx));
    bool has_arg = parts.size() > 1;
    std::vector<std::string> rest(parts.begin() + (has_arg ? 1 : (long)parts.size()), parts.end());
    std::string raw_arg = has_arg ? join(rest, ":") : "";
    auto arg = [&]() { return eval_genex(raw_arg, ctx); };
    auto in_list = [&](const std::string& v) -> std::string {
        for (auto& x : split(arg(), ','))
            if (strip(x) == v) return "1";
        return "0";
    };
    auto cid = [&](const std::string& lang) {
        auto it = ctx.compiler_ids.find(lang);
        return it == ctx.compiler_ids.end() ? std::string() : it->second;
    };

    if (name == "0") return "";
    if (name == "1") return arg();
    if (name == "BUILD_INTERFACE" || name == "BUILD_LOCAL_INTERFACE") return arg();
    if (name == "INSTALL_INTERFACE" || name == "LINK_ONLY") return "";   // LINK_ONLY: no usage requirements
    if (name == "CONFIG") {
        if (!has_arg) return ctx.config;
        for (auto& c : split(arg(), ','))
            if (upper(strip(c)) == upper(ctx.config)) return "1";
        return "0";
    }
    if (name == "BOOL") return truthy(arg()) ? "1" : "0";
    if (name == "NOT") return strip(arg()) == "1" ? "0" : "1";
    if (name == "AND") {
        for (auto& x : split_top(arg(), ','))
            if (strip(x) != "1") return "0";
        return "1";
    }
    if (name == "OR") {
        for (auto& x : split_top(arg(), ','))
            if (strip(x) == "1") return "1";
        return "0";
    }
    if (name == "STREQUAL" || name == "EQUAL") {
        std::string a = arg();
        size_t c = a.find(',');
        std::string l = c == std::string::npos ? a : a.substr(0, c);
        std::string r = c == std::string::npos ? "" : a.substr(c + 1);
        return l == r ? "1" : "0";
    }
    if (name == "IF") {
        auto p = split_top(raw_arg, ',');
        while (p.size() < 3) p.push_back("");
        return eval_genex(strip(eval_genex(p[0], ctx)) == "1" ? p[1] : p[2], ctx);
    }
    if (name == "COMPILE_LANGUAGE" || name == "LINK_LANGUAGE") return has_arg ? in_list(ctx.lang) : ctx.lang;
    if (name == "COMPILE_LANG_AND_ID") {
        std::vector<std::string> items;
        for (auto& x : split(arg(), ',')) items.push_back(strip(x));
        if (items.empty() || items[0] != ctx.lang) return "0";
        for (size_t k = 1; k < items.size(); ++k)
            if (items[k] == cid(ctx.lang)) return "1";
        return "0";
    }
    for (const char* l : LANG_IDS) {
        if (name == std::string(l) + "_COMPILER_ID") return has_arg ? in_list(cid(l)) : cid(l);
    }
    if (name == "PLATFORM_ID") return has_arg ? in_list(ctx.platform) : ctx.platform;
    if (name == "TARGET_NAME") return arg();
    if (name == "TARGET_NAME_IF_EXISTS") {
        std::string a = arg();
        return ctx.known_targets.count(a) ? a : "";
    }
    if (name == "TARGET_EXISTS") return ctx.known_targets.count(arg()) ? "1" : "0";
    if (name == "SEMICOLON") return ";";
    if (name == "COMMA") return ",";
    if (name == "ANGLE-R") return ">";
    if (name == "LOWER_CASE") return lower(arg());
    if (name == "UPPER_CASE") return upper(arg());
    ctx.unresolved.push_back("$<" + body + ">");
    return "";
}

std::vector<std::string> eval_list(const std::string& value, GenexContext& ctx) {
    std::vector<std::string> out;
    if (value.empty()) return out;
    for (auto& x : split(eval_genex(value, ctx), ';'))
        if (!strip(x).empty()) out.push_back(x);
    return out;
}

}  // namespace ig
