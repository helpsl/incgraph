#include "verify.hpp"

#include <map>

namespace ig {

#ifdef _WIN32
static const bool WIN = true;
#else
static const bool WIN = false;
#endif

static std::string strip_quotes(const std::string& t) {
    return t.size() >= 2 && t.front() == '"' && t.back() == '"' ? t.substr(1, t.size() - 2) : t;
}

static std::vector<std::string> split_frag(const std::string& frag, bool msvc) {
    bool ok = true;
    auto v = shlex_split(frag, !(msvc || WIN), &ok);
    return ok ? v : split_ws(frag);
}

// The context's compile fragments as tokens, optionally
//  - textual_pch: drop "use/create PCH binary" flags so the compiler parses the PCH header as text
//  - replace: {pch header path: other path} for the forced include of the PCH header.
static std::vector<std::string> rewrite(const Context& ctx, bool textual_pch, const std::map<std::string, std::string>& replace) {
    std::vector<std::string> out;
    auto rep = [&](const std::string& p) {
        auto it = replace.find(norm(p));
        return it == replace.end() ? p : it->second;
    };
    for (auto& frag : ctx.fragments) {
        auto toks = split_frag(frag, ctx.msvc_flags);
        size_t i = 0;
        while (i < toks.size()) {
            const std::string& t = toks[i];
            const std::string* n1 = i + 1 < toks.size() ? &toks[i + 1] : nullptr;
            // Clang wraps cc1 options: -Xclang -include -Xclang <file>, -Xclang -include-pch -Xclang <pch>
            if (t == "-Xclang" && n1 && (*n1 == "-include" || *n1 == "-include-pch") && i + 3 < toks.size() &&
                toks[i + 2] == "-Xclang") {
                const std::string& path = toks[i + 3];
                if (*n1 == "-include-pch") {
                    if (!textual_pch) out.insert(out.end(), toks.begin() + i, toks.begin() + i + 4);
                } else if (replace.count(norm(path))) {
                    out.insert(out.end(), {"-Xclang", "-include", "-Xclang", rep(path)});
                } else {
                    out.insert(out.end(), toks.begin() + i, toks.begin() + i + 4);
                }
                i += 4;
                continue;
            }
            if (t == "-Xclang" && n1 && *n1 == "-emit-pch") {   // never write a PCH while verifying
                i += 2;
                continue;
            }
            if (t == "-include" && n1) {
                out.push_back("-include");
                out.push_back(rep(*n1));
                i += 2;
                continue;
            }
            std::string p3 = t.substr(0, 3);
            if ((p3 == "/FI" || p3 == "-FI") && ctx.msvc_flags) {
                std::string path = t.size() > 3 ? strip_quotes(t.substr(3)) : (n1 ? *n1 : "");
                out.push_back("/FI" + rep(path));
                i += t.size() > 3 ? 1 : 2;
                continue;
            }
            if (ctx.msvc_flags && (p3 == "/Yc" || p3 == "-Yc" || p3 == "/Fp" || p3 == "-Fp")) {   // never write a PCH
                ++i;
                continue;
            }
            if (ctx.msvc_flags && (p3 == "/Yu" || p3 == "-Yu") && textual_pch) {
                ++i;
                continue;
            }
            out.push_back(t);
            ++i;
        }
    }
    return out;
}

static std::vector<std::string> command(const Context& ctx, const std::string& source, bool textual_pch = false,
                                        const std::map<std::string, std::string>& replace = {}) {
    std::vector<std::string> cmd = {ctx.compiler_path};
    auto rw = rewrite(ctx, textual_pch, replace);
    cmd.insert(cmd.end(), rw.begin(), rw.end());
    if (ctx.msvc_flags) {
        for (auto& d : ctx.defines) cmd.push_back("/D" + d);
        for (auto& sd : ctx.search)
            if (sd.kind == "-I" || sd.kind == "-isystem") cmd.push_back("/I" + sd.path);
        cmd.insert(cmd.end(), {"/nologo", "/Zs", "/showIncludes", ctx.lang == "C" ? "/TC" : "/TP", source});
    } else {
        for (auto& d : ctx.defines) cmd.push_back("-D" + d);
        for (auto& sd : ctx.search) {
            if (sd.kind == "-I") cmd.push_back("-I" + sd.path);
            else if (sd.kind == "-isystem") cmd.insert(cmd.end(), {"-isystem", sd.path});
            else if (sd.kind == "-F") cmd.push_back("-F" + sd.path);
            else if (sd.kind == "-iframework") cmd.insert(cmd.end(), {"-iframework", sd.path});
        }
        if (is_pch_build_source(source)) {
            std::vector<std::string> keep;
            for (auto& c : cmd)
                if (c != "-fpch-instantiate-templates") keep.push_back(c);
            cmd = keep;
        }
        // -MG: a missing header does not abort preprocessing (reported as NOT_FOUND by the static model)
        cmd.insert(cmd.end(), {"-M", "-MG", "-Winvalid-pch"});
        if (ctx.compiler_id == "GNU") cmd.push_back("-fpch-deps");
        cmd.push_back(source);
    }
    return cmd;
}

std::string parse_show_includes_line(const std::string& line) {
    auto drive_at = [&](size_t k) {
        return k + 2 < line.size() && std::isalpha((unsigned char)line[k]) && line[k + 1] == ':' &&
               (line[k + 2] == '\\' || line[k + 2] == '/');
    };
    if (drive_at(0)) return "";   // "C:\src\x.cpp(3): error ..." is not an include line
    for (size_t i = 0; i < line.size(); ++i) {
        if (line[i] != ':') continue;
        size_t k = i + 1;
        while (k < line.size() && is_space(line[k])) ++k;
        if (k == i + 1) continue;
        if (drive_at(k)) return rstrip(line.substr(k));
    }
    return "";
}

using Opened = OMap<int>;   // real paths in the order the compiler opened them

static Opened opened(const Model& model, const Context& ctx, const std::vector<std::string>& cmd, ProcResult& proc) {
    proc = run_capture(cmd, model.build_dir);
    Opened out;
    if (ctx.msvc_flags) {
        for (auto& line : split(proc.out, '\n')) {
            std::string p = parse_show_includes_line(line);
            if (!p.empty() && exists(p)) out[real(p)] = 1;
        }
        return out;
    }
    std::string deps = replace_all(proc.out, "\\\n", " ");
    size_t colon = deps.find(':');
    deps = colon == std::string::npos ? "" : deps.substr(colon + 1);
    // split on whitespace not preceded by a backslash
    std::vector<std::string> toks;
    std::string cur;
    for (size_t i = 0; i < deps.size(); ++i) {
        char c = deps[i];
        if (is_space(c) && !(i > 0 && deps[i - 1] == '\\')) {
            if (!cur.empty()) toks.push_back(cur);
            cur.clear();
            continue;
        }
        cur += c;
    }
    if (!cur.empty()) toks.push_back(cur);
    for (auto tok : toks) {
        tok = replace_all(tok, "\\ ", " ");
        if (tok.empty() || ends_with(tok, ".gch") || ends_with(tok, ".pch")) continue;
        std::string p = pjoin(model.build_dir, tok);
        if (exists(p)) out[real(p)] = 1;   // -MG lists missing headers by bare name
    }
    return out;
}

using Predicted = OMap<EdgeP>;

static int compare(const Model& model, const std::string& label, const Predicted& predicted, const Opened& actual,
                   const std::set<std::string>& tolerated, const std::function<bool(const std::string&)>& ignorable,
                   bool absolute) {
    int issues = 0;
    for (auto& kv : predicted) {
        if (actual.contains(kv.first) || tolerated.count(kv.first)) continue;
        bool cond = kv.second->conditional;
        if (!cond) ++issues;
        say(fmt("    [%s] predicted but not opened: %s (%s)", label, model.rel(kv.first, absolute),
                cond ? "conditional; not taken with these flags" : "MISMATCH: compiler did not open it"));
    }
    for (auto& kv : actual) {
        if (!predicted.contains(kv.first) && !tolerated.count(kv.first) && !ignorable(kv.first)) {
            ++issues;
            say(fmt("    [%s] opened by compiler but not predicted: %s", label, model.rel(kv.first, absolute)));
        }
    }
    return issues;
}

static bool pch_built(const Model& model, const TU& tu) {
    auto it = tu.ctx->pch_flags.find("binary");
    if (it != tu.ctx->pch_flags.end() && !it->second.empty()) {
        std::string p = isabs(it->second) ? it->second : pjoin(model.build_dir, it->second);
        return exists(p);
    }
    return exists(tu.pch_file + ".gch") || exists(tu.pch_file + ".pch");
}

int verify_tu(Model& model, const TU& tu, bool absolute) {
    Context& ctx = *tu.ctx;
    const std::string& cid = ctx.compiler_id;
    if (ctx.compiler_path.empty() ||
        !(ctx.msvc_flags || cid == "GNU" || cid == "Clang" || cid == "AppleClang" || cid == "IntelLLVM")) {
        say(fmt("  verify: skipped (unsupported compiler id %r)\n", cid));
        return 0;
    }
    std::string tool = basename(ctx.compiler_path);
    std::vector<std::string> implicit_roots;
    for (auto& p : model.implicit_for(ctx.lang)) implicit_roots.push_back(real(p));
    if (tu.pch_ctx)
        for (auto& p : model.implicit_for(tu.pch_ctx->lang)) implicit_roots.push_back(real(p));
    std::string pch_dir = tu.pch_file.empty() ? "" : real(dirname(tu.pch_file));
    std::string tu_real = real(tu.path);

    auto ignorable = [&](const std::string& p) {
        for (auto& r : implicit_roots)
            if (under(p, r)) return true;
        return is_pch_file(p) || (!pch_dir.empty() && under(p, pch_dir)) || p == tu_real || is_pch_build_source(p);
    };
    auto winners = [&](const std::vector<EdgeP>& edges, bool only_pch) {
        Predicted out;
        for (auto& e : walk_edges(edges)) {
            if (!e->winner() || (only_pch && !e->via_pch)) continue;
            std::string w = e->winner_real();
            if (ignorable(w)) continue;
            bool alias = false;
            for (auto& a : e->annotations)
                if (starts_with(a.second, "GCC_ONCE_ALIAS")) alias = true;
            if (alias) continue;
            out.emplace(w, e);
        }
        return out;
    };

    int issues = 0;
    ProcResult proc;
    bool ran = false;
    std::string how = ctx.msvc_flags ? "/showIncludes" : "-M";
    if (tu.pch_file.empty()) {
        say(color(fmt("  verify (%s %s):", tool, how), "1"));
        Opened actual = opened(model, ctx, command(ctx, tu.path), proc);
        ran = true;
        issues += compare(model, "TU", winners(tu.roots, false), actual, {}, ignorable, absolute);
    } else if (pch_built(model, tu)) {
        say(color(fmt("  verify (%s %s; precompiled header is built, checked in two phases):", tool, how), "1"));
        Context& pctx = tu.pch_ctx ? *tu.pch_ctx : ctx;
        std::string builder_src;
        for (auto& s : pctx.sources)
            if (is_pch_build_source(s)) { builder_src = s; break; }
        Predicted pch_pred = winners(tu.forced, true);
        if (!builder_src.empty()) {
            // Phase 1: the PCH header as its builder compiles it, parsed as text from a copy that has no
            // PCH binary beside it (its #includes are absolute, so the copy is equivalent).
            std::string tmp = make_temp_dir();
            std::string copy = tmp + "/" + basename(tu.pch_file);
            copy_file(tu.pch_file, copy);
            Opened actual = opened(model, pctx, command(pctx, builder_src, true, {{norm(tu.pch_file), copy}}), proc);
            ran = true;
            remove_tree(tmp);
            issues += compare(model, "PCH built by " + pctx.label(), pch_pred, actual, {}, ignorable, absolute);
        }
        // Phase 2: the TU with its real flags. Compilers re-resolve or omit what's inside the loaded PCH,
        // so the PCH's files and this TU's re-resolutions of the PCH's include names are tolerated.
        std::set<std::string> tolerated;
        for (auto& kv : pch_pred) tolerated.insert(kv.first);
        VisitState vs;
        Resolver r(&ctx, &vs, false, 64, false, ctx.msvc);
        for (auto& e : walk_edges(tu.forced)) {
            if (e->via_pch && e->directive != "-include") {
                CandP c = r.candidates(e->name, e->kind, {e->includer});
                if (!c->cands.empty()) tolerated.insert(real(c->cands[0].path));
            }
        }
        Predicted tu_pred = winners(tu.edges, false);
        if (ctx.msvc_flags)   // /showIncludes with /Yu does not reliably list headers already in the PCH
            for (auto& kv : tu_pred)
                if (kv.second->repeat) tolerated.insert(kv.first);
        Opened actual = opened(model, ctx, command(ctx, tu.path), proc);
        ran = true;
        issues += compare(model, "TU", tu_pred, actual, tolerated, ignorable, absolute);
    } else {
        say(color(fmt("  verify (%s %s; precompiled header NOT built -> parsed as text in this TU's context):", tool, how), "1"));
        VisitState visited;
        visited.seen[real(tu.path)] = nullptr;
        std::vector<EdgeP> roots;
        for (auto& kf : ctx.forced) {
            Resolver rr(&ctx, &visited, false, 64, false, ctx.msvc);
            roots.push_back(rr.forced_include(kf.second, tu.path, model.build_dir));
        }
        Resolver rr(&ctx, &visited, false, 64, false, ctx.msvc);
        auto own = rr.walk(tu.path);
        roots.insert(roots.end(), own.begin(), own.end());
        Opened actual = opened(model, ctx, command(ctx, tu.path, true), proc);
        ran = true;
        issues += compare(model, "TU, textual PCH", winners(roots, false), actual, {}, ignorable, absolute);
        if (tu.pch_ctx && tu.pch_ctx->search_key != ctx.search_key)
            say(fmt("    note: this fallback differs from a real PCH build (PCH contents come from %s's include "
                    "path there); build the PCH and re-run to verify that.", tu.pch_ctx->label()));
    }
    if (ran && proc.rc != 0) {
        std::vector<std::string> errs;
        for (auto& l : split(proc.err + proc.out, '\n')) {
            if (lower(l).find("error") != std::string::npos) errs.push_back(l);
            if (errs.size() == 3) break;
        }
        say(fmt("    compiler exited %d: %s", proc.rc, errs.empty() ? std::string("(no error text)") : join(errs, "; ")));
    }
    if (!issues) say(color("    static graph matches the compiler", "32"));
    say("");
    return issues;
}

}  // namespace ig
