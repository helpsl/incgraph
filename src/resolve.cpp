#include "resolve.hpp"

#include <unordered_map>

namespace ig {

// ---------------------------------------------------------------------------------------
// parsing
// ---------------------------------------------------------------------------------------

std::string strip_comments(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    size_t i = 0, n = text.size();
    char in_str = 0;
    while (i < n) {
        char c = text[i];
        if (in_str) {
            out += c;
            if (c == '\\' && i + 1 < n) {
                out += text[i + 1];
                i += 2;
                continue;
            }
            if (c == in_str || c == '\n') in_str = 0;
            ++i;
            continue;
        }
        if (c == '/' && i + 1 < n && text[i + 1] == '*') {
            size_t j = text.find("*/", i + 2);
            j = j == std::string::npos ? n : j + 2;
            size_t nl = 0;
            for (size_t k = i; k < j; ++k)
                if (text[k] == '\n') ++nl;
            if (nl) out.append(nl, '\n');
            else out += ' ';
            i = j;
            continue;
        }
        if (c == '/' && i + 1 < n && text[i + 1] == '/') {
            size_t j = text.find('\n', i);
            i = j == std::string::npos ? n : j;
            continue;
        }
        if (c == '"' || c == '\'') in_str = c;
        out += c;
        ++i;
    }
    return out;
}

std::string FileInfo::guard_desc() const {
    if (!guard.empty()) return "include guard " + guard;
    if (pragma_once) return "#pragma once";
    return "no include guard";
}

static bool match_directive(const std::string& line, std::string& name, std::string& rest) {
    size_t i = 0, n = line.size();
    while (i < n && is_space(line[i])) ++i;
    if (i >= n || line[i] != '#') return false;
    ++i;
    while (i < n && is_space(line[i])) ++i;
    size_t s = i;
    while (i < n && is_word((unsigned char)line[i])) ++i;
    if (i == s) return false;
    name = line.substr(s, i - s);
    while (i < n && is_space(line[i])) ++i;
    rest = strip(line.substr(i));
    return true;
}

static bool match_include_arg(const std::string& rest, char& kind, std::string& name) {
    if (rest.empty() || (rest[0] != '<' && rest[0] != '"')) return false;
    size_t j = 1;
    while (j < rest.size() && rest[j] != '>' && rest[j] != '"') ++j;
    if (j == 1 || j >= rest.size()) return false;
    kind = rest[0];
    name = strip(rest.substr(1, j - 1));
    return true;
}

static std::unordered_map<std::string, FileInfo> g_parse;

const FileInfo& parse_file(const std::string& path) {
    std::string rp = real(path);
    auto it = g_parse.find(rp);
    if (it != g_parse.end()) return it->second;
    FileInfo& info = g_parse[rp];
    std::string text;
    if (!read_file(path, text)) return info;
    // universal newlines, as Python's text mode would read the file
    if (text.find('\r') != std::string::npos) {
        text = replace_all(text, "\r\n", "\n");
        for (auto& c : text)
            if (c == '\r') c = '\n';
    }
    text = replace_all(strip_comments(text), "\\\n", " ");
    struct D { long long ln; std::string d, rest; };
    std::vector<D> directives;
    long long ln = 0;
    for (auto& line : split(text, '\n')) {
        ++ln;
        std::string d, rest;
        if (match_directive(line, d, rest)) directives.push_back({ln, d, rest});
    }
    long guard_idx = -1;
    if (directives.size() >= 3 && directives[0].d == "ifndef" && directives[1].d == "define" &&
        directives.back().d == "endif") {
        auto a = split_ws(directives[0].rest), b = split_ws(directives[1].rest);
        std::string fa = a.empty() ? "" : a[0], fb = b.empty() ? "" : b[0];
        if (fa == fb && !fa.empty()) {
            guard_idx = 0;
            info.guard = fa;
        }
    }
    struct S { long idx; std::string d, expr; bool neg; };
    std::vector<S> stack;
    for (size_t k = 0; k < directives.size(); ++k) {
        const D& dir = directives[k];
        const std::string& d = dir.d;
        if (d == "if" || d == "ifdef" || d == "ifndef") stack.push_back({(long)k, d, dir.rest, false});
        else if (starts_with(d, "elif")) {
            if (!stack.empty()) stack.back() = {stack.back().idx, "elif", dir.rest, false};
        } else if (d == "else") {
            if (!stack.empty()) stack.back().neg = !stack.back().neg;
        } else if (d == "endif") {
            if (!stack.empty()) stack.pop_back();
        } else if (d == "pragma") {
            auto w = split_ws(dir.rest);
            if (!w.empty() && w[0] == "once") info.pragma_once = true;
        } else if (d == "include" || d == "include_next" || d == "import") {
            Inc inc;
            if (match_include_arg(dir.rest, inc.kind, inc.name)) {
                inc.line = dir.ln;
                inc.directive = d;
                for (auto& s : stack)
                    if (s.idx != guard_idx) inc.conds.push_back({s.d, s.expr, s.neg});
                info.includes.push_back(std::move(inc));
            }
        }
    }
    return info;
}

// "defined X", "defined(X)", "!defined(X)" -> (negated, macro)
static bool match_defined(const std::string& e, bool& neg, std::string& macro) {
    size_t i = 0, n = e.size();
    neg = false;
    if (i < n && e[i] == '!') {
        neg = true;
        ++i;
        while (i < n && is_space(e[i])) ++i;
    }
    if (e.compare(i, 7, "defined") != 0) return false;
    i += 7;
    while (i < n && is_space(e[i])) ++i;
    if (i < n && e[i] == '(') ++i;
    while (i < n && is_space(e[i])) ++i;
    size_t s = i;
    while (i < n && is_word((unsigned char)e[i])) ++i;
    if (i == s) return false;
    macro = e.substr(s, i - s);
    while (i < n && is_space(e[i])) ++i;
    if (i < n && e[i] == ')') ++i;
    return i == n;
}

// 1 / 0 when certain, -1 when it depends on something we cannot know statically.
static int eval_cond(const std::string& d, const std::string& expr, const std::string& lang,
                     const std::set<std::string>& defines) {
    if (d == "elif") return -1;
    std::string macro;
    bool want;
    if (d == "ifdef" || d == "ifndef") {
        auto w = split_ws(expr);
        if (w.empty()) return -1;
        macro = w[0];
        want = d == "ifdef";
    } else {
        std::string e = strip(expr);
        if (e == "0") return 0;
        if (e == "1") return 1;
        bool neg;
        if (!match_defined(e, neg, macro)) return -1;
        want = !neg;
    }
    bool defined;
    if (macro == "__cplusplus") defined = lang == "CXX" || lang == "OBJCXX" || lang == "CUDA" || lang == "HIP";
    else if (defines.count(macro)) defined = true;     // -D on the command line (a header could #undef it; rare)
    else return -1;                                    // could be defined by an earlier header
    return (defined == want) ? 1 : 0;
}

int eval_conds(const std::vector<Cond>& conds, const std::string& lang, const std::set<std::string>& defines) {
    int result = 1;
    for (auto& c : conds) {
        int v = eval_cond(c.d, c.expr, lang, defines);
        if (v != -1 && c.neg) v = !v;
        if (v == 0) return 0;
        if (v == -1) result = -1;
    }
    return result;
}

// ---------------------------------------------------------------------------------------
// classification
// ---------------------------------------------------------------------------------------

std::string severity_of(const std::string& status) {
    if (status == "ORDER_DEPENDENT" || status == "SHADOWS_SYSTEM") return "error";
    if (status == "LOCAL_SHADOW" || status == "NOT_FOUND") return "warning";
    if (status == "ORDER_DEPENDENT_IDENTICAL" || status == "SHADOWS_SYSTEM_IDENTICAL" ||
        status == "LOCAL_SHADOW_IDENTICAL")
        return "note";
    return "";
}

std::pair<std::string, std::string> classify(const std::vector<Candidate>& cands) {
    if (cands.empty()) return {"NOT_FOUND", "not found on the search path"};
    if (cands.size() == 1) return {"OK", ""};
    const Candidate& w = cands[0];
    auto implicit = [](const Candidate& c) { return c.sdir && c.sdir->implicit(); };
    int on_path = 0;
    for (auto& c : cands)
        if (!c.via_includer && !implicit(c)) ++on_path;
    std::string status, detail;
    if (w.via_includer) {
        status = "LOCAL_SHADOW";
        detail = fmt("resolved relative to the including file; shadows %d other file(s) on the include path",
                     (int)cands.size() - 1);
    } else if (on_path > 1) {
        status = "ORDER_DEPENDENT";
        detail = fmt("%d different directories provide this header; the result depends on include-dir order", on_path);
    } else {
        status = "OK";
    }
    bool shadows_implicit = false;
    for (size_t k = 1; k < cands.size(); ++k)
        if (implicit(cands[k])) shadows_implicit = true;
    if (shadows_implicit && !implicit(w) && status != "LOCAL_SHADOW") {
        status = "SHADOWS_SYSTEM";
        detail = "a project header hides the compiler/system header of the same name" + (detail.empty() ? "" : "; " + detail);
    }
    if (status != "OK") {
        std::set<std::optional<std::string>> hashes;
        for (auto& c : cands) hashes.insert(file_hash(c.path));
        if (hashes.size() == 1) {
            detail += " (all candidates have identical content)";
            status += "_IDENTICAL";
        }
    }
    return {status, detail};
}

std::string Edge::winner_real() const { return res->cands.empty() ? "" : real(res->cands[0].path); }

std::vector<EdgeP> walk_edges(const std::vector<EdgeP>& edges) {
    std::vector<EdgeP> out, stack(edges.rbegin(), edges.rend());
    while (!stack.empty()) {
        EdgeP e = std::move(stack.back());
        stack.pop_back();
        stack.insert(stack.end(), e->children.rbegin(), e->children.rend());
        out.push_back(std::move(e));
    }
    return out;
}

const std::set<std::string> FRAMEWORK_KINDS = {"-F", "-iframework", "implicit-framework"};

// ---------------------------------------------------------------------------------------
// resolver
// ---------------------------------------------------------------------------------------

static std::unordered_map<std::string, CandP> g_cand_cache;

Resolver::Resolver(const Context* ctx, VisitState* visited, bool follow_system, int max_depth, bool via_pch,
                   std::optional<bool> msvc)
    : ctx_(ctx), msvc_(msvc ? *msvc : ctx->msvc), follow_system_(follow_system), via_pch_(via_pch),
      max_depth_(max_depth), visited_(visited) {}

CandP Resolver::candidates(const std::string& name, char kind, const std::vector<std::string>& stack,
                           std::optional<int> start_after) {
    std::vector<std::string> quote_dirs;
    if (kind == '"' && !start_after && !isabs(name)) {
        quote_dirs.push_back(dirname(stack.back()));
        if (msvc_)
            for (size_t k = stack.size() - 1; k-- > 0;) quote_dirs.push_back(dirname(stack[k]));
    }
    std::string ck = ctx_->id + '\x1f' + name + '\x1f' + join(quote_dirs, "\x1e") + '\x1f' +
                     (start_after ? std::to_string(*start_after) : "-");
    auto hit = g_cand_cache.find(ck);
    if (hit != g_cand_cache.end()) return hit->second;
    auto res = std::make_shared<CandResult>();
    std::set<std::string> seen;
    auto try_add = [&](const std::string& dir, const SearchDir* sd, bool via) {
        std::string p = norm(pjoin(dir, name));
        if (isfile(p)) {
            std::string r = real(p);
            if (!seen.count(r)) {
                seen.insert(r);
                res->cands.push_back({p, sd, via});
            }
        }
    };
    if (isabs(name)) {
        if (isfile(name)) res->cands.push_back({norm(name), nullptr, true});
    } else {
        for (auto& d : quote_dirs) try_add(d, nullptr, true);
        size_t slash = name.find('/');
        for (auto& sd : ctx_->search) {
            if (start_after && sd.index <= *start_after) continue;
            if (FRAMEWORK_KINDS.count(sd.kind)) {
                if (slash != std::string::npos) {   // <Foo/Bar.h> -> Foo.framework/Headers/Bar.h (or PrivateHeaders)
                    for (const char* sub : {"Headers", "PrivateHeaders"}) {
                        std::string p = norm(pjoin(pjoin(pjoin(sd.path, name.substr(0, slash) + ".framework"), sub),
                                                   name.substr(slash + 1)));
                        if (isfile(p) && !seen.count(real(p))) {
                            seen.insert(real(p));
                            res->cands.push_back({p, &sd, false});
                            break;
                        }
                    }
                }
                continue;
            }
            try_add(sd.path, &sd, false);
        }
    }
    auto sd = classify(res->cands);
    res->status = sd.first;
    res->detail = sd.second;
    g_cand_cache.emplace(ck, res);
    return res;
}

static std::string gcc_once_key(const std::string& path) {
    long long size, mtime;
    if (!file_stat(path, size, mtime)) return "";
    auto h = file_hash(path);
    return std::to_string(size) + ":" + std::to_string(mtime) + ":" + (h ? *h : "None");
}

void Resolver::expand(const EdgeP& ep, const std::vector<std::string>& stack, std::optional<int> found_idx, int depth) {
    Edge& e = *ep;
    const Candidate* w = e.winner();
    if (!w) return;
    std::string r = real(w->path);
    if (visited_->contains(r)) {
        e.repeat = true;
        return;
    }
    if (visited_->track_once && ctx_->compiler_id == "GNU" && parse_file(w->path).pragma_once) {
        // GCC treats a #pragma once file as already seen if a previously included #pragma once file
        // has the same size, mtime and contents (even at a different path). Clang/MSVC do not.
        std::string key = gcc_once_key(w->path);
        if (!key.empty()) {
            auto it = visited_->once.find(key);
            if (it != visited_->once.end() && it->second != r) {
                e.repeat = true;
                e.annotations.emplace_back("note", fmt("GCC_ONCE_ALIAS: skipped by GCC - byte-identical to already "
                                                       "included %s (same size+mtime, #pragma once)", it->second));
                return;
            }
            visited_->once[key] = r;
        }
    }
    visited_->seen[r] = ep;
    if (w->sdir && w->sdir->implicit() && !follow_system_) return;
    if (depth >= max_depth_) return;
    std::optional<int> idx = w->sdir ? std::optional<int>(w->sdir->index) : found_idx;
    std::vector<std::string> st = stack;
    st.push_back(w->path);
    e.children = walk_impl(w->path, st, idx, depth + 1);
}

std::vector<EdgeP> Resolver::walk(const std::string& root0) {
    std::string root = norm(root0);
    visited_->seen.emplace(real(root), nullptr);
    return walk_impl(root, {root}, std::nullopt, 0);
}

// -include / /FI: searched in the working directory first, then the normal "..." chain.
EdgeP Resolver::forced_include(const std::string& path, const std::string& tu, const std::string& cwd) {
    CandP res;
    if (isabs(path) || isfile(pjoin(cwd, path))) {
        std::string p = norm(isabs(path) ? path : pjoin(cwd, path));
        auto r = std::make_shared<CandResult>();
        if (isfile(p)) r->cands.push_back({p, nullptr, true});
        auto sd = classify(r->cands);
        r->status = sd.first;
        r->detail = sd.second;
        res = r;
    } else {
        res = candidates(path, '"', {tu});
    }
    auto e = std::make_shared<Edge>();
    e->includer = tu;
    e->line = 0;
    e->kind = '"';
    e->name = path;
    e->directive = "-include";
    e->res = res;
    e->ctx = ctx_;
    e->via_pch = via_pch_;
    expand(e, {tu}, std::nullopt, 0);
    return e;
}

std::vector<EdgeP> Resolver::walk_impl(const std::string& path, const std::vector<std::string>& stack,
                                       std::optional<int> found_idx, int depth) {
    std::vector<EdgeP> edges;
    for (const Inc& inc : parse_file(path).includes) {
        int taken = inc.conds.empty() ? 1 : eval_conds(inc.conds, ctx_->lang, ctx_->define_names);
        if (taken == 0) continue;
        std::optional<int> start_after;
        if (inc.directive == "include_next") start_after = found_idx ? *found_idx : -1;
        auto e = std::make_shared<Edge>();
        e->includer = path;
        e->line = inc.line;
        e->kind = inc.kind;
        e->name = inc.name;
        e->directive = inc.directive;
        e->conditional = taken == -1;
        e->res = candidates(inc.name, inc.kind, stack, start_after);
        e->ctx = ctx_;
        e->via_pch = via_pch_;
        edges.push_back(e);
        expand(e, stack, found_idx, depth);
    }
    return edges;
}

}  // namespace ig
